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
    static constexpr int kControlBlockSize = 32;

    // Cytomic Topology-Preserving Transform (TPT) State-Variable Filter band
    struct TptSvfBand
    {
        float ic1eq = 0.0f;
        float ic2eq = 0.0f;

        float curG = 0.01f, stepG = 0.0f;
        float curK = 1.414f, stepK = 0.0f;
        float curM0 = 1.0f, stepM0 = 0.0f;
        float curM1 = 0.0f, stepM1 = 0.0f;
        float curM2 = 0.0f, stepM2 = 0.0f;
    };

    struct ChannelState
    {
        // Deterministic static component tolerances (populated from Analog Channel Seed)
        float staticGainDb = 0.0f;
        std::array<float, kNumBands> staticBandDb {};
        std::array<float, kNumBands> staticFreqOffset {};

        // Ornstein-Uhlenbeck random walk states
        float ouGain = 0.0f;
        std::array<float, kNumBands> ouBandDb {};
        std::array<float, kNumBands> ouBandFreq {};

        // Slewed broadband gain
        float curGain = 1.0f, stepGain = 0.0f;

        // 4-band State-Variable Filter chain
        std::array<TptSvfBand, kNumBands> bands;
    };

    void reseedChannelTolerances (int seedValue);
    float nextGaussianApprox();
    void updateControlBlock (float currentAmt, float toleranceAmt, float speedHz, float wanderAmt);

    double currentSampleRate = 44100.0;
    int controlCountdown = 0;
    int lastSeed = -1;
    uint32_t rngState = 0x12345678u;

    std::array<ChannelState, 2> channels;

    std::atomic<float>* currentParam   = nullptr;
    std::atomic<float>* toleranceParam = nullptr;
    std::atomic<float>* speedParam     = nullptr;
    std::atomic<float>* wanderParam    = nullptr;
    std::atomic<float>* seedParam      = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UPCStochasticDriftProcessor)
};
