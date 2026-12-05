#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <cstdint>
#include <vector>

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
    struct ChannelState
    {
        float ouGain = 0.0f;
        float ouTilt = 0.0f;
        float ouTime = 0.0f;

        float curGain = 1.0f, stepGain = 0.0f;
        float curLfGain = 1.0f, stepLfGain = 0.0f;
        float curHfGain = 1.0f, stepHfGain = 0.0f;
        float curApCoeff = 0.35f, stepApCoeff = 0.0f;
        float curDelaySamples = 12.0f, stepDelaySamples = 0.0f;

        float lpState = 0.0f;
        float apZ1 = 0.0f;

        std::vector<float> delayBuffer;
        int writeIndex = 0;
    };

    static constexpr int kControlBlockSize = 32;
    static constexpr int kDelayBufferSize = 256;
    static constexpr int kDelayBufferMask = kDelayBufferSize - 1;

    float nextGaussianApprox();
    void updateControlBlock (float currentAmt, float rateHz, float spreadAmt, float mixAmt, float outTrimDb);

    double currentSampleRate = 44100.0;
    float lpCrossoverCoeff = 0.15f;
    int controlCountdown = 0;

    float curMix = 1.0f, stepMix = 0.0f;
    float curOutGain = 1.0f, stepOutGain = 0.0f;

    uint32_t rngState = 0x12345678u;
    std::array<ChannelState, 2> channels;

    std::atomic<float>* currentParam = nullptr;
    std::atomic<float>* rateParam    = nullptr;
    std::atomic<float>* spreadParam  = nullptr;
    std::atomic<float>* mixParam     = nullptr;
    std::atomic<float>* trimParam    = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UPCStochasticDriftProcessor)
};
