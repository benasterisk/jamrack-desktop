#include "PlayPanel.h"

#include "GuitarProfiles.h"
#include "JamRackParams.h"
#include "ui/CalibrationDialog.h"

#include <cmath>

namespace jamrack::ui
{
    namespace
    {
        namespace jid = jamrack::params::id;
        namespace mid = midpluck::params::id;
        constexpr int margin = 28;
        constexpr int titleY = 8, titleH = 14;
        const juce::Rectangle<int> noteArea { margin, 26, 340, 100 };
        const juce::Rectangle<int> profileArea { 382, 8, 146, 120 };
        const juce::Rectangle<int> evenArea { 540, 8, 150, 120 };
        const juce::Rectangle<int> limArea { 704, 8, 228, 120 };

        juce::RangedAudioParameter& param (JamRackProcessor& p, const char* id)
        {
            auto* rp = p.apvts.getParameter (id);
            jassert (rp != nullptr);
            return *rp;
        }

        juce::String ceilingText (double db) { return juce::String (db, 1) + "dB"; }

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

    //==============================================================================
    juce::String NoteDisplay::noteName (int midi)
    {
        static const char* const names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        const int m = juce::jlimit (0, 127, midi);
        return juce::String (names[m % 12]) + juce::String (m / 12 - 1);
    }

    void NoteDisplay::setView (const View& v)
    {
        if (shown && v == view)
            return;
        view = v;
        shown = true;
        repaint();
    }

