// JamRack app, the BAND section of the LOOPER tab (29 October 2026): record a chord
// progression on a track (the guitar through POLY, the keyboard; on an AUDIO IN track the
// notes are kept beside the audio), press GENERATE: the chords are read from the track's
// notes (looper/Chords), a bass line and a drum part are written in the chosen style
// (looper/Band) and two tracks play them through their instruments (Looper::setGeneratedNotes).
//   CHORDS FROM   AUTO (the track with the most notes) or a track
//   STYLE         ROCK | POP | FUNK | SHUFFLE | BALLAD | BOSSA
//   INTENSITY     1 | 2 | 3
//   BASS / DRUMS  the track that plays each part (OFF: none); it must be empty
//   AUTO          (7 December 2026) the band starts by itself when the chord take ends: its
//                 LENGTH bars written, or REC pressed again (hands stay on the guitar)
//   GENERATE      another press = another take (the humanisation changes)
//   CLEAR         drops the parts
// The line under the controls shows the chords found, one per bar (two when a bar splits),
// and what happened. Message thread; settings kept in the looper's state.
#pragma once

#include "JamRackProcessor.h"
#include "ui/JamrackLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace jamrack::ui
{
    class BandPanel final : public juce::Component
    {
    public:
        static constexpr int height = 78;

        explicit BandPanel (JamRackProcessor&);

        void resized() override;
        void paint (juce::Graphics&) override;
        /** The editor's 30 Hz timer. */
        void refresh();

        /** GENERATE (also for the tests): false with the reason in statusText(). */
        bool generate();
        void clearParts();
        juce::String statusText() const { return status; }
        juce::String chordsText() const { return chordLine; }

    private:
        void updateLabels();
        void showReport();

        JamRackProcessor& processor;
        juce::SharedResourcePointer<Fonts> fonts;
        juce::TextButton chordTrack, style, intensity, bassTrack, drumTrack, autoButton { "AUTO" }, generateButton { "GENERATE" },
                         clearButton { "CLEAR" };
        juce::String status, chordLine;
        bool statusWarn = false, shownAuto = false;
        int shownReport = 0;
        bool shownGenerated[6] = {};
    };
}
