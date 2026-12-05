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
    currentParam   = apvts.getRawParameterValue ("current");
    toleranceParam = apvts.getRawParameterValue ("tolerance");
    speedParam     = apvts.getRawParameterValue ("speed");
    wanderParam    = apvts.getRawParameterValue ("wander");
    seedParam      = apvts.getRawParameterValue ("seed");
}

juce::AudioProcessorValueTreeState::ParameterLayout UPCStochasticDriftProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "current", 1 }, "Current",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 35.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "tolerance", 1 }, "Static Tolerance",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 30.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "speed", 1 }, "Drift Speed",
        juce::NormalisableRange<float> (0.01f, 1.0f, 0.01f, 0.5f), 0.12f,
        juce::AudioParameterFloatAttributes().withLabel ("Hz")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "wander", 1 }, "Band Wander",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 40.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterInt> (
        juce::ParameterID { "seed", 1 }, "Channel Seed", 1, 48, 1));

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

void UPCStochasticDriftProcessor::reseedChannelTolerances (int seedValue)
{
    lastSeed = seedValue;

    // Deterministic SplitMix32 hash so each seed (1-48) produces repeatable Left/Right component tolerances
    uint32_t s = static_cast<uint32_t> (seedValue) * 0x9E3779B9u + 0x85EBCA6Bu;
    auto nextDetUniform = [&s]() -> float
    {
        s += 0x9E3779B9u;
        uint32_t z = s;
        z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
        z = (z ^ (z >> 13)) * 0xC2B2AE35u;
        z ^= (z >> 16);
        return static_cast<float> (z) * (2.0f / 4294967295.0f) - 1.0f;
    };

    for (int chIdx = 0; chIdx < 2; ++chIdx)
    {
        auto& ch = channels[static_cast<size_t> (chIdx)];
        ch.staticGainDb = nextDetUniform() * 0.22f;

        for (int b = 0; b < kNumBands; ++b)
        {
            const size_t bi = static_cast<size_t> (b);
            ch.staticBandDb[bi]     = nextDetUniform();
            ch.staticFreqOffset[bi] = nextDetUniform();
        }
    }

    rngState = s ^ 0xA5A5A5A5u;
    if (rngState == 0u)
        rngState = 0x12345678u;
}

void UPCStochasticDriftProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;

    const int initialSeed = static_cast<int> (std::lround (seedParam->load (std::memory_order_relaxed)));
    reseedChannelTolerances (initialSeed);

    for (auto& ch : channels)
    {
        ch.ouGain = 0.0f;
        ch.ouBandDb.fill (0.0f);
        ch.ouBandFreq.fill (0.0f);
        ch.curGain = 1.0f;
        ch.stepGain = 0.0f;

        for (auto& band : ch.bands)
        {
            band.ic1eq = 0.0f;
            band.ic2eq = 0.0f;
            band.curM0 = 1.0f;
            band.curM1 = 0.0f;
            band.curM2 = 0.0f;
        }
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

    return (nextUniform() + nextUniform() + nextUniform()) * 0.57735f;
}

