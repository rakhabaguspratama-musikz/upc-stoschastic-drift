#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <algorithm>
#include <cmath>

UPCStochasticDriftProcessor::UPCStochasticDriftProcessor()
    : AudioProcessor (BusesProperties()
                        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMETERS", createParameterLayout())
{
    currentParam = apvts.getRawParameterValue ("current");
    rateParam    = apvts.getRawParameterValue ("rate");
    spreadParam  = apvts.getRawParameterValue ("spread");
    mixParam     = apvts.getRawParameterValue ("mix");
    trimParam    = apvts.getRawParameterValue ("trim");
}

juce::AudioProcessorValueTreeState::ParameterLayout UPCStochasticDriftProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "current", 1 }, "Current",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 35.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "rate", 1 }, "Rate",
        juce::NormalisableRange<float> (0.05f, 4.0f, 0.01f, 0.5f), 0.45f,
        juce::AudioParameterFloatAttributes().withLabel ("Hz")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "spread", 1 }, "Stereo Spread",
        juce::NormalisableRange<float> (0.0f, 150.0f, 0.1f), 100.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "mix", 1 }, "Mix",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "trim", 1 }, "Output Trim",
        juce::NormalisableRange<float> (-12.0f, 12.0f, 0.05f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel ("dB")));

    return { params.begin(), params.end() };
}

bool UPCStochasticDriftProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& mainIn  = layouts.getMainInputChannelSet();
    const auto& mainOut = layouts.getMainOutputChannelSet();

    if (mainIn != mainOut)
        return false;

    return mainOut == juce::AudioChannelSet::mono()
        || mainOut == juce::AudioChannelSet::stereo();
}

void UPCStochasticDriftProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;

    constexpr float twoPi = 6.283185307179586f;
    lpCrossoverCoeff = 1.0f - std::exp (-twoPi * 1200.0f / static_cast<float> (currentSampleRate));

    rngState ^= static_cast<uint32_t> (reinterpret_cast<uintptr_t> (this) & 0xffffffffu);
    if (rngState == 0u)
        rngState = 0x9E3779B9u;

    for (auto& ch : channels)
    {
        ch.ouGain = 0.0f;
        ch.ouTilt = 0.0f;
        ch.ouTime = 0.0f;
        ch.curGain = 1.0f;
        ch.curLfGain = 1.0f;
        ch.curHfGain = 1.0f;
        ch.curApCoeff = 0.35f;
        ch.curDelaySamples = 12.0f;
        ch.lpState = 0.0f;
        ch.apZ1 = 0.0f;
        ch.writeIndex = 0;
        ch.delayBuffer.assign (kDelayBufferSize, 0.0f);
    }

    controlCountdown = 0;
}

void UPCStochasticDriftProcessor::releaseResources()
{
}

float UPCStochasticDriftProcessor::nextGaussianApprox()
{
    auto nextUniform = [this]() -> float
    {
        uint32_t x = rngState;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rngState = x;
        return static_cast<float> (x) * (2.0f / 4294967295.0f) - 1.0f;
    };

    return nextUniform() + nextUniform() + nextUniform();
}

void UPCStochasticDriftProcessor::updateControlBlock (float currentAmt, float rateHz,
                                                      float spreadAmt, float mixAmt, float outTrimDb)
{
    const float dt = static_cast<float> (kControlBlockSize) / static_cast<float> (currentSampleRate);
    const float theta = 0.5f + rateHz * 3.5f;
    const float diffusion = std::sqrt (2.0f * theta * dt);
    const float decay = 1.0f - theta * dt;

    for (int chIdx = 0; chIdx < 2; ++chIdx)
    {
        auto& ch = channels[static_cast<size_t> (chIdx)];
        ch.ouGain = std::clamp (ch.ouGain * decay + diffusion * nextGaussianApprox(), -3.0f, 3.0f);
        ch.ouTilt = std::clamp (ch.ouTilt * decay + diffusion * nextGaussianApprox(), -3.0f, 3.0f);
        ch.ouTime = std::clamp (ch.ouTime * decay + diffusion * nextGaussianApprox(), -3.0f, 3.0f);
    }

    const float monoGain = 0.5f * (channels[0].ouGain + channels[1].ouGain);
    const float monoTilt = 0.5f * (channels[0].ouTilt + channels[1].ouTilt);
    const float monoTime = 0.5f * (channels[0].ouTime + channels[1].ouTime);

    const float delayScale = static_cast<float> (currentSampleRate / 44100.0);
    constexpr float invBlock = 1.0f / static_cast<float> (kControlBlockSize);

    for (int chIdx = 0; chIdx < 2; ++chIdx)
    {
        auto& ch = channels[static_cast<size_t> (chIdx)];

        const float wGain = monoGain + spreadAmt * (ch.ouGain - monoGain);
        const float wTilt = monoTilt + spreadAmt * (ch.ouTilt - monoTilt);
        const float wTime = monoTime + spreadAmt * (ch.ouTime - monoTime);

        const float targetGain   = 1.0f + currentAmt * 0.032f * wGain;
        const float targetLfGain = 1.0f - currentAmt * 0.025f * wTilt;
        const float targetHfGain = 1.0f + currentAmt * 0.045f * wTilt;
        const float targetAp     = std::clamp (0.35f + currentAmt * 0.14f * wTime, 0.05f, 0.85f);
        const float targetDelay  = std::clamp ((12.0f + currentAmt * 8.5f * wTime) * delayScale,
                                               1.0f, static_cast<float> (kDelayBufferSize - 4));

        ch.stepGain         = (targetGain - ch.curGain) * invBlock;
        ch.stepLfGain       = (targetLfGain - ch.curLfGain) * invBlock;
        ch.stepHfGain       = (targetHfGain - ch.curHfGain) * invBlock;
        ch.stepApCoeff      = (targetAp - ch.curApCoeff) * invBlock;
        ch.stepDelaySamples = (targetDelay - ch.curDelaySamples) * invBlock;
    }

    const float targetOutGain = std::pow (10.0f, outTrimDb * 0.05f);
    stepMix     = (mixAmt - curMix) * invBlock;
    stepOutGain = (targetOutGain - curOutGain) * invBlock;
}

void UPCStochasticDriftProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numChannels = buffer.getNumChannels();
    const int numSamples  = buffer.getNumSamples();

    if (numChannels == 0 || numSamples == 0)
        return;

    const float currentAmt = currentParam->load (std::memory_order_relaxed) * 0.01f;
    const float rateHz     = rateParam->load    (std::memory_order_relaxed);
    const float spreadAmt  = spreadParam->load  (std::memory_order_relaxed) * 0.01f;
    const float mixAmt     = mixParam->load     (std::memory_order_relaxed) * 0.01f;
    const float outTrimDb  = trimParam->load    (std::memory_order_relaxed);

    const int activeChannels = std::min (numChannels, 2);

    for (int i = 0; i < numSamples; ++i)
    {
        if (controlCountdown <= 0)
        {
            updateControlBlock (currentAmt, rateHz, spreadAmt, mixAmt, outTrimDb);
            controlCountdown = kControlBlockSize;
        }
        --controlCountdown;

        curMix     += stepMix;
        curOutGain += stepOutGain;

        for (int chIdx = 0; chIdx < activeChannels; ++chIdx)
        {
            auto& ch = channels[static_cast<size_t> (chIdx)];
            float* data = buffer.getWritePointer (chIdx);
            const float dry = data[i];

            ch.curGain         += ch.stepGain;
            ch.curLfGain       += ch.stepLfGain;
            ch.curHfGain       += ch.stepHfGain;
            ch.curApCoeff      += ch.stepApCoeff;
            ch.curDelaySamples += ch.stepDelaySamples;

            ch.lpState += lpCrossoverCoeff * (dry - ch.lpState);
            const float lowBand  = ch.lpState;
            const float highBand = dry - lowBand;
            const float tilted   = (lowBand * ch.curLfGain + highBand * ch.curHfGain) * ch.curGain;

            const float apOut = -ch.curApCoeff * tilted + ch.apZ1;
            ch.apZ1 = tilted + ch.curApCoeff * apOut;

            ch.delayBuffer[static_cast<size_t> (ch.writeIndex)] = apOut;

            const float readPos = static_cast<float> (ch.writeIndex) - ch.curDelaySamples;
            const int idx0 = static_cast<int> (std::floor (readPos));
            const float frac = readPos - static_cast<float> (idx0);

            const float s0 = ch.delayBuffer[static_cast<size_t> (idx0 & kDelayBufferMask)];
            const float s1 = ch.delayBuffer[static_cast<size_t> ((idx0 + 1) & kDelayBufferMask)];
            const float wet = s0 + frac * (s1 - s0);

            ch.writeIndex = (ch.writeIndex + 1) & kDelayBufferMask;

            data[i] = (dry + curMix * (wet - dry)) * curOutGain;
        }
    }
}

void UPCStochasticDriftProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void UPCStochasticDriftProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState (getXmlFromBinary (data, sizeInBytes));
    if (xmlState != nullptr && xmlState->hasTagName (apvts.state.getType()))
        apvts.replaceState (juce::ValueTree::fromXml (*xmlState));
}

juce::AudioProcessorEditor* UPCStochasticDriftProcessor::createEditor()
{
    return new UPCStochasticDriftEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new UPCStochasticDriftProcessor();
}
