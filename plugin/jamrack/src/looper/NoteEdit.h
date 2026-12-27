// JamRack app 0.6.0 (8 December 2026): the notes of a looper track as data, for the piano
// roll and the quantize (pure functions: unit-tested in jamrack_looper_tests, group "notes").
//
// A NOTES track plays its notes through its instrument at each cycle (Looper's lane player)
// instead of a recorded sound: its notes can be moved, resized, added, removed, quantized.
// A track gets there by the piano roll's first edit, by REC QUANTIZE (the take becomes its
// notes, quantized, when it ends), by BAND (the generated parts), or by recording onto a
// NOTES track (the new notes are merged into it).
//
//   Grid          OFF | 1/4 | 1/8 | 1/8T | 1/16 | 1/16T | 1/32 of the loop's beat (a quarter)
//   quantize()    the notes' starts to the nearest grid line (strength 0..1), the lengths
//                 kept; a start pulled past the loop's end wraps to its start
//   bakeSustain() the sustain pedal recorded beside the notes becomes longer notes (the
//                 player has no pedal)
//   clean()       starts inside the loop, lengths 1..loop, the same key never twice at once
//                 (the earlier one is cut where the next starts), sorted by start then key:
//                 what the lane player and the piano roll expect
#pragma once

#include "Band.h"

#include <vector>

namespace jamrack::looper::noteedit
{
    using Note = band::GenNote;      // start, length (loop frames), key, velocity

    enum Grid : int { gridOff = 0, grid4, grid8, grid8T, grid16, grid16T, grid32, gridCount };

    /** "OFF", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32". */
    const char* gridName (int grid) noexcept;
    /** The grid's step in frames (0 for OFF): the beat is a quarter note. */
    double gridFrames (int grid, long long beatFrames) noexcept;

    /** The pedal at frame `at`, down or up. For bakeSustain the notes' starts and the pedal's
     *  times are on ONE line in time order (a take that wraps the loop's end goes on past the
     *  loop's length: the caller unwraps, clean() wraps the starts back). */
    struct Pedal { long long at = 0; bool down = false; };

    /** Starts to the grid; `from`: only the notes from this index on (a take merged into older notes). */
    void quantize (std::vector<Note>& notes, double gridFrames, long long loopLength, float strength = 1.0f, size_t from = 0);
    /** The same for the chosen notes (selected[i] != 0). */
    void quantizeSelected (std::vector<Note>& notes, const std::vector<char>& selected, double gridFrames, long long loopLength, float strength = 1.0f);

    /** A note that ends while the pedal is down lasts until the pedal comes up (or one loop). */
    void bakeSustain (std::vector<Note>& notes, const std::vector<Pedal>& pedal, long long loopLength);

    /** Normalises (see above). minLength: the shortest note kept (frames). */
    void clean (std::vector<Note>& notes, long long loopLength, long long minLength = 64);
}