void UPCStochasticDriftProcessor::updateControlBlock (float currentAmt, float toleranceAmt,
                                                      float speedHz, float wanderAmt)
{
    constexpr float kPi = 3.14159265358979323846f;
    const float sr = static_cast<float> (currentSampleRate);
    const float dt = static_cast<float> (kControlBlockSize) / sr;
    constexpr float invBlock = 1.0f / static_cast<float> (kControlBlockSize);

    // Slow Ornstein-Uhlenbeck thermal/electrical drift rate (no fast vibrato LFO)
    const float theta = 0.04f + speedHz * 1.6f;
    const float diffusion = std::sqrt (2.0f * theta * dt);
    const float decay = std::max (0.0f, 1.0f - theta * dt);

    // Center frequencies (Hz), Q factors, and max dB depth per band:
    // Band 0: LF Coupling Shelf (~115 Hz)
    // Band 1: Low-Mid Body Bell (~430 Hz)
    // Band 2: High-Mid Presence Bell (~2450 Hz)
    // Band 3: HF Parasitic Capacitance Air Shelf (~9800 Hz)
    constexpr std::array<float, kNumBands> baseFreqs   = { 115.0f, 430.0f, 2450.0f, 9800.0f };
    constexpr std::array<float, kNumBands> baseQs      = { 0.7071f, 0.85f, 0.95f, 0.7071f };
    constexpr std::array<float, kNumBands> staticMaxDb = { 0.35f, 0.28f, 0.32f, 0.42f };
    constexpr std::array<float, kNumBands> driftMaxDb  = { 0.30f, 0.25f, 0.30f, 0.38f };

    for (int chIdx = 0; chIdx < 2; ++chIdx)
    {
        auto& ch = channels[static_cast<size_t> (chIdx)];

        ch.ouGain = std::clamp (ch.ouGain * decay + diffusion * nextGaussianApprox(), -2.5f, 2.5f);
        const float totalGainDb = toleranceAmt * ch.staticGainDb + currentAmt * 0.16f * ch.ouGain;
        const float targetGain  = std::pow (10.0f, totalGainDb * 0.05f);
        ch.stepGain = (targetGain - ch.curGain) * invBlock;

        for (int b = 0; b < kNumBands; ++b)
        {
            const size_t bi = static_cast<size_t> (b);
            auto& band = ch.bands[bi];

            ch.ouBandDb[bi]   = std::clamp (ch.ouBandDb[bi]   * decay + diffusion * nextGaussianApprox(), -2.5f, 2.5f);
            ch.ouBandFreq[bi] = std::clamp (ch.ouBandFreq[bi] * decay + diffusion * nextGaussianApprox(), -2.5f, 2.5f);

            const float bandDb = toleranceAmt * staticMaxDb[bi] * ch.staticBandDb[bi]
                               + currentAmt   * driftMaxDb[bi]  * ch.ouBandDb[bi];

            const float freqRatio = 1.0f
                                  + toleranceAmt * 0.06f * ch.staticFreqOffset[bi]
                                  + currentAmt * wanderAmt * 0.12f * ch.ouBandFreq[bi];

            const float fc = std::clamp (baseFreqs[bi] * freqRatio, 20.0f, sr * 0.45f);
            const float A  = std::pow (10.0f, bandDb * 0.025f); // 10^(dB/40)
            const float tanTerm = std::tan (kPi * fc / sr);

            float targetG  = tanTerm;
            float targetK  = 1.0f / baseQs[bi];
            float targetM0 = 1.0f;
            float targetM1 = 0.0f;
            float targetM2 = 0.0f;

            if (b == 0)
            {
                // Low Shelf
                targetG  = tanTerm / std::sqrt (A);
                targetM1 = targetK * (A - 1.0f);
                targetM2 = A * A - 1.0f;
            }
            else if (b == 3)
            {
                // High Shelf
                targetG  = tanTerm * std::sqrt (A);
                targetM0 = A * A;
                targetM1 = targetK * (1.0f - A) * A;
                targetM2 = 1.0f - A * A;
            }
            else
            {
                // Peaking / Bell EQ
                targetK  = 1.0f / (baseQs[bi] * A);
                targetM1 = targetK * (A * A - 1.0f);
            }

            band.stepG  = (targetG  - band.curG)  * invBlock;
            band.stepK  = (targetK  - band.curK)  * invBlock;
            band.stepM0 = (targetM0 - band.curM0) * invBlock;
            band.stepM1 = (targetM1 - band.curM1) * invBlock;
            band.stepM2 = (targetM2 - band.curM2) * invBlock;
        }
    }
}

void UPCStochasticDriftProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numChannels = buffer.getNumChannels();
    const int numSamples  = buffer.getNumSamples();

    if (numChannels == 0 || numSamples == 0)
        return;

    const int seedValue = static_cast<int> (std::lround (seedParam->load (std::memory_order_relaxed)));
    if (seedValue != lastSeed)
        reseedChannelTolerances (seedValue);

    const float currentAmt   = currentParam->load   (std::memory_order_relaxed) * 0.01f;
    const float toleranceAmt = toleranceParam->load (std::memory_order_relaxed) * 0.01f;
    const float speedHz      = speedParam->load     (std::memory_order_relaxed);
    const float wanderAmt    = wanderParam->load    (std::memory_order_relaxed) * 0.01f;

    const int activeChannels = std::min (numChannels, 2);

    for (int i = 0; i < numSamples; ++i)
    {
        if (controlCountdown <= 0)
        {
            updateControlBlock (currentAmt, toleranceAmt, speedHz, wanderAmt);
            controlCountdown = kControlBlockSize;
        }
        --controlCountdown;

        for (int chIdx = 0; chIdx < activeChannels; ++chIdx)
        {
            auto& ch = channels[static_cast<size_t> (chIdx)];
            float* data = buffer.getWritePointer (chIdx);

            ch.curGain += ch.stepGain;
            float sig = data[i] * ch.curGain;

            // Process 4 Cytomic TPT State-Variable Filter bands in series
            for (int b = 0; b < kNumBands; ++b)
            {
                auto& band = ch.bands[static_cast<size_t> (b)];
                band.curG  += band.stepG;
                band.curK  += band.stepK;
                band.curM0 += band.stepM0;
                band.curM1 += band.stepM1;
                band.curM2 += band.stepM2;

                const float g  = band.curG;
                const float k  = band.curK;
                const float a1 = 1.0f / (1.0f + g * (g + k));
                const float a2 = g * a1;
                const float a3 = g * a2;

                const float v3 = sig - band.ic2eq;
                const float v1 = a1 * band.ic1eq + a2 * v3;
                const float v2 = band.ic2eq + a2 * band.ic1eq + a3 * v3;

                band.ic1eq = 2.0f * v1 - band.ic1eq;
                band.ic2eq = 2.0f * v2 - band.ic2eq;

                sig = band.curM0 * sig + band.curM1 * v1 + band.curM2 * v2;
            }

            data[i] = sig;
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
