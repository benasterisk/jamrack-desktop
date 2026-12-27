// JamRack 0.3: the PLAY panel of the window (JamRack FX, Inst and the app, under the GUITAR
// face; the app shows it on the LOOPER tab too):
//   NOTE      the note detected, big enough to read from a distance: MONO = the note heard
//             (name + octave, "E2", "C#4") with a tuner needle in cents, amber while only
//             heard, teal while it is held (sent); POLY = the notes sounding, in order
//             (the guitar's notes as sent, after OCTAVE / TRANSPOSE)
//   EVEN      every guitar note (MONO and POLY) at one VELOCITY, for the sound AND the MIDI
//             output (like the web's DYN at 0); off by default: MidPluck's velocities.
//             Keyboard and MIDI-input notes keep their own velocity
//   PROFILE   (29 October 2026) the guitar profile of the POLY bank: GENERIC or a saved
//             calibration (a menu: the saved profiles, Calibrate..., Import..., Export...,
//             Delete...), the CALIBRATE button that opens the assistant (CalibrationDialog),
//             and how many strings the profile measured / "building..." while the engine
//             rebuilds its bank
//   SAFETY LIMITER  LIMITER (on by default; switching it off asks first and turns the
//             section red), CEILING (-24..0 dBFS), the gain reduction now, the latency added
// Message thread; fed by the editor's 30 Hz timer from the processor's atomics (the guitar's
// meters, its held-note bits, the limiter's reduction): nothing is shared with the audio
// thread but atomics.
#pragma once

#include "JamRackProcessor.h"
#include "ui/JamrackLookAndFeel.h"
#include "ui/Widgets.h"
#include "ui/RackWidgets.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace jamrack::ui
{
    /** The big note display (NOTE). */
    class NoteDisplay final : public juce::Component,
                              public juce::SettableTooltipClient
    {
    public:
        struct View
        {
            bool poly = false, bypassed = false, polyReady = true;
            int heard = -1;          // MONO: nearest note of the pitch heard, -1 none
            int cents = 0;           // MONO
            int held = -1;           // MONO: the note sent (after the shift), -1 none
            int shift = 0;           // OCTAVE x 12 + TRANSPOSE
            juce::uint64 notes[2] = {};   // POLY: the notes sounding (bits)
            bool operator== (const View& o) const noexcept
            {
                return poly == o.poly && bypassed == o.bypassed && polyReady == o.polyReady && heard == o.heard
                    && cents == o.cents && held == o.held && shift == o.shift && notes[0] == o.notes[0] && notes[1] == o.notes[1];
            }
        };

        void setView (const View& v);
        const View& getView() const noexcept { return view; }
        void paint (juce::Graphics&) override;

        /** "E2", "C#4" (C4 = MIDI 60). */
        static juce::String noteName (int midi);

    private:
        juce::SharedResourcePointer<Fonts> fonts;
        View view;
        bool shown = false;
    };

    class PlayPanel final : public juce::Component
    {
    public:
        static constexpr int height = 136;

        explicit PlayPanel (JamRackProcessor&);
        ~PlayPanel() override;

        void resized() override;
        void paint (juce::Graphics&) override;
        /** The editor's 30 Hz timer. */
        void refresh();

        /** The PROFILE menu (tests: what it offers). */
        void showProfileMenu();

    private:
        class LimiterButton;

        void importProfile();
        void exportProfile();
        void deleteProfile();
        void refreshProfile();

        JamRackProcessor& processor;
        juce::SharedResourcePointer<Fonts> fonts;
        NoteDisplay note;
        juce::ToggleButton even { "EVEN" };
        juce::ButtonParameterAttachment evenAttachment;
        Stepper velocity;
        std::unique_ptr<LimiterButton> limiterButton;
        Knob ceiling;
        juce::TextButton profileButton { "GENERIC" }, calibrateButton { "CALIBRATE" };
        std::unique_ptr<juce::FileChooser> chooser;
        juce::String profileLine, shownProfileName;
        bool shownApplied = true;
        float shownReduction = 0.0f, heldReduction = 0.0f;
        int holdFrames = 0;
        bool limiterOn = true, evenOn = false;
    };
}
