#pragma once

#include "PluginProcessor.h"
#include <juce_gui_basics/juce_gui_basics.h>

class UPCStochasticDriftEditor final : public juce::AudioProcessorEditor
{
public:
    explicit UPCStochasticDriftEditor (UPCStochasticDriftProcessor&);
    ~UPCStochasticDriftEditor() override = default;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct KnobControl
    {
        juce::Slider slider;
        juce::Label label;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };

    void setupKnob (KnobControl& knob, const juce::String& paramID,
                    const juce::String& labelText, juce::Colour accentColour);

    UPCStochasticDriftProcessor& audioProcessor;

    KnobControl currentKnob;
    KnobControl toleranceKnob;
    KnobControl speedKnob;
    KnobControl wanderKnob;
    KnobControl seedKnob;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UPCStochasticDriftEditor)
};
