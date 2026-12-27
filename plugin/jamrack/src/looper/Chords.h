// JamRack app, BAND (29 October 2026): the chords of a recorded track, read from its NOTES
// (the MidiLane the looper keeps for a recording track: the guitar's notes through MidPluck's
// engines, or the keyboards'), on the loop's own grid. No audio analysis: the notes are there.
//
// For every beat of the loop: the pitch classes sounding (each note weighs its velocity x the
// share of the beat it covers; the lowest note of the beat is the bass hint), then the chord
// of each BAR, or of each HALF BAR when the two halves clearly disagree, by template matching
// (major, minor, 7, m7, maj7, dim, sus4, power chord): chord tones count for, other tones
// against, the root and the bass agreeing count extra, simpler chords win ties. A beat with
// nothing sounding keeps the chord before it. Pure C++, no JUCE: tested by
// jamrack_looper_tests band.
#pragma once

#include <string>
#include <vector>

namespace jamrack::looper::chords
{
    /** A note of the lane, in loop frames. */
    struct Note
    {
        long long start = 0, length = 0;
        int key = 0, velocity = 0;
    };

    enum class Quality : int { none = -1, major = 0, minor = 1, dom7 = 2, min7 = 3, maj7 = 4, dim = 5, sus4 = 6, power = 7, count = 8 };

    struct Chord
    {
        int root = -1;                    // pitch class 0..11 (C = 0), -1 = no chord
        Quality quality = Quality::none;
        float score = 0.0f;               // how well the template fits (0..1 roughly)
        bool operator== (const Chord& o) const noexcept { return root == o.root && quality == o.quality; }
        bool operator!= (const Chord& o) const noexcept { return ! (*this == o); }
    };

    /** The loop's grid: frames, and beats per bar. */
    struct Grid
    {
        long long length = 0, bar = 0, beat = 0;
        int beats = 4;
        int bars() const noexcept { return bar > 0 ? static_cast<int> (length / bar) : 0; }
        int totalBeats() const noexcept { return bars() * beats; }
    };

    /** The pitch-class weights of each beat (12 per beat) and the bass pitch class (-1 none). */
    struct BeatProfile
    {
        float weight[12] = {};
        int bass = -1;
        float total = 0.0f;
    };
    std::vector<BeatProfile> beatProfiles (const std::vector<Note>& notes, const Grid& g);

    /** The best chord for a set of weights (template matching). */
    Chord bestChord (const float (&weight)[12], int bassPc);

    /** One chord per beat of the loop (g.totalBeats() entries), as described above. */
    std::vector<Chord> detect (const std::vector<Note>& notes, const Grid& g);

    /** "", "m", "7", "m7", "maj7", "dim", "sus4", "5". */
    const char* qualitySuffix (Quality q) noexcept;
    /** "Am7", "F#", "N.C." */
    std::string chordName (const Chord& c);
    /** The chord tones' pitch classes (0..11) of a chord, root first; empty for none. */
    std::vector<int> chordTones (const Chord& c);
}
