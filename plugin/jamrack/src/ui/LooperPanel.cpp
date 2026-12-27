#include "LooperPanel.h"

#include "looper/Looper.h"
#include "looper/LooperParams.h"
#include "ui/RackWidgets.h"
#include "ui/Widgets.h"

#include <cmath>

namespace jamrack::ui
{
    namespace
    {
        namespace lp = jamrack::looper;
        namespace lpp = jamrack::looper::params;
        namespace rk = jamrack::rack;
        using Cmd = lp::Looper::Cmd;
        constexpr int margin = 28;

        juce::RangedAudioParameter& param (JamRackProcessor& p, const juce::String& id)
        {
            auto* rp = p.apvts.getParameter (id);
            jassert (rp != nullptr);
            return *rp;
        }

        float plainOf (juce::RangedAudioParameter& p) { return p.convertFrom0to1 (p.getValue()); }

        void setPlain (juce::RangedAudioParameter& p, float v)
        {
            const float norm = p.convertTo0to1 (p.getNormalisableRange().snapToLegalValue (v));
            if (p.getValue() == norm)
                return;
            p.beginChangeGesture();
            p.setValueNotifyingHost (norm);
            p.endChangeGesture();
        }

        juce::String pct (double v) { return juce::String ((int) std::floor (v * 100.0 + 0.5)); }
        juce::String panTxt (double v) { return rk::panText ((float) v); }
        juce::String hzTxt (double v)
        {
            const double hz = 40.0 * std::pow (450.0, v);
            return hz < 1000.0 ? juce::String ((int) std::lround (hz)) + "Hz" : juce::String (hz / 1000.0, 1) + "k";
        }

        juce::String clockText (long long frames, double rate)
        {
            const double s = (double) frames / juce::jmax (1.0, rate);
            const int m = (int) (s / 60.0);
            const double rest = s - 60.0 * m;
            return juce::String (m) + ":" + (rest < 10.0 ? "0" : "") + juce::String (rest, 1);
        }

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

        void sectionTitle (juce::Graphics& g, const Fonts& f, const juce::String& t, juce::Rectangle<int> r,
                           juce::Justification j = juce::Justification::centred)
        {
            g.setFont (f.get (Face::labelSemi, 12.0f, 0.2f));
            g.setColour (colours::dim);
            g.drawText (t, r, j, false);
        }

        juce::String modeName (int mode)
        {
            switch ((lp::Mode) mode)
            {
                case lp::Mode::rec:  return "REC";
                case lp::Mode::dub:  return "DUB";
                case lp::Mode::play: return "PLAY";
                case lp::Mode::idle:
                default:             return "REC";
            }
        }

        /** The track's REC / DUB / PLAY button (.tb-btn.led-btn): red in REC, amber blinking in
         *  DUB, teal in PLAY, off when empty; "WAIT" while its memory is being zeroed or a first
         *  loop closes; the count-in beats. */
        class StateButton final : public juce::Button
        {
        public:
            StateButton() : juce::Button ("REC") { setWantsKeyboardFocus (false); }

            void setState (int m, bool hasAudio, bool wait, int countIn, bool blinkOn, bool isRunning)
            {
                if (m == mode && hasAudio == has && wait == waiting && countIn == count && blinkOn == blink && isRunning == running)
                    return;
                mode = m;
                has = hasAudio;
                waiting = wait;
                count = countIn;
                blink = blinkOn;
                running = isRunning;
                repaint();
            }

            void paintButton (juce::Graphics& g, bool hover, bool down) override
            {
                const auto r = getLocalBounds().toFloat().reduced (1.0f);
                drawButtonFace (g, r, 5.0f, hover, down, mode == (int) lp::Mode::rec, colours::red.darker (0.4f));
                juce::Colour led = colours::ledOff;
                bool lit = false;
                if (count > 0)                         { led = colours::red; lit = blink; }
                else if (mode == (int) lp::Mode::rec)  { led = colours::red; lit = true; }
                else if (mode == (int) lp::Mode::dub)  { led = colours::amber; lit = blink; }
                else if (mode == (int) lp::Mode::play) { led = colours::teal; lit = running; }
                drawLed (g, { r.getX() + 12.0f, r.getCentreY() }, 4.0f, led, lit);
                g.setFont (fonts->get (Face::labelSemi, 14.0f, 0.12f));
                g.setColour (colours::txt);
                const juce::String label = count > 0 ? "IN " + juce::String (count)
                                        : waiting   ? juce::String ("WAIT")
                                        : modeName (mode);
                g.drawText (label, r.withTrimmedLeft (22.0f), juce::Justification::centred, false);
            }

        private:
            juce::SharedResourcePointer<Fonts> fonts;
            int mode = 0, count = 0;
            bool has = false, waiting = false, blink = false, running = false;
        };

        /** The track number: lit amber when the track is armed (PLAY INTO this track). */
        class ArmButton final : public juce::Button
        {
        public:
            explicit ArmButton (int t) : juce::Button ("ARM"), track (t) { setWantsKeyboardFocus (false); }

            void setArmed (bool a, bool recording)
            {
                if (a == armed && recording == rec)
                    return;
                armed = a;
                rec = recording;
                repaint();
            }

            void paintButton (juce::Graphics& g, bool hover, bool down) override
            {
                const auto r = getLocalBounds().toFloat().reduced (1.0f);
                drawButtonFace (g, r, 6.0f, hover, down, armed, rec ? colours::red : colours::amber);
                if (armed)
                {
                    g.setColour ((rec ? colours::red : colours::amber).withAlpha (0.16f));
                    g.fillRoundedRectangle (r.reduced (2.0f), 5.0f);
                }
                g.setFont (fonts->get (Face::brandHeavy, 20.0f));
                g.setColour (armed ? (rec ? colours::red : colours::amber) : colours::dim);
                g.drawText (juce::String (track + 1), r.withTrimmedBottom (16.0f), juce::Justification::centred, false);
                g.setFont (fonts->get (Face::labelSemi, 10.0f, 0.18f));
                g.drawText (armed ? "ARMED" : "ARM", r.withTop (r.getBottom() - 18.0f), juce::Justification::centred, false);
            }

        private:
            juce::SharedResourcePointer<Fonts> fonts;
            const int track;
            bool armed = false, rec = false;
        };

        /** A thin bar: the loop's position (red while the first loop records). */
        class LoopBar final : public juce::Component
        {
        public:
            void set (float fraction, bool red, bool shown)
            {
                if (std::abs (fraction - frac) < 0.002f && red == isRed && shown == visible)
                    return;
                frac = fraction;
                isRed = red;
                visible = shown;
                repaint();
            }
            void paint (juce::Graphics& g) override
            {
                const auto r = getLocalBounds().toFloat();
                g.setColour (colours::ledOff);
                g.fillRoundedRectangle (r, 2.0f);
                if (! visible)
                    return;
                g.setColour (isRed ? colours::red : colours::teal.withAlpha (0.85f));
                g.fillRoundedRectangle (r.withWidth (juce::jmax (2.0f, r.getWidth() * juce::jlimit (0.0f, 1.0f, frac))), 2.0f);
            }

        private:
            float frac = 0.0f;
            bool isRed = false, visible = false;
        };

        /** A small vertical level meter (loop playback and the live instrument). */
        class LevelMeter final : public juce::Component
        {
        public:
            void set (float db)
            {
                const float v = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
                if (std::abs (v - level) < 0.01f)
                    return;
                level = v;
                repaint();
            }
            void paint (juce::Graphics& g) override
            {
                const auto r = getLocalBounds().toFloat();
                g.setColour (colours::ledOff);
                g.fillRoundedRectangle (r, 2.0f);
                const float h = r.getHeight() * level;
                g.setColour (level > 0.95f ? colours::red : (level > 0.8f ? colours::amber : colours::green));
                g.fillRoundedRectangle (r.withTop (r.getBottom() - h), 2.0f);
            }

        private:
            float level = 0.0f;
        };

