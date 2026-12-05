#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <cstdint>

class UPCStochasticDriftProcessor final : public juce::AudioProcessor
{
public:
    UPCStochasticDriftProcessor();
    ~UPCStochasticDriftProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    juce::AudioProcessorValueTreeState apvts;

private:
    static constexpr int kNumBands = 4;
    static constexpr int kNumAllPass = 3;
    static constexpr int kControlBlockSize = 32;

    // Cytomic Topology-Preserving Transform (TPT) State-Variable Filter band
    struct TptSvfBand
    {
        float ic1eq = 0.0f;
        float ic2eq = 0.0f;

        float curG = 0.01f, stepG = 0.0f;
        float curK = 1.0f,  stepK = 0.0f;
        float curM0 = 1.0f, stepM0 = 0.0f;
        float curM1 = 0.0f, stepM1 = 0.0f;
        float curM2 = 0.0f, stepM2 = 0.0f;
    };

    // First-order unity-gain all-pass stage for liquid phase dispersion
    struct FirstOrderAllPass
    {
        float z1 = 0.0f;
        float curCoeff = 0.0f;
        float stepCoeff = 0.0f;
    };

    struct ChannelState
    {
        // Unlinked dual-mono component offsets (Left vs. Right asymmetry)
        float staticGainDb = 0.0f;
        std::array<float, kNumBands> staticBandDb {};
        std::array<float, kNumBands> staticFreqOffset {};
        std::array<float, kNumAllPass> staticApOffset {};

        // Ornstein-Uhlenbeck stochastic electrical current states
        float ouGain = 0.0f;
        std::array<float, kNumBands> ouBandDb {};
        std::array<float, kNumBands> ouBandFreq {};
        std::array<float, kNumAllPass> ouApFreq {};

        // Slewed broadband gain
        float curGain = 1.0f, stepGain = 0.0f;

        // 4-band State-Variable Filter + 3-stage All-Pass phase dispersion
        std::array<TptSvfBand, kNumBands> bands;
        std::array<FirstOrderAllPass, kNumAllPass> allPassStages;
    };

    void initDualMonoTolerances();
    float nextGaussianApprox();
    void updateControlBlock (float currentAmt, float driftAmt, float leanAmt,
                             float speedHz, float trimDb);

    double currentSampleRate = 44100.0;
    int controlCountdown = 0;
    uint32_t rngState = 0x5EED1974u;

    std::array<ChannelState, 2> channels;

    std::atomic<float>* currentParam = nullptr;
    std::atomic<float>* driftParam   = nullptr;
    std::atomic<float>* leanParam    = nullptr;
    std::atomic<float>* speedParam   = nullptr;
    std::atomic<float>* trimParam    = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UPCStochasticDriftProcessor)
};