    void NoteDisplay::paint (juce::Graphics& g)
    {
        using namespace colours;
        const auto r = getLocalBounds().toFloat();
        drawRecessed (g, r.reduced (0.5f), 8.0f, lcdBg);
        auto inner = r.reduced (14.0f, 8.0f);
        const auto label = fonts->get (Face::labelSemi, 12.0f, 0.2f);
        const auto small = fonts->get (Face::mono, 12.5f);

        if (view.bypassed)
        {
            g.setFont (fonts->get (Face::brandHeavy, 30.0f));
            g.setColour (noteIdle);
            g.drawText ("BYPASSED", inner, juce::Justification::centred, false);
            return;
        }

        if (view.poly)
        {
            g.setFont (label);
            g.setColour (dim);
            juce::Array<int> notes;
            for (int k = 0; k < 128; ++k)
                if ((view.notes[k >> 6] >> (k & 63)) & 1)
                    notes.add (k);
            g.drawText (juce::String (juce::CharPointer_UTF8 ("POLY  \xc2\xb7  VOICES ")) + juce::String (notes.size()),
                        inner.removeFromTop (16.0f), juce::Justification::centredLeft, false);
            if (! view.polyReady)
            {
                g.setFont (fonts->get (Face::brandHeavy, 28.0f));
                g.setColour (noteIdle);
                g.drawText (juce::String (juce::CharPointer_UTF8 ("loading\xe2\x80\xa6")), inner, juce::Justification::centredLeft, false);
                return;
            }
            juce::String text;
            const int shownMax = 6;
            for (int i = 0; i < juce::jmin (shownMax, notes.size()); ++i)
                text << (i > 0 ? "  " : "") << noteName (notes[i]);
            if (notes.size() > shownMax)
                text << "  +" << (notes.size() - shownMax);
            if (notes.isEmpty())
                text = "-";          // the brand face has no em dash
            float px = 60.0f;
            auto font = fonts->get (Face::brandHeavy, px);
            while (px > 18.0f && juce::GlyphArrangement::getStringWidth (font, text) > inner.getWidth())
            {
                px -= 2.0f;
                font = fonts->get (Face::brandHeavy, px);
            }
            g.setFont (font);
            g.setColour (notes.isEmpty() ? noteIdle : teal);
            g.drawText (text, inner, juce::Justification::centredLeft, false);
            return;
        }

        // MONO: the note heard, big; the tuner on the right
        auto bigArea = inner.removeFromLeft (juce::jmin (210.0f, inner.getWidth() * 0.45f));
        const bool heard = view.heard >= 0;
        const bool held = view.held >= 0;
        const juce::String bigText = heard ? noteName (view.heard) : juce::String ("-");
        float bigPx = 64.0f;
        auto bigFont = fonts->get (Face::brandHeavy, bigPx);
        while (bigPx > 24.0f && juce::GlyphArrangement::getStringWidth (bigFont, bigText) > bigArea.getWidth())
        {
            bigPx -= 2.0f;
            bigFont = fonts->get (Face::brandHeavy, bigPx);
        }
        g.setFont (bigFont);
        g.setColour (! heard ? noteIdle : (held ? teal : amber));
        g.drawText (bigText, bigArea, juce::Justification::centredLeft, false);

        inner.removeFromLeft (10.0f);
        auto top = inner.removeFromTop (18.0f);
        g.setFont (label);
        g.setColour (dim);
        g.drawText (juce::String (juce::CharPointer_UTF8 ("MONO  \xc2\xb7  TUNER")), top, juce::Justification::centredLeft, false);
        // the cents scale: -50 .. +50
        auto scale = inner.removeFromTop (40.0f).reduced (4.0f, 6.0f);
        const float cx = scale.getCentreX();
        g.setColour (lineSoft);
        g.fillRect (juce::Rectangle<float> (scale.getX(), scale.getCentreY() - 1.0f, scale.getWidth(), 2.0f));
        for (int c = -50; c <= 50; c += 10)
        {
            const float x = cx + (float) c / 50.0f * scale.getWidth() * 0.5f;
            const float h = c == 0 ? scale.getHeight() : (c % 50 == 0 ? scale.getHeight() * 0.7f : scale.getHeight() * 0.4f);
            g.setColour (c == 0 ? (heard && std::abs (view.cents) <= 5 ? teal : dim) : lineSoft.brighter (0.3f));
            g.fillRect (juce::Rectangle<float> (x - 0.75f, scale.getCentreY() - h * 0.5f, 1.5f, h));
        }
        if (heard)
        {
            const float x = cx + juce::jlimit (-50.0f, 50.0f, (float) view.cents) / 50.0f * scale.getWidth() * 0.5f;
            g.setColour (std::abs (view.cents) <= 5 ? teal : amber);
            g.fillRoundedRectangle (juce::Rectangle<float> (x - 3.0f, scale.getY() - 2.0f, 6.0f, scale.getHeight() + 4.0f), 2.0f);
        }
        g.setFont (small);
        g.setColour (heard ? lcdTxt : noteIdle);
        juce::String readout = heard ? (view.cents > 0 ? "+" : "") + juce::String (view.cents) + " cents" : juce::String ("no pitch");
        if (held)
            readout << (view.shift != 0 ? juce::String ("   sent ") + noteName (view.held) : juce::String ("   sent")) << "  (MIDI " << view.held << ")";
        g.drawText (readout, inner, juce::Justification::centredLeft, true);
    }

    //==============================================================================
    /** LIMITER: on by default; switching it off asks first. Red when off. */
    class PlayPanel::LimiterButton final : public juce::Button
    {
    public:
        explicit LimiterButton (juce::RangedAudioParameter& p)
            : juce::Button ("LIMITER"),
              attachment (p, [this] (float v) { on = v >= 0.5f; repaint(); }, nullptr)
        {
            setWantsKeyboardFocus (false);
            attachment.sendInitialUpdate();
        }

        bool isOn() const noexcept { return on; }

