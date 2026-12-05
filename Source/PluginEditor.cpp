#include "PluginEditor.h"

UPCStochasticDriftEditor::UPCStochasticDriftEditor (UPCStochasticDriftProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p)
{
    getLookAndFeel().setColour (juce::Slider::rotarySliderOutlineColourId, juce::Colour (0xff262c36));
    getLookAndFeel().setColour (juce::Slider::textBoxTextColourId,         juce::Colour (0xffd8e2ec));
    getLookAndFeel().setColour (juce::Slider::textBoxOutlineColourId,      juce::Colours::transparentBlack);
    getLookAndFeel().setColour (juce::Slider::textBoxBackgroundColourId,   juce::Colour (0xff12161c));

    setupKnob (currentKnob,   "current",   "CURRENT",   juce::Colour (0xff38bdf8));
    setupKnob (toleranceKnob, "tolerance", "TOLERANCE", juce::Colour (0xff34d399));
    setupKnob (speedKnob,     "speed",     "SPEED",     juce::Colour (0xff60a5fa));
    setupKnob (wanderKnob,    "wander",    "WANDER",    juce::Colour (0xffa78bfa));
    setupKnob (seedKnob,      "seed",      "SEED",      juce::Colour (0xfffbbf24));

    setSize (500, 210);
}

void UPCStochasticDriftEditor::setupKnob (KnobControl& knob, const juce::String& paramID,
                                          const juce::String& labelText, juce::Colour accentColour)
{
    knob.slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    knob.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 72, 20);
    knob.slider.setColour (juce::Slider::rotarySliderFillColourId, accentColour);
    knob.slider.setColour (juce::Slider::thumbColourId,            accentColour);
    addAndMakeVisible (knob.slider);

    knob.label.setText (labelText, juce::dontSendNotification);
    knob.label.setJustificationType (juce::Justification::centred);
    knob.label.setFont (juce::FontOptions (11.5f, juce::Font::bold));
    knob.label.setColour (juce::Label::textColourId, juce::Colour (0xff9fb3c8));
    addAndMakeVisible (knob.label);

    knob.attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (
        audioProcessor.apvts, paramID, knob.slider);
}

void UPCStochasticDriftEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff161b22));

    g.setColour (juce::Colour (0xff0d1117));
    g.fillRect (0, 0, getWidth(), 42);

    g.setColour (juce::Colour (0xff30363d));
    g.drawHorizontalLine (42, 0.0f, static_cast<float> (getWidth()));

    g.setColour (juce::Colour (0xfff0f6fc));
    g.setFont (juce::FontOptions (14.5f, juce::Font::bold));
    g.drawText ("UP-C STOCHASTIC DRIFT", 16, 0, 260, 42, juce::Justification::centredLeft);

    g.setColour (juce::Colour (0xff7d8590));
    g.setFont (juce::FontOptions (11.5f, juce::Font::plain));
    g.drawText ("UP-C STUDIOS // DUAL-MONO CURRENT & TOLERANCE", 210, 0, getWidth() - 226, 42,
                juce::Justification::centredRight);
}

void UPCStochasticDriftEditor::resized()
{
    auto area = getLocalBounds().withTrimmedTop (54).reduced (14, 8);
    const int columnWidth = area.getWidth() / 5;

    auto layoutColumn = [&] (KnobControl& knob)
    {
        auto col = area.removeFromLeft (columnWidth).reduced (4, 0);
        knob.label.setBounds (col.removeFromTop (18));
        knob.slider.setBounds (col);
    };

    layoutColumn (currentKnob);
    layoutColumn (toleranceKnob);
    layoutColumn (speedKnob);
    layoutColumn (wanderKnob);
    layoutColumn (seedKnob);
}