        /** The metronome's beat lights: beat 1 amber, the others teal. */
        class BeatLights final : public juce::Component
        {
        public:
            void set (int beats, int current, bool on)
            {
                if (beats == count && current == beat && on == lit)
                    return;
                count = beats;
                beat = current;
                lit = on;
                repaint();
            }
            void paint (juce::Graphics& g) override
            {
                const float w = (float) getWidth() / (float) juce::jmax (1, count);
                for (int i = 0; i < count; ++i)
                    drawLed (g, { w * (i + 0.5f), getHeight() * 0.5f }, 4.0f, i == 0 ? colours::amber : colours::teal, lit && i == beat);
            }

        private:
            int count = 4, beat = 0;
            bool lit = false;
        };

        /** A text button with the JAMRACK face that can stay lit (REC WAV, LEARN, EDIT). */
        class LitButton final : public juce::Button
        {
        public:
            LitButton (const juce::String& text, juce::Colour litColour) : juce::Button (text), lit (litColour)
            {
                setWantsKeyboardFocus (false);
            }
            void setLit (bool on, bool blinking = false)
            {
                if (on == isLit && blinking == blink)
                    return;
                isLit = on;
                blink = blinking;
                repaint();
            }
            void setLabel (const juce::String& t)
            {
                if (t != getButtonText())
                {
                    setButtonText (t);
                    repaint();
                }
            }
            void paintButton (juce::Graphics& g, bool hover, bool down) override
            {
                const auto r = getLocalBounds().toFloat().reduced (1.0f);
                drawButtonFace (g, r, 5.0f, hover, down, isLit, lit.darker (0.3f));
                g.setFont (fonts->get (Face::labelSemi, 13.0f, 0.12f));
                g.setColour (isLit && ! blink ? lit : (isEnabled() ? colours::txt : colours::dim));
                g.drawText (getButtonText(), r, juce::Justification::centred, false);
            }

        private:
            juce::SharedResourcePointer<Fonts> fonts;
            juce::Colour lit;
            bool isLit = false, blink = false;
        };

        /** (0.7.1) The transport of the header: REC, PLAY, STOP, large and in colour, as on a
         *  recorder. Its sign is drawn (a disc, a triangle, a square: no font needed). Off: a dark
         *  key with its sign, its word and its outline in its colour; on: the whole key lit. */
        class TransportButton final : public juce::Button
        {
        public:
            enum class Kind { rec, play, stop };

            TransportButton (Kind k, const juce::String& text) : juce::Button (text), kind (k)
            {
                setWantsKeyboardFocus (false);
            }

            void setLit (bool on)
            {
                if (on == lit)
                    return;
                lit = on;
                repaint();
            }
            bool isLit() const noexcept { return lit; }

            juce::Colour colour() const
            {
                return kind == Kind::rec ? colours::red : (kind == Kind::play ? colours::teal : colours::txt);
            }

            void paintButton (juce::Graphics& g, bool hover, bool down) override
            {
                const auto r = getLocalBounds().toFloat().reduced (1.5f);
                const auto c = colour();
                const float corner = 6.0f;
                if (lit)
                {
                    g.setColour (c.withMultipliedBrightness (down ? 0.85f : 1.0f));
                    g.fillRoundedRectangle (r, corner);
                    g.setColour (c.brighter (0.5f).withAlpha (0.9f));
                    g.drawRoundedRectangle (r, corner, 1.5f);
                }
                else
                {
                    g.setColour (juce::Colour (0xff17130f).brighter (hover ? 0.12f : 0.0f).darker (down ? 0.3f : 0.0f));
                    g.fillRoundedRectangle (r, corner);
                    g.setColour (c.withAlpha (hover ? 1.0f : 0.8f));
                    g.drawRoundedRectangle (r, corner, 1.8f);
                }
                const auto ink = lit ? juce::Colour (0xff120e0a) : c;
                g.setColour (ink);
                // the sign, then the word, centred together
                const float sign = 13.0f, gap = 7.0f;
                const auto font = fonts->get (Face::labelSemi, 16.0f, 0.10f);
                const float textW = std::ceil (juce::GlyphArrangement::getStringWidth (font, getButtonText()));
                const float x = r.getCentreX() - 0.5f * (sign + gap + textW);
                const juce::Rectangle<float> box (x, r.getCentreY() - 0.5f * sign, sign, sign);
                if (kind == Kind::rec)
                    g.fillEllipse (box);
                else if (kind == Kind::stop)
                    g.fillRect (box.reduced (0.5f));
                else
                {
                    juce::Path tri;
                    tri.addTriangle (box.getX(), box.getY(), box.getX(), box.getBottom(), box.getRight(), box.getCentreY());
                    g.fillPath (tri);
                }
                g.setFont (font);
                g.drawText (getButtonText(), juce::Rectangle<float> (x + sign + gap, r.getY(), textW + 2.0f, r.getHeight()),
                            juce::Justification::centredLeft, false);
            }

        private:
            juce::SharedResourcePointer<Fonts> fonts;
            Kind kind;
            bool lit = false;
        };

        juce::String engineLabel (int engine, bool audioIn)
        {
            if (audioIn)
                return "AUDIO IN";
            return rk::engineChoices()[juce::jlimit (0, 2, engine)];
        }
    }

    //==============================================================================
    class LooperPanel::Header final : public juce::Component
    {
    public:
        static constexpr int height = 190;

        explicit Header (JamRackProcessor& p)
            : processor (p),
              record (TransportButton::Kind::rec, "REC"),
              play (TransportButton::Kind::play, "PLAY"),
              stop (TransportButton::Kind::stop, "STOP"),
              clearAll (juce::String (juce::CharPointer_UTF8 ("\xe2\x9c\x95 CLEAR ALL")), 13.0f),
              bars (param (p, lpp::id::bars), "LENGTH", [] (int v) { return juce::String (v) + (v == 1 ? " bar" : " bars"); }),
              presets ("PRESETS", 12.0f),
              metMode (param (p, lpp::id::metMode), lpp::metModeChoices(), Segmented::Look::switches),
              practice ("START", colours::teal),
              countIn (param (p, lpp::id::countIn), lpp::countInChoices(), Segmented::Look::switches),
              tempo (param (p, rk::master::tempo), "BPM", false),
              tap ("TAP", 13.0f),
              beats (param (p, lpp::id::metBeats), "BEATS", [] (int v) { return juce::String (v); }),
              volume (param (p, lpp::id::metVol), "VOL", pct),
              afterRec (param (p, lpp::id::afterRec), lpp::afterRecChoices(), Segmented::Look::switches),
              monitor (param (p, lpp::id::monitor), "MON", pct),
              recWav (juce::String (juce::CharPointer_UTF8 ("\xe2\x97\x8f REC WAV")), colours::red),
              exportLoops ("EXPORT", colours::teal)
        {
            setOpaque (true);
            for (juce::Button* b : std::initializer_list<juce::Button*> { &record, &play, &stop, &clearAll, &tap, &presets, &practice })
                b->setWantsKeyboardFocus (false);
            record.onClick = [this] { processor.getLooper().post (Cmd::rec); };
            record.setTooltip ("REC: records the armed track (then PLAY or DUB), as its own REC button and the Enter key do. "
                            "Lit while a track records; blinks during the count-in.");
            for (auto* s : { &metMode, &countIn, &afterRec })
            {
                s->setWheelEnabled (false);
                s->setTextSize (12.0f);
            }
            play.onClick = [this] { processor.getLooper().post (Cmd::play); };
            stop.onClick = [this] { processor.getLooper().post (Cmd::stop); };
            clearAll.onClick = [this] { confirmClearAll(); };
            tap.onClick = [this] { processor.getLooper().post (Cmd::tap); };
            presets.onClick = [this] { choosePreset(); };
            practice.onClick = [this] { processor.getLooper().post (Cmd::metStartStop); };
            recWav.onClick = [this] { toggleRecording(); };
            exportLoops.onClick = [this] { chooseExportFolder(); };

            lcd.setTooltip ("The play head (bar . beat), the loop's length in time, what the looper does.");
            play.setTooltip ("PLAY from the play head (the arrange view's ruler moves it).");
            stop.setTooltip ("STOP: the play head stays where it is; STOP again: back to bar 1.");
            clearAll.setTooltip ("CLEAR ALL six tracks (TEMPO, BEATS and LENGTH are free again).");
            bars.setTooltip ("LENGTH of the loop in bars (1 to 64), shared by the six tracks: bars x beats per bar at the "
                             "TEMPO. Locked while a track holds a loop.");
            presets.setTooltip ("LENGTH presets: 1, 2, 4, 8, 12, 16, 24, 32, 64 bars.");
            metMode.setTooltip ("When the click is heard: NEVER; REC ONLY (while a track records or waits for its bar line); "
                                "REC + PLAY (while the transport runs); ALWAYS (also stopped: practice, with START / STOP). "
                                "The COUNT-IN is heard whenever it is set. Never recorded.");
            practice.setTooltip ("ALWAYS: START / STOP the click while the transport is stopped (practice).");
            countIn.setTooltip ("COUNT-IN: 1 or 2 bars of clicks before a take that starts the transport (heard even with "
                                "NEVER). With the transport running, a take simply waits for the next bar line.");
            tempo.setTooltip ("TEMPO of the loop, the click and note repeat. Locked while a track holds a loop.");
            tap.setTooltip ("TAP TEMPO: tap it (or its footswitch) on the beat, 2 to 5 times (not while locked).");
            beats.setTooltip ("Beats per bar (2 to 7): the accent falls on beat 1. Locked while a track holds a loop.");
            volume.setTooltip ("Metronome volume.");
            afterRec.setTooltip ("After a take of LENGTH bars: PLAY it, or go on overdubbing (each pass its own undo).");
            monitor.setTooltip ("MONITOR: the level at which an armed AUDIO IN track lets you hear the guitar.");
            recWav.setTooltip ("Record the app's output (without the click) to a WAV file (24-bit).");
            exportLoops.setTooltip ("EXPORT LOOPS: one WAV per track holding a loop, plus their mix, into a folder (the loops stop).");

            for (juce::Component* c : std::initializer_list<juce::Component*> {
                     &lcd, &record, &play, &stop, &clearAll, &bars, &presets, &metMode, &practice, &countIn, &tempo, &tap, &beats,
                     &volume, &lights, &afterRec, &monitor, &recWav, &exportLoops, &bar })
                addAndMakeVisible (c);
        }

