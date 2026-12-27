// JamRack app: the LOOPER view of the app's window (JamRackEditor, tab LOOPER), in the
// JAMRACK look (MidPluck's widgets, ui/RackWidgets). Message thread only; reads the looper's
// meters (relaxed atomics) at the editor's 30 Hz.
//
// 0.4.0 (the DAW-like looper):
//   LOOPER     the play head (bar . beat, time / loop), PLAY (from the play head), STOP (again:
//              bar 1), CLEAR ALL, LENGTH in bars (- / +, PRESETS), LOCKED / FREE
//   METRONOME  NEVER | REC ONLY | REC + PLAY | ALWAYS, START / STOP (ALWAYS), COUNT-IN OFF |
//              1 BAR | 2 BARS, BPM (the app's TEMPO), TAP, BEATS per bar, VOL, the beat lights
//   LOOP       REC > PLAY | REC > DUB, the input MONITOR, the loop in time, the memory
//   RECORDER   REC WAV (the output, without the click, to a file chosen here), EXPORT LOOPS
//   BAND       (29 October 2026, ui/BandPanel) CHORDS FROM a track's notes, STYLE, INTENSITY, the
//              BASS and DRUMS tracks, GENERATE / CLEAR BAND, the chords found
//   ARRANGE    the arrange view (ui/ArrangeView): ruler, play head, one lane per track
//   GUITAR     (6 December 2026, ui/GuitarStrip) at the very top: MODE, the level and the note, GAIN,
//              SENS, DECAY, DYN, STYLE, ARPEGGIO, so that playing into a loop needs no tab change
// Layout (layoutFor): one column (header, the arrange view taking the rest of the height,
// the tracks' controls, the instrument, the note, the footswitches) or, from twoColumnWidth,
// two (header + arrange view | note, tracks, instrument, footswitches); the 960-wide panels
// scaled from the readable minimum (setMinScale: 90 % on a 100 % display, 72 % at Windows'
// 125 %) to 150 % (125 % on the right), smaller on a short window (0.5.1) so that the header,
// BAND and a roomy arrange view share the height; the arrange view in real pixels. When TEMPO, BEATS
// or LENGTH change while the loops are locked, the panel asks whether to clear them.
//   TRACKS     six strips: ARM (the number: PLAY INTO this track), the instrument (ANALOG,
//              GM, SFZ or AUDIO IN) and its sound, EDIT (the instrument's controls below the
//              strips: the rack's module card), REC / DUB / PLAY (its light: red, amber
//              blinking, teal), UNDO, CLEAR, REVERSE, HALF, MUTE, SOLO, LEVEL, PAN, CUT, REV,
//              DLY, FEEDBACK, the loop's position and level
//   FOOTSWITCHES  MIDI LEARN: one row per action (LEARN, the switch bound, momentary or
//              toggle, clear)
// Keyboard (the app's window, ui/PcKeyboard): the digit row 1..6 arms a track (its number again =
// back to the RACK), Enter = REC / PLAY of the armed track, Ctrl + Z = UNDO, Backspace = CLEAR
// (asks first); the letter rows, Space, Z / X / C / V play notes as on the web.
#pragma once

#include "JamRackProcessor.h"
#include "ui/JamrackLookAndFeel.h"
#include "ui/PlayPanel.h"
#include "ui/ArrangeView.h"
#include "ui/BandPanel.h"
#include "ui/GuitarStrip.h"
#include "ui/PianoRoll.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <functional>
#include <memory>

namespace jamrack::ui
{
    class LooperPanel final : public juce::Component
    {
    public:
        static constexpr int baseWidth = 960;
        /** The editor's module card for track k's instrument (rack slot maxModules + k). */
        using CardFactory = std::function<std::unique_ptr<juce::Component> (int track)>;

        LooperPanel (JamRackProcessor&, CardFactory);
        ~LooperPanel() override;

        static constexpr int twoColumnWidth = 1800;
        /** Lays the view out for a viewport of w x h logical pixels: its size follows. */
        void layoutFor (int w, int h);
        /** The panels' readable minimum (layout::minScaleFor the display), used by layoutFor. */
        void setMinScale (float s) noexcept { minScale = s; }
        /** The height laid out (it grows when a track's instrument is open). */
        int contentHeight() const;
        int columnsUsed() const noexcept { return columns; }
        float panelScale() const noexcept { return scale; }
        ArrangeView* getArrange() const noexcept { return arrange.get(); }
        /** (0.6.0) The piano roll of track k in place of the arrange view; hideNotes: back. */
        void showNotes (int track);
        void hideNotes();
        bool isShowingNotes() const noexcept { return rollShown; }
        PianoRoll* getPianoRoll() const noexcept { return roll.get(); }
        /** The editor's 30 Hz timer. */
        void refresh();
        /** Called when contentHeight() changed (the editor re-lays its viewport out). */
        std::function<void()> onHeightChange;

        void paint (juce::Graphics&) override;
        void resized() override;

        /** "PLAY INTO: TRACK 2 · GM String ensemble 1" for the window's tab bar. */
        static juce::String playIntoText (JamRackProcessor&, int armed);

        /** Backspace (the app window): asks, then clears the armed track. */
        static void confirmClearArmed (juce::Component* parent, JamRackProcessor&);

        /** Opens track k's instrument under the strips (closes it if it is open). */
        void editTrack (int track) { openEditor (track); }

    private:
        class Header;
        class TrackStrip;
        class LearnPanel;

        void openEditor (int track);
        void askClearForChange (double bpm, int beats, int bars);

        JamRackProcessor& processor;
        CardFactory makeCard;
        std::unique_ptr<PlayPanel> play;      // the detected note, EVEN, the safety limiter (as on the RACK tab)
        std::unique_ptr<GuitarStrip> guitar;   // 6 December 2026: the guitar's settings without leaving the tab
        std::unique_ptr<Header> header;
        std::unique_ptr<BandPanel> band;       // 29 October 2026: chords from a track's notes -> bass + drums
        std::unique_ptr<ArrangeView> arrange;
        std::unique_ptr<PianoRoll> roll;       // 8 December 2026: a track's notes, in place of the arrange view
        bool rollShown = false;
        std::unique_ptr<TrackStrip> strips[jamrack::looper::numTracks];
        std::unique_ptr<juce::Component> card;
        int cardTrack = -1;
        std::unique_ptr<LearnPanel> learn;
        juce::SharedResourcePointer<Fonts> fonts;
        int shownHeight = 0, shownWidth = 0;
        int viewW = 960, viewH = 800;
        int columns = 1;
        float scale = 1.0f, cardScale = 1.0f, minScale = 0.9f;
        juce::Rectangle<int> cardTitle;
        int frame = 0;
        int lastLockAsk = 0;
        bool asking = false;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LooperPanel)
    };
}
