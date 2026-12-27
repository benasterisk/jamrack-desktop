// JamRack app 0.5.2 (6 December 2026): the GUITAR strip at the top of the LOOPER tab. The
// guitar's settings lived on the RACK tab only: changing MONO / POLY, GAIN or STYLE while
// looping meant leaving the LOOPER tab. The strip brings the ones touched while playing
// (the full GUITAR face stays on the RACK tab: BEND, BEND RANGE, OCTAVE, TRANSPOSE, MIDI CH):
//   MODE      MONO | POLY beta
//   readout   the input level (after GAIN), the note heard / held (MONO) or the notes
//             sounding (POLY)
//   GAIN, SENS, DECAY, DYN   as on the GUITAR face (SENS and DECAY greyed in POLY)
//   STYLE     CHORDS | LINES | AUTO (the position AUTO runs on outlined), ARP (ARPEGGIO);
//             greyed in MONO
// The same parameters as the GUITAR face: both follow each other. Message thread; fed by
// the editor's 30 Hz timer from the guitar's meters (relaxed atomics).
#pragma once

#include "JamRackProcessor.h"
#include "ui/JamrackLookAndFeel.h"
#include "ui/Widgets.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace jamrack::ui
{
    class GuitarStrip final : public juce::Component
    {
    public:
        static constexpr int height = 82;

        explicit GuitarStrip (JamRackProcessor&);

        void resized() override;
        void paint (juce::Graphics&) override;
        /** The editor's 30 Hz timer. */
        void refresh();

        /** What the readout shows (the tests). */
        juce::String noteText() const { return shownNote; }

    private:
        JamRackProcessor& processor;
        juce::SharedResourcePointer<Fonts> fonts;
        Segmented mode;
        Knob gain, sens, decay, dyn;
        Segmented style;
        Knob arpeggio;
        juce::String shownNote;
        juce::Colour noteColour;
        float shownDb = -60.0f;
        int shownBar = -1, lastPoly = -1;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GuitarStrip)
    };
}