        void resized() override
        {
            lcd.setBounds (118, 12, 284, 30);
            record.setBounds (408, 6, 76, 40);
            play.setBounds (488, 6, 76, 40);
            stop.setBounds (568, 6, 76, 40);
            bars.setBounds (652, 8, 116, 40);
            presets.setBounds (772, 13, 64, 22);
            clearAll.setBounds (840, 12, 92, 26);
            // METRONOME
            metMode.setBounds (margin - 4, 70, 300 + 8, 26 + 8);
            practice.setBounds (margin + 306, 74, 58, 26);
            countIn.setBounds (margin + 370, 70, 162 + 8, 26 + 8);
            tempo.setBounds (margin, 112, 96, 44);
            tap.setBounds (margin + 102, 120, 50, 26);
            beats.setBounds (margin + 160, 114, 58, 40);
            volume.setBounds (margin + 226, 106, 44, Knob::heightForWidth (44));
            lights.setBounds (margin + 278, 126, 96, 14);
            // LOOP
            afterRec.setBounds (588 - 4, 70, 196 + 8, 26 + 8);
            monitor.setBounds (588, 106, 44, Knob::heightForWidth (44));
            // RECORDER
            recWav.setBounds (796, 74, 70, 26);
            exportLoops.setBounds (870, 74, 62, 26);
            bar.setBounds (margin, height - 12, 960 - 2 * margin, 6);
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (colours::bg);
            drawPlate (g, getLocalBounds().toFloat().withTrimmedBottom (2.0f), colours::faceTop, colours::faceBottom);
            g.setFont (fonts->get (Face::brandHeavy, 17.0f, 0.02f));
            g.setColour (colours::amber);
            g.drawText ("LOOPER", juce::Rectangle<int> (margin, 12, 90, 30), juce::Justification::centredLeft, false);
            // the lock: TEMPO, BEATS and LENGTH are the loops'
            g.setFont (fonts->get (Face::labelSemi, 12.0f, 0.15f));
            g.setColour (locked ? colours::amber : colours::dim);
            g.drawText (locked ? "LOCKED" : "FREE", juce::Rectangle<int> (700, 55, 80, 14), juce::Justification::centredRight, false);   // on the LOOP title's line
            g.setColour (colours::lineSoft);
            g.fillRect (juce::Rectangle<float> ((float) margin, 52.0f, (float) (960 - 2 * margin), 1.0f));
            sectionTitle (g, *fonts, "METRONOME", { margin, 55, 540, 14 });
            sectionTitle (g, *fonts, "LOOP", { 584, 55, 196, 14 });
            sectionTitle (g, *fonts, "RECORDER", { 796, 55, 136, 14 });
            for (const int x : { 572, 788 })
            {
                g.setColour (colours::lineSoft);
                g.fillRect (juce::Rectangle<float> ((float) x, 58.0f, 1.0f, 112.0f));
            }
            g.setFont (fonts->get (Face::mono, 11.0f));
            g.setColour (memWarning ? colours::warnText : colours::dim);
            g.drawFittedText (memText, juce::Rectangle<int> (640, 108, 140, 48), juce::Justification::topLeft, 3, 1.0f);
            g.setColour (recError ? colours::warnText : colours::dim);
            g.drawFittedText (recText, juce::Rectangle<int> (796, 108, 136, 48), juce::Justification::topLeft, 3, 1.0f);
        }

