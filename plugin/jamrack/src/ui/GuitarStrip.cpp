#include "GuitarStrip.h"

#include "ui/PlayPanel.h"      // NoteDisplay::noteName

#include <cmath>

namespace jamrack::ui
{
    namespace
    {
        namespace mid = midpluck::params::id;
        constexpr int margin = 28;
        constexpr int knobW = 42, knobY = 6, knobStep = 46;
        constexpr int modeX = 92, modeW = 176;
        const juce::Rectangle<int> readout { 286, 11, 178, 60 };
        constexpr int knobsX = 480;
        constexpr int styleX = 678, styleW = 198;
        constexpr int arpX = 890;
        constexpr int barW = 118;

        juce::RangedAudioParameter& param (JamRackProcessor& p, const char* id)
        {
            auto* rp = p.apvts.getParameter (id);
            jassert (rp != nullptr);
            return *rp;
        }

        juce::String gainText (double v)
        {
            if (v <= 0.0)
                return "-inf";
            const double db = 20.0 * std::log10 (v);
            const int r = (int) std::floor (db + 0.5);
            return (v >= 1.0 ? "+" : "") + juce::String (r == 0 && v < 1.0 ? 0 : r) + "dB";
        }
        juce::String percentText (double v) { return juce::String ((int) std::floor (v * 100.0 + 0.5)); }
        juce::String arpText (double v) { return midpluck::params::arpHostText ((float) v); }

        void drawPlate (juce::Graphics& g, juce::Rectangle<float> all, juce::Colour top, juce::Colour bottom)
        {
            const auto plate = all.reduced (2.0f);
            const float cr = 10.0f;
            g.setColour (juce::Colours::black.withAlpha (0.5f));
            g.fillRoundedRectangle (plate.translated (0.0f, 1.5f), cr);
            g.setGradientFill (juce::ColourGradient (top, 0.0f, plate.getY(), bottom, 0.0f, plate.getBottom(), false));
            g.fillRoundedRectangle (plate, cr);
            g.setColour (colours::line);
            g.drawRoundedRectangle (plate.reduced (0.5f), cr, 1.0f);
        }
    }

    GuitarStrip::GuitarStrip (JamRackProcessor& p)
        : processor (p),
          mode (param (p, mid::mode), { "MONO", "POLY" }, Segmented::Look::switches),
          gain (param (p, mid::gain), "GAIN", gainText),
          sens (param (p, mid::sens), "SENS", percentText),
          decay (param (p, mid::decay), "DECAY", percentText),
          dyn (param (p, mid::dyn), "DYN", percentText),
          style (param (p, mid::style), midpluck::params::styleChoices(), Segmented::Look::switches),
          arpeggio (param (p, mid::arpeggio), "ARP", arpText),
          noteColour (colours::noteIdle)
    {
        setOpaque (true);
        mode.setSuperscript (1, juce::String (juce::CharPointer_UTF8 ("\xce\xb2")));
        mode.setWheelEnabled (false);       // a wheel notch while scrolling must not switch the engine
        mode.setTitle ("MODE");
        style.setTextSize (12.0f);
        style.setTitle ("STYLE");

        mode.setTooltip ("MONO: one note at a time, with pitch bend. POLY (beta): several notes, no bend, plucked notes only.");
        gain.setTooltip ("GAIN: input level before the engines (the DRY guitar is not changed).");
        sens.setTooltip ("SENS: attack threshold, -36 to -60 dBFS (MONO only).");
        decay.setTooltip ("DECAY: the note ends 15 to 45 dB below its peak (MONO only).");
        dyn.setTooltip ("DYN: velocity dynamics, 0 = every note at full velocity (MONO and POLY).");
        style.setTooltip ("STYLE (POLY only). CHORDS: more chord notes, a few more wrong ones. LINES: cleaner single notes. "
                          "AUTO: switches by itself (recommended); the position it runs on is outlined.");
        arpeggio.setTooltip ("ARPEGGIO (POLY only): also catches soft notes over a ringing chord. OFF = clear attacks only.");

        for (juce::Component* c : std::initializer_list<juce::Component*> { &mode, &gain, &sens, &decay, &dyn, &style, &arpeggio })
            addAndMakeVisible (c);
        refresh();
    }

    void GuitarStrip::resized()
    {
        // the switches keep 4 px around their buttons for the lit one's glow
        mode.setBounds (modeX - 4, 26 - 4, modeW + 8, 30 + 8);
        const int knobH = Knob::heightForWidth (knobW);
        Knob* knobs[4] = { &gain, &sens, &decay, &dyn };
        for (int i = 0; i < 4; ++i)
            knobs[i]->setBounds (knobsX + i * knobStep, knobY, knobW, knobH);
        style.setBounds (styleX - 4, 26 - 4, styleW + 8, 30 + 8);
        arpeggio.setBounds (arpX, knobY, knobW, knobH);
    }

