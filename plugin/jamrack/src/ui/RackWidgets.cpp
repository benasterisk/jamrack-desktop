#include "RackWidgets.h"

#include "gm/GmHost.h"
#include "rack/RackParams.h"

#include <cmath>

namespace jamrack::ui
{
    using namespace jamrack::colours;

    namespace
    {
        // the arrows of the selectors come from the system font (the embedded fonts have none).
        // macOS: its large triangles are as wide as the whole 16-pixel button, the small ones fit
       #if JUCE_MAC
        constexpr const char* arrowPrev = "\xe2\x97\x82";      // U+25C2
        constexpr const char* arrowNext = "\xe2\x96\xb8";      // U+25B8
       #else
        constexpr const char* arrowPrev = "\xe2\x97\x80";      // U+25C0
        constexpr const char* arrowNext = "\xe2\x96\xb6";      // U+25B6
       #endif
    }

    //==============================================================================
    ChoiceSelector::ChoiceSelector (juce::RangedAudioParameter& p, MenuBuilder menu, Chooser choose)
        : param (p),
          attachment (p, [this] (float v) { index = juce::roundToInt (v); repaint(); }, nullptr),
          menuBuilder (std::move (menu)),
          chooser (std::move (choose)),
          prev (juce::String (juce::CharPointer_UTF8 (arrowPrev))),
          next (juce::String (juce::CharPointer_UTF8 (arrowNext)))
    {
        if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (&p))
            names = c->choices;
        for (auto* b : { &prev, &next })
        {
            b->setWantsKeyboardFocus (false);
            addAndMakeVisible (*b);
        }
        prev.onClick = [this] { step (-1); };
        next.onClick = [this] { step (1); };
        nameFont = fonts->get (Face::monoMedium, 13.5f);
        attachment.sendInitialUpdate();
    }

    void ChoiceSelector::setTooltip (const juce::String& t)
    {
        SettableTooltipClient::setTooltip (t);
        prev.setTooltip (t);
        next.setTooltip (t);
    }

    void ChoiceSelector::setOverride (const juce::String& text)
    {
        if (text != overrideText)
        {
            overrideText = text;
            repaint();
        }
    }

    void ChoiceSelector::setArrowWidth (int w)
    {
        arrowWidth = w;
        nameFont = fonts->get (Face::monoMedium, w < 20 ? 12.5f : 13.5f);   // narrow selectors: a smaller name
        resized();
        repaint();
    }

    void ChoiceSelector::choose (int i)
    {
        const int n = juce::jmax (1, names.size());
        i = ((i % n) + n) % n;
        if (chooser != nullptr)
            chooser (i);
        else
            attachment.setValueAsCompleteGesture ((float) i);
    }

    void ChoiceSelector::step (int delta) { choose (index + delta); }

    void ChoiceSelector::resized()
    {
        auto r = getLocalBounds();
        const int b = juce::jmin (arrowWidth, r.getHeight());
        prev.setBounds (r.removeFromLeft (b));
        next.setBounds (r.removeFromRight (b));
        lcd = r.reduced (4, 0).toFloat();
    }

    void ChoiceSelector::paint (juce::Graphics& g)
    {
        drawRecessed (g, lcd, 5.0f, lcdBg);
        const juce::String text = overrideText.isNotEmpty() ? overrideText : names[index];
        glow.draw (g, text, nameFont, lcd.reduced (6.0f, 0.0f), juce::Justification::centred,
                   lcdTxt, amber.withAlpha (0.3f), 5.0f);
    }

    void ChoiceSelector::mouseDown (const juce::MouseEvent& e)
    {
        if (! lcd.contains (e.position))
            return;
        juce::PopupMenu m;
        if (menuBuilder != nullptr)
            m = menuBuilder (index);
        else
            for (int i = 0; i < names.size(); ++i)
                m.addItem (i + 1, names[i], true, i == index);
        juce::Component::SafePointer<ChoiceSelector> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                         [safe] (int result)
                         {
                             if (safe != nullptr && result > 0)
                                 safe->choose (result - 1);
                         });
    }

    void ChoiceSelector::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w)
    {
        wheel += w.deltaY;
        if (std::abs (wheel) >= 0.12f)
        {
            step (wheel > 0 ? -1 : 1);
            wheel = 0.0f;
        }
    }

    //==============================================================================
    CompactStepper::CompactStepper (juce::RangedAudioParameter& p, const juce::String& l, Formatter f)
        : param (p),
          minus (juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92"))),
          plus ("+"),
          attachment (p, [this] (float v) { value = juce::roundToInt (v); repaint (readout.getSmallestIntegerContainer()); }, nullptr),
          label (l),
          format (std::move (f))
    {
        const auto range = p.getNormalisableRange();
        minValue = juce::roundToInt (range.start);
        maxValue = juce::roundToInt (range.end);
        for (auto* b : { &minus, &plus })
        {
            b->setRepeatSpeed (420, 90);
            b->setWantsKeyboardFocus (false);
            addAndMakeVisible (*b);
        }
        minus.onClick = [this] { step (-1); };
        plus.onClick = [this] { step (1); };
        valueFont = fonts->get (Face::monoMedium, 13.0f);
        labelFont = fonts->get (Face::labelMedium, 11.5f, 0.12f);
        attachment.sendInitialUpdate();
    }

    void CompactStepper::setTooltip (const juce::String& t)
    {
        SettableTooltipClient::setTooltip (t);
        minus.setTooltip (t);
        plus.setTooltip (t);
    }

    void CompactStepper::step (int delta)
    {
        const int v = juce::jlimit (minValue, maxValue, value + delta);
        if (v != value)
            attachment.setValueAsCompleteGesture ((float) v);
    }

    void CompactStepper::resized()
    {
        const float h = juce::jlimit (16.0f, 24.0f, (float) getHeight() - 15.0f);
        const float b = 16.0f, gap = 2.0f;
        minus.setBounds (0, 0, (int) b, (int) h);
        plus.setBounds (getWidth() - (int) b, 0, (int) b, (int) h);
        readout = { b + gap, 0.0f, (float) getWidth() - 2.0f * (b + gap), h };
        labelArea = { 0.0f, h + 1.0f, (float) getWidth(), 14.0f };
    }

    void CompactStepper::paint (juce::Graphics& g)
    {
        drawRecessed (g, readout, 4.0f, lcdBg);
        g.setFont (valueFont);
        g.setColour (lcdTxt);
        g.drawText (format != nullptr ? format (value) : juce::String (value), readout.translated (0.0f, 0.5f),
                    juce::Justification::centred, false);
        g.setFont (labelFont);
        g.setColour (dim);
        g.drawText (label, labelArea, juce::Justification::centred, false);
    }

    void CompactStepper::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
    {
        wheelAccum += wheel.deltaY * (wheel.isReversed ? -1.0f : 1.0f);
        if (std::abs (wheelAccum) >= 0.12f)
        {
            step (wheelAccum > 0.0f ? 1 : -1);
            wheelAccum = 0.0f;
        }
    }

    void CompactStepper::mouseDoubleClick (const juce::MouseEvent& e)
    {
        if (readout.contains (e.position))
            attachment.setValueAsCompleteGesture (param.convertFrom0to1 (param.getDefaultValue()));
    }

    juce::String signedText (int v)
    {
        return v > 0 ? "+" + juce::String (v)
                     : (v < 0 ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92")) + juce::String (-v) : juce::String ("0"));
    }

    //==============================================================================
    LatchButton::LatchButton (juce::RangedAudioParameter& p, const juce::String& text, juce::Colour litColour)
        : juce::Button (text),
          attachment (p, [this] (float v) { on = v >= 0.5f; repaint(); }, nullptr),
          lit (litColour)
    {
        setWantsKeyboardFocus (false);
        attachment.sendInitialUpdate();
    }

    void LatchButton::clicked() { attachment.setValueAsCompleteGesture (on ? 0.0f : 1.0f); }

    void LatchButton::paintButton (juce::Graphics& g, bool hover, bool down)
    {
        const auto r = getLocalBounds().toFloat();
        drawButtonFace (g, r, 5.0f, hover, down, on, lit.darker (0.4f));
        g.setFont (fonts->get (Face::labelSemi, 14.0f, 0.1f));
        g.setColour (on ? lit : (hover ? txt : dim.withAlpha (1.0f)));
        g.drawText (getButtonText(), r.translated (0.0f, down ? 0.5f : 0.0f), juce::Justification::centred, false);
    }

    //==============================================================================
    SquareButton::SquareButton (const juce::String& text, float textPx) : juce::Button (text), px (textPx)
    {
        setWantsKeyboardFocus (false);
    }

    void SquareButton::paintButton (juce::Graphics& g, bool hover, bool down)
    {
        const auto r = getLocalBounds().toFloat();
        drawButtonFace (g, r, 5.0f, hover && isEnabled(), down, false);
        const auto label = getButtonText();
        const auto f = fonts->get (Face::labelSemi, px, 0.06f);
        const auto alt = fonts->get (Face::brand, px * 0.8f);
        g.setColour (! isEnabled() ? dim.withAlpha (0.35f) : (hover || down ? txt : dim.withAlpha (1.0f)));
        arrangeLine (label, f, alt, r.translated (0.0f, down ? 0.5f : 0.0f), juce::Justification::centred).draw (g);
    }

    float SquareButton::textWidth() const
    {
        const auto f = fonts->get (Face::labelSemi, px, 0.06f);
        const auto alt = fonts->get (Face::brand, px * 0.8f);
        return arrangeLine (getButtonText(), f, alt, getLocalBounds().toFloat().withWidth (4000.0f), juce::Justification::centredLeft)
                   .getBoundingBox (0, -1, true).getWidth();
    }

    //==============================================================================
    juce::PopupMenu gmSoundMenu (int current)
    {
        static const char* const families[16] = {
            "Pianos", "Chromatic percussion", "Organs", "Guitars", "Basses", "Strings", "Ensembles", "Brass",
            "Reeds", "Pipes", "Synth leads", "Synth pads", "Synth effects", "Ethnic", "Percussive", "Sound effects"
        };
        juce::PopupMenu m;
        for (int f = 0; f < 16; ++f)
        {
            juce::PopupMenu sub;
            bool has = false;
            for (int i = f * 8; i < f * 8 + 8; ++i)
            {
                sub.addItem (i + 1, juce::String (i + 1) + "  " + gm::soundName (i), true, i == current);
                has = has || i == current;
            }
            m.addSubMenu (families[f], sub, true, nullptr, has);
        }
        juce::PopupMenu kits;
        bool hasKit = false;
        for (int i = gm::firstKitIndex(); i < gm::numSounds(); ++i)
        {
            kits.addItem (i + 1, juce::String (gm::soundName (i)).fromFirstOccurrenceOf (": ", false, false), true, i == current);
            hasKit = hasKit || i == current;
        }
        m.addSeparator();
        m.addSubMenu ("Drum kits", kits, true, nullptr, hasKit);
        return m;
    }
}