        void refresh (bool blink)
        {
            auto& lo = processor.getLooper();
            const auto& m = lo.meters;
            const auto relaxed = std::memory_order_relaxed;
            const double rate = m.sampleRate.load (relaxed);
            const long long len = m.length.load (relaxed), pos = m.pos.load (relaxed);
            const long long barF = m.bar.load (relaxed), beatF = m.beat.load (relaxed);
            const bool running = m.running.load (relaxed);
            const bool recording = m.recording.load (relaxed);
            const int countInBeats = m.countInBeats.load (relaxed);
            const juce::String dot (juce::CharPointer_UTF8 (" \xc2\xb7 "));
            bool anyLoop = false;
            for (const auto& t : m.tracks)
                anyLoop = anyLoop || t.has.load (relaxed);
            juce::String text;
            if (countInBeats > 0)
                text = "COUNT-IN" + dot + juce::String (countInBeats) + (countInBeats > 1 ? " beats" : " beat") + " to go";
            else if (len <= 0)
                text = m.memoryPending.load (relaxed) ? juce::String ("making the loop memory...") : juce::String ("no loop memory");
            else
            {
                const long long b = barF > 0 ? pos / barF : 0, bt = beatF > 0 && barF > 0 ? (pos % barF) / beatF : 0;
                // what the looper does is on the tracks and the transport buttons: the LCD keeps to time
                if (! anyLoop && ! recording && ! running)
                    text << "Empty" << dot << "arm a track, REC (Enter)";
                else
                    text << "BAR " << (b + 1) << "." << (bt + 1) << "  " << clockText (pos, rate) << " / " << clockText (len, rate);
            }
            lcd.setText (text, false);
            bar.set (len > 0 ? (float) pos / (float) len : 0.0f, recording, len > 0);
            // the transport: REC lit while a track records (blinking during the count-in), PLAY while the loops run
            record.setLit (countInBeats > 0 ? blink : recording);
            play.setLit (running && countInBeats <= 0);

            const int beatsNow = m.loopBeats.load (relaxed);
            lights.set (beatsNow, m.beatInBar.load (relaxed), m.clickAudible.load (relaxed));
            const bool isLocked = m.locked.load (relaxed);
            for (juce::Component* c : std::initializer_list<juce::Component*> { &tempo, &beats, &bars, &presets })
                c->setAlpha (isLocked ? 0.6f : 1.0f);
            tap.setEnabled (! isLocked);
            const bool always = juce::roundToInt (plainOf (param (processor, lpp::id::metMode))) == lpp::metAlways;
            practice.setEnabled (always);
            practice.setLit (always && m.practice.load (relaxed));
            practice.setLabel (always && m.practice.load (relaxed) ? "STOP" : "START");

            // the loop in time, the memory
            const auto err = lo.memoryError();
            const bool warn = err.isNotEmpty();
            juce::String mem;
            if (warn)
                mem = "Memory: " + err;
            else if (len > 0)
            {
                const double bpm = m.loopBpm.load (relaxed);
                mem << m.loopBars.load (relaxed) << " bars of " << beatsNow << dot << juce::String ((double) len / juce::jmax (1.0, rate), 1)
                    << " s at " << juce::roundToInt (bpm) << " BPM\n" << juce::roundToInt ((double) lo.memoryBytes() / 1048576.0)
                    << " MB of memory";
                if (m.lengthLimited.load (relaxed))
                    mem << "\nLENGTH limited to " << juce::roundToInt (lp::Looper::maxLoopSeconds / 60.0) << " min";
            }
            if (mem != memText || warn != memWarning || isLocked != locked)
            {
                memText = mem;
                memWarning = warn;
                locked = isLocked;
                repaint();
            }

            auto& rec = lo.recorder;
            juce::String rt;
            if (rec.isRecording())
            {
                rt = "REC " + clockText ((long long) (rec.secondsWritten() * 48000.0), 48000.0) + "  " + rec.currentFile().getFileName();
                if (rec.droppedFrames() > 0)
                    rt << " (" << (int) rec.droppedFrames() << " frames dropped)";
            }
            else
            {
                rt = lastRecording;
            }
            recWav.setLit (rec.isRecording(), rec.isRecording() && blink);
            recWav.setLabel (rec.isRecording() ? juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xa0 STOP"))
                                               : juce::String (juce::CharPointer_UTF8 ("\xe2\x97\x8f REC WAV")));
            exportLoops.setEnabled (anyLoop && ! recording);
            if (rt != recText)
            {
                recText = rt;
                repaint (796, 106, 136, 52);
            }
        }

        juce::String recText, lastRecording;
        bool recError = false;

    private:
        void confirmClearAll()
        {
            juce::Component::SafePointer<Header> safe (this);
            juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Clear all six tracks?",
                                                "Every loop is erased (it cannot be undone).", "Clear all", "Cancel", this,
                                                juce::ModalCallbackFunction::create ([safe] (int result)
                                                {
                                                    if (safe != nullptr && result == 1)
                                                        safe->processor.getLooper().post (Cmd::clearAll);
                                                }));
        }

