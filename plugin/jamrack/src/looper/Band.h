// JamRack app, BAND (29 October 2026): a bass line and a drum part for a chord progression, on
// the loop's grid, in one of six styles, written as notes the looper plays through two of its
// tracks' instruments (Looper::setGeneratedNotes). Rule-based patterns of our own (nothing
// reused: every open-source generator is GPL or Java, docs/band-notes), the Trio+ idea: the
// player records a chord progression, the band plays along.
//
// Patterns are described per bar in beats (a hit at 2.5 = the "and" of beat 2), with the
// chord of that beat; they are written for 4 beats and fold onto other meters (2..7 beats:
// a hit beyond the bar is dropped, the backbeats are the even beats). INTENSITY 1..3 adds
// hits. Velocities are humanised by a deterministic generator seeded by the caller (GENERATE
// again = another seed = another take, as the Trio does not play the same thing twice).
//
// Drums use the General MIDI / 808 kit keys (36 kick, 38 snare, 42 / 46 hats, 37 rim, 39
// clap, 49 crash, 51 ride); the bass stays in E2..D#3 (40..51) before the track's OCTAVE
// (track 1, Synth Basses, sits an octave down by default). Pure C++, no JUCE.
#pragma once

#include "Chords.h"

#include <vector>

namespace jamrack::looper::band
{
    enum class Style : int { rock = 0, pop = 1, funk = 2, shuffle = 3, ballad = 4, bossa = 5, count = 6 };
    const char* styleName (Style s) noexcept;      // "ROCK", "POP", "FUNK", "SHUFFLE", "BALLAD", "BOSSA"

    namespace drums
    {
        constexpr int kick = 36, rim = 37, snare = 38, clap = 39, hatClosed = 42, hatPedal = 44, hatOpen = 46,
                      crash = 49, ride = 51, tomLow = 41, tomMid = 45, tomHi = 48;
    }

    struct Options
    {
        Style style = Style::rock;
        int intensity = 2;                 // 1..3
        unsigned seed = 1;                 // humanisation
        int bassLow = 40;                  // lowest bass key (E2): roots land in [bassLow, bassLow + 12)
    };

    /** A generated note, in loop frames (like chords::Note). */
    struct GenNote
    {
        long long start = 0, length = 0;
        int key = 0, velocity = 100;
    };

    /** The bass and the drums for one chord per beat (chords::detect) on the grid. Notes are
     *  sorted by start; nothing beyond the loop (a note ending after the loop's end wraps,
     *  the looper handles it). */
    void generate (const std::vector<chords::Chord>& perBeat, const chords::Grid& g, const Options& o,
                   std::vector<GenNote>& bass, std::vector<GenNote>& drumsOut);
}