        void clicked() override
        {
            if (! on)
            {
                attachment.setValueAsCompleteGesture (1.0f);
                return;
            }
            juce::Component::SafePointer<LimiterButton> safe (this);
            juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::WarningIcon, "Turn the safety limiter off?",
                                                "Without it, a loud note, a loud SFZ bank or SYNTH LEVEL up can reach your "
                                                "ears or speakers at full level.",
                                                "Turn it off", "Keep it on", this,
                                                juce::ModalCallbackFunction::create ([safe] (int result)
                                                {
                                                    if (safe != nullptr && result == 1)
                                                        safe->attachment.setValueAsCompleteGesture (0.0f);
                                                }));
        }

        void paintButton (juce::Graphics& g, bool hover, bool down) override
        {
            const auto r = getLocalBounds().toFloat().reduced (1.0f);
            drawButtonFace (g, r, 5.0f, hover, down, true, on ? colours::teal.darker (0.3f) : colours::red);
            if (! on)
            {
                g.setColour (colours::red.withAlpha (0.25f));
                g.fillRoundedRectangle (r.reduced (2.0f), 4.0f);
            }
            drawLed (g, { r.getX() + 12.0f, r.getCentreY() }, 4.0f, on ? colours::teal : colours::red, true);
            g.setFont (fonts->get (Face::labelSemi, 14.0f, 0.12f));
            g.setColour (on ? colours::txt : colours::warnText);
            g.drawText (on ? "LIMITER ON" : "LIMITER OFF", r.withTrimmedLeft (22.0f), juce::Justification::centred, false);
        }

    private:
        juce::SharedResourcePointer<Fonts> fonts;
        juce::ParameterAttachment attachment;
        bool on = true;
    };

    //==============================================================================
    PlayPanel::PlayPanel (JamRackProcessor& p)
        : processor (p),
          evenAttachment (param (p, jid::even), even),
          velocity (param (p, jid::evenVel), "VELOCITY", false),
          ceiling (param (p, jid::ceiling), "CEILING", ceilingText)
    {
        setOpaque (true);
        limiterButton = std::make_unique<LimiterButton> (param (p, jid::limiter));
        even.setWantsKeyboardFocus (false);
        note.setTooltip ("The note detected. MONO: the note heard (amber; teal while it is sent) and how far it is "
                         "from the note, in cents. POLY: the notes sounding, as sent (after OCTAVE / TRANSPOSE).");
        even.setTooltip ("EVEN: every GUITAR note at the same VELOCITY (MONO and POLY), for the sound and the MIDI "
                         "output. Off: the velocities of MidPluck (DYN in MONO). Keyboard and MIDI-input notes keep "
                         "their own velocity.");
        velocity.setTooltip ("The velocity of every guitar note when EVEN is on (1..127, 100 by default).");
        limiterButton->setTooltip ("SAFETY LIMITER on the output (the rack, the DRY guitar, the looper and the "
                                   "metronome): nothing goes above CEILING. On by default; switching it off asks first.");
        ceiling.setTooltip ("CEILING: the highest level that can come out, -24 to 0 dBFS (-6 by default), "
                            "inter-sample peaks included.");
        profileButton.setTooltip ("PROFILE of the POLY bank: GENERIC (built in) or a calibration of your guitar. Click: "
                                  "choose a saved profile, import or export one (the web page's files work), delete one.");
        calibrateButton.setTooltip ("CALIBRATE: measure your guitar for the POLY engine (one pluck per string, about a minute). "
                                    "The profile is saved and used right away.");
        profileButton.setWantsKeyboardFocus (false);
        calibrateButton.setWantsKeyboardFocus (false);
        profileButton.onClick = [this] { showProfileMenu(); };
        calibrateButton.onClick = [this]
        {
            juce::Component::SafePointer<PlayPanel> safe (this);
            CalibrationDialog::show (processor, [safe] (const juce::String&) { if (safe != nullptr) safe->refreshProfile(); });
        };
        for (juce::Component* c : std::initializer_list<juce::Component*> { &note, &even, &velocity, limiterButton.get(), &ceiling,
                                                                            &profileButton, &calibrateButton })
            addAndMakeVisible (c);
        refreshProfile();
        refresh();
    }

