// JamRack 0.2.0: the controls the rack view adds to MidPluck's widgets
// (plugin/src/ui, reused unchanged). Same look (jamrack::LookAndFeel, the
// JAMRACK tokens and fonts), every control bound to a parameter through a JUCE
// attachment. Message thread only.
#pragma once

#include "ui/JamrackLookAndFeel.h"   // plugin/src/ui (MidPluck's look, shared)

#include <juce_audio_processors/juce_audio_processors.h>

#include <functional>

namespace jamrack::ui
{
    /**
     * A choice parameter as an amber LCD between two arrows (the PRESET selector of
     * 0.1.0, generalised): a click on the name opens the list, the wheel and the arrows
     * step through it. `menu` may build a structured menu (item ids = index + 1);
     * `choose` replaces "set the parameter" (the analog presets also load their envelope).
     */
    class ChoiceSelector final : public juce::Component,
                                 public juce::SettableTooltipClient
    {
    public:
        using MenuBuilder = std::function<juce::PopupMenu (int current)>;
        using Chooser = std::function<void (int index)>;

        ChoiceSelector (juce::RangedAudioParameter& p, MenuBuilder menu = {}, Chooser choose = {});

        void setTooltip (const juce::String& t) override;
        int getIndex() const noexcept { return index; }
        void step (int delta);
        /** A text drawn instead of the choice's name (e.g. a file name for "File"); empty = the name. */
        void setOverride (const juce::String& text);
        /** Width of the two arrow buttons (24 by default; 16 for a narrow selector). */
        void setArrowWidth (int w);

        void resized() override;
        void paint (juce::Graphics&) override;
        void mouseDown (const juce::MouseEvent&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    private:
        void choose (int i);

        juce::SharedResourcePointer<Fonts> fonts;
        juce::RangedAudioParameter& param;
        juce::ParameterAttachment attachment;
        juce::StringArray names;
        MenuBuilder menuBuilder;
        Chooser chooser;
        juce::TextButton prev, next;
        juce::Rectangle<float> lcd;
        juce::Font nameFont { juce::FontOptions {} };
        juce::String overrideText;
        GlowText glow;
        int index = 0;
        int arrowWidth = 24;
        float wheel = 0.0f;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChoiceSelector)
    };

    /** "- A0 +": a compact stepper for an integer parameter (narrow buttons), its value shown
     *  through `format` (a note name for LOW KEY / HIGH KEY, "+1" for OCT), label below. */
    class CompactStepper final : public juce::Component,
                                 public juce::SettableTooltipClient
    {
    public:
        using Formatter = std::function<juce::String (int)>;
        CompactStepper (juce::RangedAudioParameter& p, const juce::String& label, Formatter format);
        void setTooltip (const juce::String& t) override;
        void resized() override;
        void paint (juce::Graphics&) override;
        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
        void mouseDoubleClick (const juce::MouseEvent&) override;

    private:
        void step (int delta);

        juce::SharedResourcePointer<Fonts> fonts;
        juce::RangedAudioParameter& param;
        juce::TextButton minus, plus;
        juce::ParameterAttachment attachment;
        juce::String label;
        Formatter format;
        int value = 60, minValue = 0, maxValue = 127;
        juce::Rectangle<float> readout, labelArea;
        juce::Font valueFont { juce::FontOptions {} }, labelFont { juce::FontOptions {} };
        float wheelAccum = 0.0f;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompactStepper)
    };

    /** A signed integer as the steppers show it: "+2", "0", "-3" (true minus). */
    juce::String signedText (int v);

    /** A square button that stays lit while its bool parameter is on (SOLO "S"). */
    class LatchButton final : public juce::Button
    {
    public:
        LatchButton (juce::RangedAudioParameter& p, const juce::String& text, juce::Colour litColour);
        void paintButton (juce::Graphics&, bool hover, bool down) override;
        void clicked() override;

    private:
        juce::SharedResourcePointer<Fonts> fonts;
        juce::ParameterAttachment attachment;
        juce::Colour lit;
        bool on = false;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LatchButton)
    };

    /** A small square action button (add, remove, move, load...) with the JAMRACK face. */
    class SquareButton final : public juce::Button
    {
    public:
        explicit SquareButton (const juce::String& text, float textPx = 14.0f);
        void paintButton (juce::Graphics&, bool hover, bool down) override;
        /** The width of its text as drawn (the layout checks). */
        float textWidth() const;

    private:
        juce::SharedResourcePointer<Fonts> fonts;
        float px;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SquareButton)
    };

    /** The GM SOUND menu: the 16 GM families of 8, then the drum kits. */
    juce::PopupMenu gmSoundMenu (int current);
}