    void GuitarStrip::paint (juce::Graphics& g)
    {
        using namespace colours;
        g.fillAll (bg);
        drawPlate (g, getLocalBounds().toFloat(), faceTop, faceBottom);
        g.setFont (fonts->get (Face::labelSemi, 14.0f, 0.1f));
        g.setColour (amber);
        g.drawText ("GUITAR", juce::Rectangle<int> (margin, 26, 62, 30), juce::Justification::centredLeft, false);

        // the readout: the input level, then the note(s)
        const auto box = readout.toFloat();
        drawRecessed (g, box.reduced (0.5f), 6.0f, lcdBg);
        const auto inner = box.reduced (10.0f, 6.0f);
        const auto top = inner.withHeight (14.0f);
        g.setFont (fonts->get (Face::mono, 10.5f));
        g.setColour (dim);
        g.drawText ("IN", top.withWidth (18.0f), juce::Justification::centredLeft, false);
        const auto track = juce::Rectangle<float> (top.getX() + 20.0f, top.getCentreY() - 2.5f, (float) barW, 5.0f);
        g.setColour (ledOff);
        g.fillRoundedRectangle (track, 2.0f);
        if (shownBar > 0)
        {
            const bool hot = shownDb > -6.0f;
            g.setColour (hot ? red : (shownDb > -18.0f ? amber : green));
            g.fillRoundedRectangle (track.withWidth ((float) shownBar), 2.0f);
        }
        g.setFont (fonts->get (Face::brandHeavy, 22.0f));
        g.setColour (noteColour);
        g.drawText (shownNote, inner.withTrimmedTop (16.0f), juce::Justification::centredLeft, true);

        g.setColour (lineSoft);
        for (const int x : { knobsX - 9, styleX - 14 })
            g.fillRect (juce::Rectangle<float> ((float) x, 10.0f, 1.0f, (float) height - 20.0f));
    }

    void GuitarStrip::refresh()
    {
        const auto relaxed = std::memory_order_relaxed;
        const auto& m = processor.guitar.meters;
        const auto value = [this] (const char* id) { return processor.apvts.getRawParameterValue (id)->load (std::memory_order_relaxed); };
        const bool poly = value (mid::mode) >= 0.5f;
        const bool bypassed = value (mid::bypass) >= 0.5f;
        const bool polyReady = m.polyReady.load (relaxed);

        if ((int) poly != lastPoly)
        {
            lastPoly = (int) poly;
            for (juce::Component* c : std::initializer_list<juce::Component*> { &sens, &decay })    // DYN serves both engines
                c->setAlpha (poly ? 0.45f : 1.0f);
            for (juce::Component* c : std::initializer_list<juce::Component*> { &style, &arpeggio })
                c->setAlpha (poly ? 1.0f : 0.45f);
        }

        // the position STYLE AUTO runs on now, outlined (as on the GUITAR face)
        int mark = -1;
        if (poly && ! bypassed && polyReady && juce::roundToInt (value (mid::style)) == midpluck::params::styleAuto)
        {
            const int now = m.polyStyle.load (relaxed);
            if (now == (int) midpluck::poly::Style::Chords) mark = midpluck::params::styleChords;
            else if (now == (int) midpluck::poly::Style::Lines) mark = midpluck::params::styleLines;
        }
        style.setMarked (mark);

        // the level: up at once, down 1.2 dB per frame (as the GUITAR face)
        float db = m.db.load (relaxed);
        db = std::isfinite (db) ? juce::jlimit (-60.0f, 0.0f, db) : -60.0f;
        shownDb = db >= shownDb ? db : juce::jmax (db, shownDb - 1.2f);
        const int bar = bypassed ? 0 : juce::roundToInt ((float) barW * (shownDb + 60.0f) / 60.0f);

        juce::String text ("-");            // the brand face has no em dash
        juce::Colour colour = colours::noteIdle;
        if (bypassed)
            text = "BYPASSED";
        else if (poly && ! polyReady)
            text = juce::String (juce::CharPointer_UTF8 ("loading\xe2\x80\xa6"));
        else if (poly)
        {
            const juce::uint64 bits[2] = { processor.guitarNotes[0].load (relaxed), processor.guitarNotes[1].load (relaxed) };
            juce::StringArray names;
            int count = 0;
            for (int k = 0; k < 128; ++k)
                if ((bits[k >> 6] >> (k & 63)) & 1)
                {
                    if (count < 3)
                        names.add (NoteDisplay::noteName (k));
                    ++count;
                }
            if (count > 0)
            {
                text = names.joinIntoString (" ") + (count > 3 ? " +" + juce::String (count - 3) : juce::String());
                colour = colours::teal;
            }
        }
        else
        {
            const int held = m.notesHeld.load (relaxed) > 0 ? m.noteOut.load (relaxed) : -1;
            const float f = m.midiF.load (relaxed);
            if (held >= 0)
            {
                text = NoteDisplay::noteName (held);
                colour = colours::teal;
            }
            else if (std::isfinite (f))
            {
                text = NoteDisplay::noteName (juce::jlimit (0, 127, (int) std::lround (f)));
                colour = colours::amber;
            }
        }
        if (bar != shownBar || text != shownNote || colour != noteColour)
        {
            shownBar = bar;
            shownNote = text;
            noteColour = colour;
            repaint (readout);
        }
    }
}