    PlayPanel::~PlayPanel() = default;

    //==============================================================================
    void PlayPanel::refreshProfile()
    {
        const auto name = processor.getGuitarProfileName();
        const bool applied = processor.guitar.profileApplied();
        if (name == shownProfileName && applied == shownApplied)
            return;
        shownProfileName = name;
        shownApplied = applied;
        profileButton.setButtonText (name.isEmpty() ? juce::String ("GENERIC") : name);
        if (! applied)
            profileLine = juce::String (juce::CharPointer_UTF8 ("building the bank\xe2\x80\xa6"));
        else if (name.isEmpty())
            profileLine = "generic bank (any guitar)";
        else
            profileLine = juce::String (processor.getGuitarProfileMeasured()) + "/6 strings measured";
        repaint (profileArea);
    }

    void PlayPanel::showProfileMenu()
    {
        juce::PopupMenu menu;
        const auto current = processor.getGuitarProfileId();
        const auto profiles = GuitarProfileStore::list();
        menu.addItem (1, "GENERIC (built in)", true, current.isEmpty());
        for (int i = 0; i < profiles.size(); ++i)
            menu.addItem (100 + i, profiles[i].name + "  (" + juce::String (profiles[i].measuredCount()) + "/6)", true,
                          profiles[i].id == current);
        menu.addSeparator();
        menu.addItem (2, juce::String (juce::CharPointer_UTF8 ("Calibrate this guitar\xe2\x80\xa6")));
        menu.addItem (3, juce::String (juce::CharPointer_UTF8 ("Import a profile file\xe2\x80\xa6")));
        menu.addItem (4, juce::String (juce::CharPointer_UTF8 ("Export the selected profile\xe2\x80\xa6")), current.isNotEmpty());
        menu.addItem (5, juce::String (juce::CharPointer_UTF8 ("Delete the selected profile\xe2\x80\xa6")), current.isNotEmpty());
        juce::Component::SafePointer<PlayPanel> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&profileButton), [safe, profiles] (int result)
        {
            if (safe == nullptr || result == 0)
                return;
            auto& self = *safe;
            if (result == 1) self.processor.setGuitarProfile ({});
            else if (result == 2) self.calibrateButton.triggerClick();
            else if (result == 3) self.importProfile();
            else if (result == 4) self.exportProfile();
            else if (result == 5) self.deleteProfile();
            else if (result >= 100 && result - 100 < profiles.size()) self.processor.setGuitarProfile (profiles[result - 100].id);
            self.refreshProfile();
        });
    }

    void PlayPanel::importProfile()
    {
        chooser = std::make_unique<juce::FileChooser> ("Import a guitar profile", juce::File(), "*.json");
        juce::Component::SafePointer<PlayPanel> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File())
                return;
            GuitarProfile p;
            if (! GuitarProfileStore::fromJson (fc.getResult().loadFileAsString(), p))
            {
                juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Not a guitar profile",
                                                        "This file is not a JAMRACK guitar profile.");
                return;
            }
            p.id = {};                               // a new entry, as the web's import
            p.created = juce::Time::currentTimeMillis();
            if (p.name.isEmpty()) p.name = fc.getResult().getFileNameWithoutExtension().upToFirstOccurrenceOf (".jamrack-guitar", false, false);
            juce::String error;
            if (GuitarProfileStore::save (p, error))
                safe->processor.setGuitarProfile (p.id);
            else
                juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Cannot import", error);
            safe->refreshProfile();
        });
    }

    void PlayPanel::exportProfile()
    {
        GuitarProfile p;
        if (! GuitarProfileStore::load (processor.getGuitarProfileId(), p))
            return;
        const auto safeName = p.name.replaceCharacters (" /\\:*?\"<>|", "__________");
        chooser = std::make_unique<juce::FileChooser> ("Export the guitar profile",
                                                       juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile (safeName + ".jamrack-guitar.json"),
                                                       "*.json");
        const auto text = GuitarProfileStore::toJson (p);
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                              [text] (const juce::FileChooser& fc)
        {
            if (fc.getResult() != juce::File())
                fc.getResult().replaceWithText (text);
        });
    }

    void PlayPanel::deleteProfile()
    {
        const auto id = processor.getGuitarProfileId();
        const auto name = processor.getGuitarProfileName();
        if (id.isEmpty())
            return;
        juce::Component::SafePointer<PlayPanel> safe (this);
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Delete the profile \"" + name + "\"?",
                                            "The POLY bank goes back to GENERIC. The file is removed.", "Delete", "Keep", this,
                                            juce::ModalCallbackFunction::create ([safe, id] (int result)
                                            {
                                                if (safe == nullptr || result != 1)
                                                    return;
                                                safe->processor.setGuitarProfile ({});
                                                GuitarProfileStore::remove (id);
                                                safe->refreshProfile();
                                            }));
    }

    void PlayPanel::resized()
    {
        note.setBounds (noteArea);
        profileButton.setBounds (profileArea.getX() + 5, 30, profileArea.getWidth() - 10, 26);
        calibrateButton.setBounds (profileArea.getX() + 5, 64, profileArea.getWidth() - 10, 26);
        even.setBounds (evenArea.getX() + 10, 36, 120, 26);
        velocity.setBounds (evenArea.getX() + 27, 72, Stepper::preferredWidth, Stepper::preferredHeight);
        limiterButton->setBounds (limArea.getX() + 10, 32, 128, 30);
        ceiling.setBounds (limArea.getRight() - 60, 22, 56, Knob::heightForWidth (56));
    }

    void PlayPanel::paint (juce::Graphics& g)
    {
        using namespace colours;
        g.fillAll (bg);
        drawPlate (g, getLocalBounds().toFloat(), faceTop, faceBottom);
        const auto titleFont = fonts->get (Face::labelSemi, 12.0f, 0.2f);
        g.setFont (titleFont);
        g.setColour (dim);
        g.drawText ("NOTE", juce::Rectangle<int> (noteArea.getX(), titleY, noteArea.getWidth(), titleH), juce::Justification::centred, false);
        g.drawText ("PROFILE", juce::Rectangle<int> (profileArea.getX(), titleY, profileArea.getWidth(), titleH), juce::Justification::centred, false);
        g.drawText ("EVEN", juce::Rectangle<int> (evenArea.getX(), titleY, evenArea.getWidth(), titleH), juce::Justification::centred, false);
        g.setColour (limiterOn ? dim : warnText);
        g.drawText ("SAFETY LIMITER", juce::Rectangle<int> (limArea.getX(), titleY, limArea.getWidth(), titleH), juce::Justification::centred, false);
        // the profile's line: strings measured, or the bank being rebuilt
        g.setFont (fonts->get (Face::mono, 11.0f));
        g.setColour (shownApplied ? dim : amber);
        g.drawText (profileLine, juce::Rectangle<int> (profileArea.getX() + 5, 98, profileArea.getWidth() - 10, 16), juce::Justification::centred, true);
        g.setColour (lineSoft);
        g.fillRect (juce::Rectangle<float> ((float) profileArea.getX() - 8.0f, 10.0f, 1.0f, (float) height - 20.0f));
        g.fillRect (juce::Rectangle<float> ((float) evenArea.getX() - 10.0f, 10.0f, 1.0f, (float) height - 20.0f));
        g.fillRect (juce::Rectangle<float> ((float) limArea.getX() - 6.0f, 10.0f, 1.0f, (float) height - 20.0f));
        if (! limiterOn)
        {
            const auto warn = limArea.toFloat().withTrimmedTop (18.0f).reduced (2.0f, 0.0f);
            g.setColour (red.withAlpha (0.10f));
            g.fillRoundedRectangle (warn, 6.0f);
            g.setColour (red.withAlpha (0.7f));
            g.drawRoundedRectangle (warn, 6.0f, 1.2f);
        }

        // the gain reduction: a bar of 0..12 dB and its value, the latency under it
        const auto bar = juce::Rectangle<float> ((float) limArea.getX() + 10.0f, 74.0f, 128.0f, 9.0f);
        g.setColour (ledOff);
        g.fillRoundedRectangle (bar, 2.0f);
        const float frac = juce::jlimit (0.0f, 1.0f, shownReduction / 12.0f);
        if (limiterOn && frac > 0.0f)
        {
            g.setColour (shownReduction > 6.0f ? red : amber);
            g.fillRoundedRectangle (bar.withWidth (juce::jmax (2.0f, bar.getWidth() * frac)), 2.0f);
        }
        g.setFont (fonts->get (Face::mono, 11.5f));
        g.setColour (limiterOn ? lcdTxt : warnText);
        const juce::String grText = limiterOn ? "GR " + juce::String (heldReduction, 1) + " dB" : juce::String ("NO PROTECTION");
        g.drawText (grText, juce::Rectangle<float> (bar.getX(), 86.0f, bar.getWidth(), 16.0f), juce::Justification::centredLeft, false);
        g.setColour (dim);
        const double ms = 1000.0 * processor.getLimiterLatency() / juce::jmax (1.0, processor.getSampleRate() > 0 ? processor.getSampleRate() : 48000.0);
        g.drawText ("latency +" + juce::String (ms, 1) + " ms", juce::Rectangle<float> (bar.getX(), 104.0f, bar.getWidth(), 16.0f),
                    juce::Justification::centredLeft, false);
    }

    void PlayPanel::refresh()
    {
        const auto relaxed = std::memory_order_relaxed;
        const auto& m = processor.guitar.meters;
        const auto value = [this] (const char* id) { return processor.apvts.getRawParameterValue (id)->load (std::memory_order_relaxed); };
        NoteDisplay::View v;
        v.poly = value (mid::mode) >= 0.5f;
        v.bypassed = value (mid::bypass) >= 0.5f;
        v.polyReady = m.polyReady.load (relaxed);
        v.shift = juce::roundToInt (value (mid::octave)) * 12 + juce::roundToInt (value (mid::transpose));
        if (const float f = m.midiF.load (relaxed); ! v.poly && std::isfinite (f))
        {
            v.heard = juce::jlimit (0, 127, (int) std::lround (f));
            v.cents = juce::jlimit (-50, 50, (int) std::lround ((f - (float) v.heard) * 100.0f));
        }
        if (! v.poly && m.notesHeld.load (relaxed) > 0)
            v.held = m.noteOut.load (relaxed);
        v.notes[0] = processor.guitarNotes[0].load (relaxed);
        v.notes[1] = processor.guitarNotes[1].load (relaxed);
        note.setView (v);

        refreshProfile();
        const bool on = value (jid::limiter) >= 0.5f;
        const bool evenNow = value (jid::even) >= 0.5f;
        if (on != limiterOn || evenNow != evenOn)
        {
            limiterOn = on;
            evenOn = evenNow;
            velocity.setAlpha (evenOn ? 1.0f : 0.45f);
            repaint();
        }
        // the reduction meter: falls ~15 dB/s, the number holds its peak for 1 s
        const float red = processor.getLimiterReductionDb();
        const float before = shownReduction, heldBefore = heldReduction;
        shownReduction = red >= shownReduction ? red : juce::jmax (red, shownReduction - 0.5f);
        if (red >= heldReduction || --holdFrames <= 0)
        {
            heldReduction = red;
            holdFrames = 30;
        }
        if (std::abs (before - shownReduction) > 0.05f || std::abs (heldBefore - heldReduction) > 0.05f)
            repaint (limArea.getX(), 70, limArea.getWidth(), 36);
    }
}