        void choosePreset()
        {
            juce::PopupMenu menu;
            const int current = juce::roundToInt (plainOf (param (processor, lpp::id::bars)));
            for (int b : lpp::barPresets)
                menu.addItem (b, juce::String (b) + (b == 1 ? " bar" : " bars"), true, b == current);
            juce::Component::SafePointer<Header> safe (this);
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&presets), [safe] (int r)
            {
                if (safe != nullptr && r > 0)
                    setPlain (param (safe->processor, lpp::id::bars), (float) r);     // locked: put back and asked
            });
        }

        void toggleRecording()
        {
            auto& rec = processor.getLooper().recorder;
            if (rec.isRecording())
            {
                const auto f = rec.currentFile();
                const double secs = rec.secondsWritten();
                rec.stop();
                lastRecording = "Saved " + f.getFileName() + " (" + juce::String (secs, 1) + " s)";
                recError = false;
                repaint();
                return;
            }
            const auto folder = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("JamRack");
            folder.createDirectory();
            const auto name = "JamRack-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S") + ".wav";
            chooser = std::make_unique<juce::FileChooser> ("Record the output to a WAV file", folder.getChildFile (name), "*.wav");
            juce::Component::SafePointer<Header> safe (this);
            chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                      | juce::FileBrowserComponent::warnAboutOverwriting,
                                  [safe] (const juce::FileChooser& fc)
                                  {
                                      if (safe == nullptr)
                                          return;
                                      auto f = fc.getResult();
                                      if (f == juce::File())
                                          return;
                                      if (! f.hasFileExtension ("wav"))
                                          f = f.withFileExtension ("wav");
                                      juce::String error;
                                      if (! safe->processor.getLooper().recorder.start (f, error))
                                      {
                                          safe->lastRecording = "Cannot record: " + error;
                                          safe->recError = true;
                                          safe->repaint();
                                      }
                                  });
        }

        void chooseExportFolder()
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("JamRack");
            folder.createDirectory();
            chooser = std::make_unique<juce::FileChooser> ("Export the loops into a folder", folder);
            juce::Component::SafePointer<Header> safe (this);
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                                  [safe] (const juce::FileChooser& fc)
                                  {
                                      if (safe == nullptr || ! fc.getResult().isDirectory())
                                          return;
                                      juce::StringArray written;
                                      juce::String error;
                                      const auto base = "JamRack-loops-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
                                      const bool ok = safe->processor.getLooper().exportLoops (fc.getResult(), base, written, error);
                                      safe->lastRecording = ok ? "Exported " + juce::String (written.size()) + " files to "
                                                                     + fc.getResult().getFileName()
                                                               : "Export failed: " + error;
                                      safe->recError = ! ok;
                                      safe->repaint();
                                  });
        }

        JamRackProcessor& processor;
        juce::SharedResourcePointer<Fonts> fonts;
        Lcd lcd;
        TransportButton record, play, stop;
        SquareButton clearAll;
        CompactStepper bars;
        SquareButton presets;
        Segmented metMode;
        LitButton practice;
        Segmented countIn;
        Stepper tempo;
        SquareButton tap;
        CompactStepper beats;
        Knob volume;
        BeatLights lights;
        Segmented afterRec;
        Knob monitor;
        LitButton recWav, exportLoops;
        LoopBar bar;
        std::unique_ptr<juce::FileChooser> chooser;
        juce::String memText;
        bool memWarning = false, locked = false;
    };

    //==============================================================================
    class LooperPanel::TrackStrip final : public juce::Component
    {
    public:
        static constexpr int height = 82;

        TrackStrip (JamRackProcessor& p, int t, std::function<void (int)> edit)
            : processor (p), track (t), slot (rk::maxModules + t), onEdit (std::move (edit)),
              armButton (t),
              source (juce::String(), 13.0f),
              preset (p.slotParam (slot, rk::pPreset), {}, [this] (int i) { processor.selectPreset (slot, i); }),
              gmSound (p.slotParam (slot, rk::pGmSound), [] (int cur) { return ui::gmSoundMenu (cur); }),
              sfzBank (p.slotParam (slot, rk::pSfzBank)),
              editButton ("EDIT", colours::amber),
              undo ("UNDO", 12.0f),
              clear (juce::String (juce::CharPointer_UTF8 ("\xe2\x9c\x95")), 13.0f),
              reverse (tp (lpp::tReverse), "REV", colours::amber),
              half (tp (lpp::tHalf), juce::String (juce::CharPointer_UTF8 ("\xc2\xbd")), colours::amber),
              mute (tp (lpp::tMute), "M", colours::red),
              solo (tp (lpp::tSolo), "S", colours::amber),
              loopStart (tp (lpp::tLoopStart), "LOOP", colours::teal),
              level (tp (lpp::tVol), "LEVEL", pct),
              pan (tp (lpp::tPan), "PAN", panTxt),
              cut (tp (lpp::tCut), "CUT", hzTxt),
              rev (tp (lpp::tRev), "REV", pct),
              del (tp (lpp::tDel), "DLY", pct),
              feedback (tp (lpp::tFb), "FB", pct)
        {
            setOpaque (true);
            for (auto* s : { &preset, &gmSound, &sfzBank })
                s->setArrowWidth (16);
            armButton.onClick = [this]
            {
                auto& lo = processor.getLooper();
                lo.post (Cmd::arm, lo.getArmed() == track ? -1 : track);
            };
            source.onClick = [this] { chooseSource(); };
            editButton.onClick = [this] { if (onEdit) onEdit (track); };
            state.onClick = [this] { processor.getLooper().post (Cmd::rec, track); };
            undo.onClick = [this] { processor.getLooper().post (Cmd::undo, track); };
            clear.onClick = [this] { processor.getLooper().post (Cmd::clear, track); };

            armButton.setTooltip ("ARM: the guitar (and the keyboards) play this track's instrument; only the armed track "
                                  "records. Click again: back to the RACK. Keys 1 to 6 (the digit row, any layout).");
            source.setTooltip ("What this track records: an instrument (ANALOG, GM, SFZ: its own sound) or AUDIO IN (the "
                               "guitar's own audio).");
            preset.setTooltip ("The track's ANALOG preset (EDIT: its envelope, filter, octave...).");
            gmSound.setTooltip ("The track's GM sound. Click the name for the list.");
            sfzBank.setTooltip ("The track's SFZ bank (Synth Basses: C0 / C#0 / D0 choose Reese / Sub / Acid).");
            editButton.setTooltip ("EDIT the track's instrument: level, keys, octave, envelope, filter, note repeat (under the tracks).");
            state.setTooltip ("REC / DUB / PLAY (Enter for the armed track): a take of LENGTH bars, from the next bar line "
                              "(transport stopped: after the count-in, from the play head's bar), then PLAY (or DUB: LOOP > "
                              "REC > DUB); on a playing track: an overdub pass; pressed during a pass: it ends at the next bar line.");
            undo.setTooltip ("UNDO the last overdub pass (press again: redo). Ctrl + Z for the armed track.");
            clear.setTooltip ("CLEAR this track.");
            reverse.setTooltip ("REVERSE playback.");
            half.setTooltip ("HALF SPEED playback (an octave down, twice as long).");
            mute.setTooltip ("MUTE the track (it keeps running in sync).");
            solo.setTooltip ("SOLO: only the soloed tracks are heard.");
            level.setTooltip ("Track LEVEL (after the loop: adjustable at any time).");
            pan.setTooltip ("Track PAN.");
            cut.setTooltip ("Track low-pass CUTOFF (40 Hz to 18 kHz).");
            rev.setTooltip ("Send to the master REVERB.");
            del.setTooltip ("Send to the master DELAY.");
            feedback.setTooltip ("Overdub FEEDBACK: 100 = layers pile up, lower = older layers fade at each pass.");
            loopStart.setTooltip ("LOOP: this track's takes and overdubs start on the loop's first bar (REC pressed later "
                                  "waits for the next cycle) and REC ends them at the loop's end. Off: the next bar line.");

            for (juce::Component* c : std::initializer_list<juce::Component*> {
                     &armButton, &source, &preset, &gmSound, &sfzBank, &editButton, &state, &undo, &clear, &reverse, &half,
                     &mute, &solo, &loopStart, &level, &pan, &cut, &rev, &del, &feedback, &bar, &meter })
                addAndMakeVisible (c);
            for (juce::Button* b : std::initializer_list<juce::Button*> { &source, &undo, &clear, &reverse, &half, &mute, &solo, &loopStart })
                b->setWantsKeyboardFocus (false);
            statusFont = fonts->get (Face::mono, 11.0f);
            refresh (false, false);
        }

        void resized() override
        {
            armButton.setBounds (margin, 8, 46, 66);
            source.setBounds (82, 8, 100, 28);
            for (auto* s : { &preset, &gmSound, &sfzBank })
                s->setBounds (188, 8, 214, 28);
            editButton.setBounds (408, 8, 54, 28);
            state.setBounds (82, 44, 80, 30);
            undo.setBounds (166, 45, 54, 28);
            clear.setBounds (224, 45, 28, 28);
            reverse.setBounds (258, 45, 44, 28);
            half.setBounds (306, 45, 30, 28);
            mute.setBounds (342, 45, 28, 28);
            solo.setBounds (374, 45, 28, 28);
            loopStart.setBounds (408, 45, 44, 28);
            bar.setBounds (458, 56, 122, 7);
            Knob* knobs[6] = { &level, &pan, &cut, &rev, &del, &feedback };
            for (int i = 0; i < 6; ++i)
                knobs[i]->setBounds (592 + i * 46, 6, 42, Knob::heightForWidth (42));
            meter.setBounds (874, 12, 8, 58);
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (colours::bg);
            drawPlate (g, getLocalBounds().toFloat(), armed ? colours::panelHi.brighter (0.06f) : colours::panelHi, colours::panel);
            g.setFont (statusFont);
            g.setColour (statusWarn ? colours::warnText : colours::dim);
            g.drawText (statusText, juce::Rectangle<int> (468, 8, 118, 28), juce::Justification::centredLeft, true);
            g.drawText (positionText, juce::Rectangle<int> (458, 40, 122, 14), juce::Justification::centredLeft, true);
            drawLed (g, { 898.0f, 41.0f }, 3.5f, colours::teal, instrumentLit);
            g.setColour (colours::lineSoft);
            g.fillRect (juce::Rectangle<float> (586.0f, 10.0f, 1.0f, (float) height - 20.0f));
        }

        void refresh (bool blink, bool fast)
        {
            juce::ignoreUnused (fast);
            auto& lo = processor.getLooper();
            const auto& m = lo.meters;
            const auto& tm = m.tracks[track];
            const auto relaxed = std::memory_order_relaxed;
            const int engine = juce::jlimit (0, 2, juce::roundToInt (plainOf (processor.slotParam (slot, rk::pEngine))));
            const bool audioIn = plainOf (tp (lpp::tSrc)) >= 0.5f;
            if (engine != shownEngine || audioIn != shownAudioIn)
            {
                shownEngine = engine;
                shownAudioIn = audioIn;
                preset.setVisible (! audioIn && engine == rk::engineAnalog);
                gmSound.setVisible (! audioIn && engine == rk::engineGm);
                sfzBank.setVisible (! audioIn && engine == rk::engineSfz);
                editButton.setEnabled (! audioIn);
                source.setButtonText (engineLabel (engine, audioIn));
                repaint();
            }
            const int armedNow = m.armed.load (relaxed);
            const bool isArmed = armedNow == track;
            const int mode = tm.mode.load (relaxed);
            const bool has = tm.has.load (relaxed);
            const bool recording = mode == (int) lp::Mode::rec || mode == (int) lp::Mode::dub;
            armButton.setArmed (isArmed, isArmed && recording);
            if (isArmed != armed)
            {
                armed = isArmed;
                repaint();
            }
            const int pass = tm.pass.load (relaxed);
            const int countInBeats = isArmed ? m.countInBeats.load (relaxed) : 0;
            const bool waiting = tm.dirty.load (relaxed) || m.pendingRec.load (relaxed) == track
                              || pass == (int) lp::BarCore::Pass::waiting;
            state.setState (mode, has, waiting, countInBeats, blink, m.running.load (relaxed));
            undo.setEnabled (tm.undo.load (relaxed));
            clear.setEnabled (has || mode != (int) lp::Mode::idle);

            const long long len = m.length.load (relaxed), pos = m.pos.load (relaxed);
            bar.set (len > 0 ? (float) pos / (float) len : 0.0f, pass != 0, has || pass != 0);
            const juce::String pt = pass == (int) lp::BarCore::Pass::waiting ? juce::String ("waits for the bar line")
                                  : has ? juce::String (tm.notes.load (relaxed) && mode == (int) lp::Mode::play ? "NOTES" : modeName (mode))
                                              + (mode == (int) lp::Mode::play && ! m.running.load (relaxed) ? " (stopped)" : "")
                                        : juce::String ("empty");
            if (pt != positionText)
            {
                positionText = pt;
                repaint (408, 38, 172, 18);
            }

            const float rms = tm.level.load (relaxed);
            const float instDb = processor.getRackMeters().peakDb[slot].load (relaxed);
            meter.set (juce::jmax (rms > 0.0f ? 20.0f * std::log10 (rms * 1.41421356f) : -200.0f, audioIn ? -200.0f : instDb));
            const bool lit = ! audioIn && instDb > -60.0f;
            if (lit != instrumentLit)
            {
                instrumentLit = lit;
                repaint (890, 33, 16, 16);
            }

            juce::String st;
            bool warn = false;
            if (audioIn)
            {
                st = "guitar audio";
            }
            else
            {
                const auto s = processor.getModuleStatus (slot);
                st = s.text;
                warn = s.warning;
                if (s.detail != shownDetail)
                {
                    shownDetail = s.detail;
                    for (auto* c : { &preset, &gmSound, &sfzBank })
                        c->setTooltip (s.detail);
                }
            }
            if (st != statusText || warn != statusWarn)
            {
                statusText = st;
                statusWarn = warn;
                repaint (468, 8, 118, 28);
            }
        }

    private:
        juce::RangedAudioParameter& tp (int p) const { return param (processor, lpp::trackParamId (track, p)); }

        void chooseSource()
        {
            juce::PopupMenu menu;
            const int engine = shownEngine;
            menu.addItem (1, "ANALOG (the JAMRACK synth)", true, ! shownAudioIn && engine == rk::engineAnalog);
            menu.addItem (2, "GM (General MIDI, FluidSynth)", true, ! shownAudioIn && engine == rk::engineGm);
            menu.addItem (3, "SFZ (sample banks)", true, ! shownAudioIn && engine == rk::engineSfz);
            menu.addSeparator();
            menu.addItem (4, "AUDIO IN (the guitar's own audio)", true, shownAudioIn);
            juce::Component::SafePointer<TrackStrip> safe (this);
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&source), [safe] (int r)
            {
                if (safe == nullptr || r <= 0)
                    return;
                auto& src = safe->tp (lpp::tSrc);
                if (r == 4)
                {
                    setPlain (src, (float) lpp::sourceAudioIn);
                    return;
                }
                setPlain (src, (float) lpp::sourceInstrument);
                setPlain (safe->processor.slotParam (safe->slot, rk::pEngine), (float) (r - 1));
            });
        }

        JamRackProcessor& processor;
        const int track, slot;
        std::function<void (int)> onEdit;
        juce::SharedResourcePointer<Fonts> fonts;
        ArmButton armButton;
        SquareButton source;
        ChoiceSelector preset, gmSound, sfzBank;
        LitButton editButton;
        StateButton state;
        SquareButton undo, clear;
        LatchButton reverse, half, mute, solo, loopStart;
        Knob level, pan, cut, rev, del, feedback;
        LoopBar bar;
        LevelMeter meter;
        juce::Font statusFont { juce::FontOptions {} };
        juce::String statusText, positionText, shownDetail;
        bool statusWarn = false, armed = false, instrumentLit = false;
        int shownEngine = -1;
        bool shownAudioIn = false;

    public:
        void setEditing (bool on) { editButton.setLit (on); }
    };

    //==============================================================================
    class LooperPanel::LearnPanel final : public juce::Component
    {
    public:
        static constexpr int rowH = 30, titleH = 40;
        static constexpr int height = titleH + (int) lp::Action::count * rowH + 16;

        explicit LearnPanel (JamRackProcessor& p) : processor (p)
        {
            setOpaque (true);
            for (int a = 0; a < (int) lp::Action::count; ++a)
            {
                auto& r = rows[a];
                r.learn = std::make_unique<LitButton> ("LEARN", colours::amber);
                r.kind = std::make_unique<LitButton> ("TOGGLE", colours::teal);
                r.clear = std::make_unique<SquareButton> (juce::String (juce::CharPointer_UTF8 ("\xe2\x9c\x95")), 12.0f);
                r.learn->onClick = [this, a]
                {
                    auto& ml = processor.getLooper().learn;
                    if (ml.learningAction() == a)
                        ml.cancelLearn();
                    else
                        ml.learn ((lp::Action) a);
                };
                r.kind->onClick = [this, a]
                {
                    auto& ml = processor.getLooper().learn;
                    ml.setMomentary ((lp::Action) a, ! ml.get ((lp::Action) a).momentary);
                };
                r.clear->onClick = [this, a] { processor.getLooper().learn.clear ((lp::Action) a); };
                r.learn->setTooltip ("LEARN: click, then press the footswitch (once, and let go). Click again to cancel.");
                r.kind->setTooltip ("MOMENTARY: the switch sends 127 pressed, 0 released (only the press counts). TOGGLE: "
                                    "it sends 127 and 0 on alternate presses (both count). Found when learning; click to change.");
                r.clear->setTooltip ("Forget this footswitch.");
                addAndMakeVisible (*r.learn);
                addAndMakeVisible (*r.kind);
                addAndMakeVisible (*r.clear);
            }
            textFont = fonts->get (Face::mono, 12.0f);
            labelFont = fonts->get (Face::labelSemi, 13.0f, 0.12f);
            hint = "Footswitches (BOSS Gigcaster 5, Line 6 POD XT Live, any MIDI pedal) that send a CONTROL CHANGE or a "
                   "PROGRAM CHANGE: enable the device under Audio / MIDI settings > MIDI inputs, click LEARN on a row, press the "
                   "switch. A learnt switch drives the looper and goes no further (not to the rack, not to the MIDI output); "
                   "notes and other controls from the same device play as usual. REC / PLAY / DUB, UNDO and CLEAR act on the "
                   "armed track; NEXT / PREVIOUS cycle RACK, 1, 2... 6, RACK.";
        }

        void resized() override
        {
            for (int a = 0; a < (int) lp::Action::count; ++a)
            {
                const int y = titleH + a * rowH;
                rows[a].learn->setBounds (480, y + 2, 92, rowH - 4);
                rows[a].kind->setBounds (578, y + 2, 104, rowH - 4);
                rows[a].clear->setBounds (688, y + 2, 26, rowH - 4);
            }
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (colours::bg);
            drawPlate (g, getLocalBounds().toFloat(), colours::panelHi, colours::panel);
            sectionTitle (g, *fonts, juce::String (juce::CharPointer_UTF8 ("FOOTSWITCHES  \xc2\xb7  MIDI LEARN")), { margin, 12, 400, 16 },
                       juce::Justification::centredLeft);
            g.setFont (fonts->get (Face::mono, 11.0f));
            g.setColour (colours::dim);
            g.drawText (lastText, juce::Rectangle<int> (480, 12, 234, 16), juce::Justification::centredLeft, true);
            for (int a = 0; a < (int) lp::Action::count; ++a)
            {
                const int y = titleH + a * rowH;
                g.setFont (labelFont);
                g.setColour (colours::txt);
                g.drawText (lp::actionLabel ((lp::Action) a), juce::Rectangle<int> (margin, y, 190, rowH), juce::Justification::centredLeft, false);
                const auto box = juce::Rectangle<float> (224.0f, (float) y + 3.0f, 248.0f, (float) rowH - 6.0f);
                drawRecessed (g, box, 4.0f, colours::lcdBg);
                g.setFont (textFont);
                const bool learning = learningRow == a;
                g.setColour (learning ? colours::amber : (texts[a] == "-" ? colours::noteIdle : colours::lcdTxt));
                g.drawText (learning ? juce::String ("press the footswitch...") : texts[a], box.reduced (8.0f, 0.0f),
                            juce::Justification::centredLeft, true);
            }
            g.setFont (fonts->get (Face::label, 12.5f));
            g.setColour (colours::dim);
            g.drawFittedText (hint, juce::Rectangle<int> (730, titleH, 960 - margin - 730, height - titleH - 16),
                              juce::Justification::topLeft, 16, 1.0f);
        }

        void refresh (bool blink)
        {
            auto& lo = processor.getLooper();
            auto& ml = lo.learn;
            const int learning = ml.learningAction();
            const int changes = ml.changeCount();
            bool dirty = learning != learningRow || changes != shownChanges;
            learningRow = learning;
            shownChanges = changes;
            for (int a = 0; a < (int) lp::Action::count; ++a)
            {
                const auto b = ml.get ((lp::Action) a);
                const juce::String t (b.describe());
                if (t != texts[a])
                {
                    texts[a] = t;
                    dirty = true;
                }
                rows[a].learn->setLit (learning == a, learning == a && blink);
                rows[a].learn->setLabel (learning == a ? "CANCEL" : "LEARN");
                rows[a].kind->setEnabled (b.kind == lp::Binding::cc);
                rows[a].kind->setLabel (b.kind == lp::Binding::pc ? "PROGRAM" : (b.momentary ? "MOMENTARY" : "TOGGLE"));
                rows[a].kind->setLit (b.kind == lp::Binding::cc && b.momentary);
                rows[a].clear->setEnabled (b.kind != lp::Binding::none);
            }
            const int actions = lo.meters.actions.load (std::memory_order_relaxed);
            if (actions != shownActions)
            {
                shownActions = actions;
                const int last = lo.meters.lastAction.load (std::memory_order_relaxed);
                lastText = last >= 0 ? "last footswitch: " + juce::String (lp::actionLabel ((lp::Action) last)) : juce::String();
                dirty = true;
            }
            if (dirty)
                repaint();
        }

    private:
        struct Row
        {
            std::unique_ptr<LitButton> learn, kind;
            std::unique_ptr<SquareButton> clear;
        };
        JamRackProcessor& processor;
        juce::SharedResourcePointer<Fonts> fonts;
        Row rows[(int) lp::Action::count];
        juce::String texts[(int) lp::Action::count];
        juce::String hint, lastText;
        juce::Font textFont { juce::FontOptions {} }, labelFont { juce::FontOptions {} };
        int learningRow = -1, shownChanges = -1, shownActions = 0;
    };

    //==============================================================================
    LooperPanel::LooperPanel (JamRackProcessor& p, CardFactory factory)
        : processor (p), makeCard (std::move (factory))
    {
        setOpaque (true);
        play = std::make_unique<PlayPanel> (p);
        addAndMakeVisible (*play);
        guitar = std::make_unique<GuitarStrip> (p);
        addAndMakeVisible (*guitar);
        header = std::make_unique<Header> (p);
        addAndMakeVisible (*header);
        band = std::make_unique<BandPanel> (p);
        addAndMakeVisible (*band);
        arrange = std::make_unique<ArrangeView> (p);
        addAndMakeVisible (*arrange);
        roll = std::make_unique<PianoRoll> (p);
        addChildComponent (*roll);
        arrange->onOpenNotes = [this] (int track) { showNotes (track); };
        roll->onClose = [this] { hideNotes(); };
        for (int k = 0; k < lp::numTracks; ++k)
        {
            strips[k] = std::make_unique<TrackStrip> (p, k, [this] (int t) { openEditor (t); });
            addAndMakeVisible (*strips[k]);
        }
        learn = std::make_unique<LearnPanel> (p);
        addAndMakeVisible (*learn);
        lastLockAsk = p.getLooper().lockAsk.serial.load();
        layoutFor (960, 800);
    }

    LooperPanel::~LooperPanel() = default;

    int LooperPanel::contentHeight() const { return shownHeight; }

    void LooperPanel::openEditor (int track)
    {
        if (cardTrack == track)
        {
            card = nullptr;
            cardTrack = -1;
        }
        else
        {
            card = makeCard != nullptr ? makeCard (track) : nullptr;
            cardTrack = card != nullptr ? track : -1;
            if (card != nullptr)
                addAndMakeVisible (*card);
        }
        for (int k = 0; k < lp::numTracks; ++k)
            strips[k]->setEditing (k == cardTrack);
        layoutFor (viewW, viewH);
        repaint();
        if (onHeightChange)
            onHeightChange();
    }

    /** A 960-wide panel placed at (x, y) and scaled by s. */
    static int placeScaled (juce::Component& c, int x, int y, int designH, float s)
    {
        c.setTransform ({});
        c.setBounds (0, 0, LooperPanel::baseWidth, designH);
        c.setTransform (juce::AffineTransform::scale (s).translated ((float) x, (float) y));
        return (int) std::ceil ((float) designH * s);
    }

    void LooperPanel::layoutFor (int w, int h)
    {
        viewW = juce::jmax (1, w);
        viewH = juce::jmax (1, h);
        constexpr int gap = 8, edge = 6;
        const int cardH = card != nullptr ? card->getHeight() : 0;
        // the panels grow with the width, but no larger than what lets the GUITAR strip, the header
        // (and BAND, in one column) and a roomy arrange view (six lanes of 60) share the height, smaller on a
        // short window down to the readable minimum: on a laptop the arrange view stays in view
        const int roomyArrange = 64 + 6 * 60 + 16;
        const int topPanels = GuitarStrip::height + gap + Header::height + gap;
        const float capTwo = juce::jmax (minScale, (float) viewH / (float) (topPanels + roomyArrange));
        const float capOne = juce::jmax (minScale, (float) viewH / (float) (topPanels + BandPanel::height + gap + roomyArrange));
        if (viewW >= twoColumnWidth)
        {
            // two columns: the header and the arrange view on the left (the arrange view takes
            // the rest of the height); the note, the tracks' controls, the instrument and the
            // footswitches on the right
            columns = 2;
            const float sR = juce::jlimit (minScale, 1.25f, (float) viewW * 0.42f / (float) baseWidth);
            const int rightW = (int) std::ceil ((float) baseWidth * sR);
            const int rightX = viewW - rightW - edge;
            const int leftW = rightX - gap - edge;
            const float sL = juce::jlimit (minScale, 1.5f, juce::jmin ((float) leftW / (float) baseWidth, capTwo));
            scale = sL;
            int y = 0;
            const int hx = edge + juce::jmax (0, (leftW - (int) std::ceil ((float) baseWidth * sL)) / 2);
            y += placeScaled (*guitar, hx, y, GuitarStrip::height, sL) + gap;
            y += placeScaled (*header, hx, y, Header::height, sL) + gap;
            arrange->setPanelScale (sL);
            const int arrH = juce::jlimit (ArrangeView::minimumHeight (sL), ArrangeView::maximumHeight (sL), viewH - y - gap);
            arrange->setBounds (edge, y, leftW, arrH);
            roll->setPanelScale (sL);
            roll->setBounds (arrange->getBounds());
            const int leftBottom = y + arrH + gap;
            y = 0;
            y += placeScaled (*play, rightX, y, PlayPanel::height, sR) + gap;
            y += placeScaled (*band, rightX, y, BandPanel::height, sR) + gap;
            for (auto& s : strips)
                y += placeScaled (*s, rightX, y, TrackStrip::height, sR) + juce::roundToInt (4.0f * sR);
            cardTitle = juce::Rectangle<int> (rightX, y, rightW, juce::roundToInt (26.0f * sR));
            cardScale = sR;
            if (card != nullptr)
            {
                y += cardTitle.getHeight();
                y += placeScaled (*card, rightX, y, cardH, sR) + gap;
            }
            y += placeScaled (*learn, rightX, y, LearnPanel::height, sR) + gap;
            shownHeight = juce::jmax (leftBottom, y);
            shownWidth = viewW;
        }
        else
        {
            // one column: the header, the arrange view (the rest of the height, at least its
            // minimum), then the tracks' controls, the instrument, the note, the footswitches
            columns = 1;
            // the top panels stacked (GUITAR, the header, BAND), or, when the window is wide enough
            // for two panels side by side, the header | GUITAR over BAND: half the height, which
            // goes to the arrange view (a 1920 x 1080 laptop at 125 %: lanes of 62 instead of 42)
            const float sStack = juce::jlimit (minScale, 1.5f, juce::jmin ((float) viewW / (float) baseWidth, capOne));
            const int pairRoom = viewW - 2 * edge - gap;
            const float capSide = juce::jmax (minScale, (float) viewH / (float) (Header::height + gap + roomyArrange));
            const float sSide = juce::jlimit (minScale, 1.5f, juce::jmin ((float) pairRoom / (float) (2 * baseWidth), capSide));
            const bool sideBySide = (float) pairRoom >= 2.0f * (float) baseWidth * minScale && sSide >= 0.9f * sStack;
            const float s = sideBySide ? sSide : sStack;
            scale = s;
            const int panelW = (int) std::ceil ((float) baseWidth * s);
            const int x = juce::jmax (0, (viewW - panelW) / 2);
            int y = 0;
            if (sideBySide)
            {
                const int x0 = juce::jmax (edge, (viewW - (2 * panelW + gap)) / 2), x1 = x0 + panelW + gap;
                const int headerH = placeScaled (*header, x0, 0, Header::height, s);
                int yr = placeScaled (*guitar, x1, 0, GuitarStrip::height, s) + gap;
                yr += placeScaled (*band, x1, yr, BandPanel::height, s);
                y = juce::jmax (headerH, yr) + gap;
            }
            else
            {
                y += placeScaled (*guitar, x, y, GuitarStrip::height, s) + gap;
                y += placeScaled (*header, x, y, Header::height, s) + gap;
                y += placeScaled (*band, x, y, BandPanel::height, s) + gap;
            }
            arrange->setPanelScale (s);
            const int arrH = juce::jlimit (ArrangeView::minimumHeight (s), ArrangeView::maximumHeight (s), viewH - y - gap);
            arrange->setBounds (edge, y, juce::jmax (100, viewW - 2 * edge), arrH);
            roll->setPanelScale (s);
            roll->setBounds (arrange->getBounds());
            y += arrH + gap;
            for (auto& st : strips)
                y += placeScaled (*st, x, y, TrackStrip::height, s) + juce::roundToInt (4.0f * s);
            cardTitle = juce::Rectangle<int> (x, y, panelW, juce::roundToInt (26.0f * s));
            cardScale = s;
            if (card != nullptr)
            {
                y += cardTitle.getHeight();
                y += placeScaled (*card, x, y, cardH, s) + gap;
            }
            y += placeScaled (*play, x, y, PlayPanel::height, s) + gap;
            y += placeScaled (*learn, x, y, LearnPanel::height, s) + gap;
            shownHeight = y;
            shownWidth = juce::jmax (viewW, x + panelW, arrange->getRight() + edge);
        }
        setSize (shownWidth, shownHeight);
    }

    void LooperPanel::resized() {}

    void LooperPanel::showNotes (int track)
    {
        roll->setTrack (track);
        rollShown = true;
        arrange->setVisible (false);
        roll->setVisible (true);
        roll->refreshNow();
    }

    void LooperPanel::hideNotes()
    {
        rollShown = false;
        roll->setVisible (false);
        arrange->setVisible (true);
        arrange->refreshNow();
    }

    void LooperPanel::paint (juce::Graphics& g)
    {
        g.fillAll (colours::bg);
        if (card != nullptr)
        {
            g.saveState();
            g.addTransform (juce::AffineTransform::scale (cardScale).translated ((float) cardTitle.getX(), (float) cardTitle.getY()));
            g.setFont (fonts->get (Face::labelSemi, 13.0f, 0.2f));
            g.setColour (colours::amber);
            const int slot = rk::maxModules + cardTrack;
            g.drawText ("TRACK " + juce::String (cardTrack + 1) + juce::String (juce::CharPointer_UTF8 ("  INSTRUMENT  \xc2\xb7  "))
                            + rk::engineChoices()[juce::jlimit (0, 2, juce::roundToInt (plainOf (processor.slotParam (slot, rk::pEngine))))]
                            + "  (recorded before the track's LEVEL, PAN, CUT and sends)",
                        juce::Rectangle<int> (margin, 4, baseWidth - 2 * margin, 20), juce::Justification::centredLeft, false);
            g.restoreState();
        }
    }

    void LooperPanel::refresh()
    {
        ++frame;
        const bool blink = (frame / 8) % 2 == 0;
        play->refresh();
        guitar->refresh();
        header->refresh (blink);
        band->refresh();
        for (auto& s : strips)
            s->refresh (blink, true);
        learn->refresh (blink);
        if (card != nullptr && cardTrack >= 0)
        {
            const bool audioIn = plainOf (param (processor, lpp::trackParamId (cardTrack, lpp::tSrc))) >= 0.5f;
            if (audioIn)
                openEditor (cardTrack);       // an AUDIO IN track has no instrument to edit: close
        }
        // TEMPO, BEATS or LENGTH changed while the loops are locked: put back by the looper; ask
        auto& ask = processor.getLooper().lockAsk;
        const int serial = ask.serial.load();
        if (serial != lastLockAsk)
        {
            lastLockAsk = serial;
            askClearForChange (ask.bpm.load(), ask.beats.load(), ask.bars.load());
        }
    }

    void LooperPanel::askClearForChange (double bpm, int beats, int bars)
    {
        if (asking)
            return;
        auto& m = processor.getLooper().meters;
        asking = true;
        const juce::String now = juce::String (juce::roundToInt (m.loopBpm.load())) + " BPM, " + juce::String (m.loopBeats.load())
                               + " beats per bar, " + juce::String (m.loopBars.load()) + " bars";
        const juce::String wanted = juce::String (juce::roundToInt (bpm)) + " BPM, " + juce::String (beats) + " beats per bar, "
                                  + juce::String (bars) + " bars";
        juce::Component::SafePointer<LooperPanel> safe (this);
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Clear the loops to change the timeline?",
                                            "The loops are recorded at " + now + ": TEMPO, BEATS and LENGTH are locked while a "
                                            "track holds a loop.\n\nClear all the loops and use " + wanted + "?",
                                            "Clear and change", "Keep the loops", this,
                                            juce::ModalCallbackFunction::create ([safe, bpm, beats, bars] (int result)
                                            {
                                                if (safe == nullptr)
                                                    return;
                                                safe->asking = false;
                                                if (result == 1)
                                                    safe->processor.getLooper().clearAndApply (bpm, beats, bars);
                                            }));
    }

    juce::String LooperPanel::playIntoText (JamRackProcessor& p, int armed)
    {
        if (armed < 0)
            return "PLAY INTO: RACK";
        const int slot = rk::maxModules + armed;
        const bool audioIn = plainOf (param (p, lpp::trackParamId (armed, lpp::tSrc))) >= 0.5f;
        juce::String sound;
        if (audioIn)
            sound = "AUDIO IN (the guitar)";
        else
        {
            const int engine = juce::jlimit (0, 2, juce::roundToInt (plainOf (p.slotParam (slot, rk::pEngine))));
            const int sp = engine == rk::engineAnalog ? rk::pPreset : (engine == rk::engineGm ? rk::pGmSound : rk::pSfzBank);
            sound = rk::engineChoices()[engine] + " " + p.slotParam (slot, sp).getCurrentValueAsText();
        }
        return "PLAY INTO: TRACK " + juce::String (armed + 1) + juce::String (juce::CharPointer_UTF8 (" \xc2\xb7 ")) + sound;
    }

    void LooperPanel::confirmClearArmed (juce::Component* parent, JamRackProcessor& p)
    {
        auto& lo = p.getLooper();
        const int t = lo.getArmed();
        if (t < 0)
            return;
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Clear track " + juce::String (t + 1) + "?",
                                            "Its loop is erased (it cannot be undone).", "Clear", "Cancel", parent,
                                            juce::ModalCallbackFunction::create ([&p, t] (int result)
                                            {
                                                if (result == 1)
                                                    p.getLooper().post (Cmd::clear, t);
                                            }));
    }
}
