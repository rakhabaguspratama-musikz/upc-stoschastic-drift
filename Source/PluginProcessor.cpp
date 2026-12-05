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
    driftParam   = apvts.getRawParameterValue ("drift");
    leanParam    = apvts.getRawParameterValue ("lean");
    speedParam   = apvts.getRawParameterValue ("speed");
    trimParam    = apvts.getRawParameterValue ("trim");
}

juce::AudioProcessorValueTreeState::ParameterLayout UPCStochasticDriftProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "current", 1 }, "Current",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 45.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "drift", 1 }, "Drift",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 40.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "lean", 1 }, "Lean",
        juce::NormalisableRange<float> (-100.0f, 100.0f, 0.1f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "speed", 1 }, "Speed",
        juce::NormalisableRange<float> (0.05f, 2.50f, 0.01f, 0.5f), 0.30f,
        juce::AudioParameterFloatAttributes().withLabel ("Hz")));

    params.push_back (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "trim", 1 }, "Output",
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

void UPCStochasticDriftProcessor::initDualMonoTolerances()
{
    // Complementary Left vs. Right analog component tolerances so DRIFT immediately
    // separates L/R frequency and phase curves cleanly without collapsing mono balance
    channels[0].staticGainDb     = -0.18f;
    channels[0].staticBandDb     = { +0.85f, -0.75f, +0.90f, -0.95f };
    channels[0].staticFreqOffset = { -0.12f, +0.15f, -0.14f, +0.11f };
    channels[0].staticApOffset   = { +0.18f, -0.22f, +0.19f };

    channels[1].staticGainDb     = +0.18f;
    channels[1].staticBandDb     = { -0.80f, +0.82f, -0.85f, +0.92f };
    channels[1].staticFreqOffset = { +0.14f, -0.13f, +0.16f, -0.12f };
    channels[1].staticApOffset   = { -0.19f, +0.20f, -0.17f };
}

void UPCStochasticDriftProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    initDualMonoTolerances();

    rngState ^= static_cast<uint32_t> (reinterpret_cast<uintptr_t> (this) & 0xffffffffu);
    if (rngState == 0u)
        rngState = 0x9E3779B9u;

    for (auto& ch : channels)
    {
        ch.ouGain = 0.0f;
        ch.ouBandDb.fill (0.0f);
        ch.ouBandFreq.fill (0.0f);
        ch.ouApFreq.fill (0.0f);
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

        for (auto& ap : ch.allPassStages)
        {
            ap.z1 = 0.0f;
            ap.curCoeff = 0.0f;
            ap.stepCoeff = 0.0f;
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

void UPCStochasticDriftProcessor::updateControlBlock (float currentAmt, float driftAmt, float leanAmt,
                                                      float speedHz, float trimDb)
{
    constexpr float kPi = 3.14159265358979323846f;
    const float sr = static_cast<float> (currentSampleRate);
    const float dt = static_cast<float> (kControlBlockSize) / sr;
    constexpr float invBlock = 1.0f / static_cast<float> (kControlBlockSize);

    // Ornstein-Uhlenbeck mean-reverting random walk parameters
    const float theta = 0.12f + speedHz * 2.4f;
    const float diffusion = std::sqrt (2.0f * theta * dt);
    const float decay = std::max (0.0f, 1.0f - theta * dt);

    // 4-band spectral network: LF shelf (125 Hz), Low-Mid bell (460 Hz),
    // High-Mid bell (2.35 kHz), and HF air shelf (8.8 kHz)
    constexpr std::array<float, kNumBands> baseFreqs  = { 125.0f, 460.0f, 2350.0f, 8800.0f };
    constexpr std::array<float, kNumBands> baseQs     = { 0.80f,  1.45f,  1.55f,   0.80f };
    constexpr std::array<float, kNumBands> driftDepth = { 1.15f,  1.05f,  1.15f,   1.25f };
    constexpr std::array<float, kNumBands> currDepth  = { 1.25f,  1.15f,  1.20f,   1.35f };
    constexpr std::array<float, kNumBands> leanWeights = { -0.55f, -0.25f, +0.45f, +0.85f };

    // 3 cascaded all-pass phase dispersion nodes per channel
    constexpr std::array<float, kNumAllPass> apBaseFreqs = { 240.0f, 1150.0f, 4800.0f };

    // Unlinked dual-mono factor: scales how independently Left and Right move
    const float unlinkFactor = 0.35f + 0.65f * driftAmt;

    // Advance stochastic random walks for Left (0) and Right (1)
    for (int chIdx = 0; chIdx < 2; ++chIdx)
    {
        auto& ch = channels[static_cast<size_t> (chIdx)];
        ch.ouGain = std::clamp (ch.ouGain * decay + diffusion * nextGaussianApprox(), -2.4f, 2.4f);

        for (int b = 0; b < kNumBands; ++b)
        {
            const size_t bi = static_cast<size_t> (b);
            ch.ouBandDb[bi]   = std::clamp (ch.ouBandDb[bi]   * decay + diffusion * nextGaussianApprox(), -2.4f, 2.4f);
            ch.ouBandFreq[bi] = std::clamp (ch.ouBandFreq[bi] * decay + diffusion * nextGaussianApprox(), -2.4f, 2.4f);
        }

        for (int a = 0; a < kNumAllPass; ++a)
        {
            const size_t ai = static_cast<size_t> (a);
            ch.ouApFreq[ai] = std::clamp (ch.ouApFreq[ai] * decay + diffusion * nextGaussianApprox(), -2.4f, 2.4f);
        }
    }

    for (int chIdx = 0; chIdx < 2; ++chIdx)
    {
        auto& ch = channels[static_cast<size_t> (chIdx)];
        const auto& otherCh = channels[static_cast<size_t> (1 - chIdx)];
        const float chSign = (chIdx == 0) ? -1.0f : 1.0f; // -1 for Left, +1 for Right

        // Broadband micro-gain + output trim
        const float sharedOuGain = 0.5f * (ch.ouGain + otherCh.ouGain);
        const float effectiveOuGain = sharedOuGain + unlinkFactor * (ch.ouGain - sharedOuGain);
        const float totalGainDb = trimDb
                                + driftAmt * ch.staticGainDb
                                + currentAmt * 0.32f * effectiveOuGain
                                + chSign * leanAmt * 0.25f;
        const float targetGain = std::pow (10.0f, totalGainDb * 0.05f);
        ch.stepGain = (targetGain - ch.curGain) * invBlock;

        // Update 4-band State-Variable Filters
        for (int b = 0; b < kNumBands; ++b)
        {
            const size_t bi = static_cast<size_t> (b);
            auto& band = ch.bands[bi];

            const float sharedDb = 0.5f * (ch.ouBandDb[bi] + otherCh.ouBandDb[bi]);
            const float effOuDb  = sharedDb + unlinkFactor * (ch.ouBandDb[bi] - sharedDb);

            const float sharedFreq = 0.5f * (ch.ouBandFreq[bi] + otherCh.ouBandFreq[bi]);
            const float effOuFreq  = sharedFreq + unlinkFactor * (ch.ouBandFreq[bi] - sharedFreq);

            const float bandDb = driftAmt   * driftDepth[bi] * ch.staticBandDb[bi]
                               + currentAmt * currDepth[bi]  * effOuDb
                               + chSign * leanAmt * leanWeights[bi];

            const float freqRatio = 1.0f
                                  + driftAmt   * 0.16f * ch.staticFreqOffset[bi]
                                  + currentAmt * 0.24f * effOuFreq;

            const float fc = std::clamp (baseFreqs[bi] * freqRatio, 20.0f, sr * 0.45f);
            const float A  = std::pow (10.0f, bandDb * 0.025f);
            const float tanTerm = std::tan (kPi * fc / sr);

            float targetG  = tanTerm;
            float targetK  = 1.0f / baseQs[bi];
            float targetM0 = 1.0f;
            float targetM1 = 0.0f;
            float targetM2 = 0.0f;

            if (b == 0)
            {
                targetG  = tanTerm / std::sqrt (A);
                targetM1 = targetK * (A - 1.0f);
                targetM2 = A * A - 1.0f;
            }
            else if (b == 3)
            {
                targetG  = tanTerm * std::sqrt (A);
                targetM0 = A * A;
                targetM1 = targetK * (1.0f - A) * A;
                targetM2 = 1.0f - A * A;
            }
            else
            {
                targetK  = 1.0f / (baseQs[bi] * A);
                targetM1 = targetK * (A * A - 1.0f);
            }

            band.stepG  = (targetG  - band.curG)  * invBlock;
            band.stepK  = (targetK  - band.curK)  * invBlock;
            band.stepM0 = (targetM0 - band.curM0) * invBlock;
            band.stepM1 = (targetM1 - band.curM1) * invBlock;
            band.stepM2 = (targetM2 - band.curM2) * invBlock;
        }

        // Update 3-stage cascaded All-Pass phase dispersion frequencies
        for (int a = 0; a < kNumAllPass; ++a)
        {
            const size_t ai = static_cast<size_t> (a);
            auto& ap = ch.allPassStages[ai];

            const float sharedAp = 0.5f * (ch.ouApFreq[ai] + otherCh.ouApFreq[ai]);
            const float effOuAp  = sharedAp + unlinkFactor * (ch.ouApFreq[ai] - sharedAp);

            const float apRatio = 1.0f
                                + driftAmt   * 0.35f * ch.staticApOffset[ai]
                                + currentAmt * 0.42f * effOuAp
                                + chSign * leanAmt * 0.18f;

            const float apFc = std::clamp (apBaseFreqs[ai] * apRatio, 30.0f, sr * 0.45f);
            const float t = std::tan (kPi * apFc / sr);
            const float targetCoeff = (t - 1.0f) / (t + 1.0f);

            ap.stepCoeff = (targetCoeff - ap.curCoeff) * invBlock;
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

    const float currentAmt = currentParam->load (std::memory_order_relaxed) * 0.01f;
    const float driftAmt   = driftParam->load   (std::memory_order_relaxed) * 0.01f;
    const float leanAmt    = leanParam->load    (std::memory_order_relaxed) * 0.01f;
    const float speedHz    = speedParam->load   (std::memory_order_relaxed);
    const float trimDb     = trimParam->load    (std::memory_order_relaxed);

    const int activeChannels = std::min (numChannels, 2);

    for (int i = 0; i < numSamples; ++i)
    {
        if (controlCountdown <= 0)
        {
            updateControlBlock (currentAmt, driftAmt, leanAmt, speedHz, trimDb);
            controlCountdown = kControlBlockSize;
        }
        --controlCountdown;

        for (int chIdx = 0; chIdx < activeChannels; ++chIdx)
        {
            auto& ch = channels[static_cast<size_t> (chIdx)];
            float* data = buffer.getWritePointer (chIdx);

            ch.curGain += ch.stepGain;
            float sig = data[i] * ch.curGain;

            // 1. 4-Band Cytomic TPT State-Variable Filter spectral shaping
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

            // 2. 3-Stage Cascaded All-Pass Phase Dispersion (liquid 3D stereo motion)
            for (int a = 0; a < kNumAllPass; ++a)
            {
                auto& ap = ch.allPassStages[static_cast<size_t> (a)];
                ap.curCoeff += ap.stepCoeff;

                const float apOut = ap.curCoeff * sig + ap.z1;
                ap.z1 = sig - ap.curCoeff * apOut;
                sig = apOut;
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
