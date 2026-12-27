#include "NoteEdit.h"

#include <algorithm>
#include <cmath>

namespace jamrack::looper::noteedit
{
    namespace
    {
        long long posMod (long long a, long long m) noexcept { return m > 0 ? ((a % m) + m) % m : 0; }

        long long snapped (long long start, double grid, long long length, float strength) noexcept
        {
            if (grid <= 0.0 || length <= 0)
                return start;
            const double target = std::round ((double) start / grid) * grid;
            const double s = (double) start + ((double) target - (double) start) * (double) std::min (1.0f, std::max (0.0f, strength));
            return posMod ((long long) std::llround (s), length);
        }
    }

    const char* gridName (int grid) noexcept
    {
        static const char* const names[gridCount] = { "OFF", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" };
        return names[std::min ((int) gridCount - 1, std::max (0, grid))];
    }

    double gridFrames (int grid, long long beatFrames) noexcept
    {
        static const double perBeat[gridCount] = { 0.0, 1.0, 2.0, 3.0, 4.0, 6.0, 8.0 };
        const int g = std::min ((int) gridCount - 1, std::max (0, grid));
        return g == gridOff || beatFrames <= 0 ? 0.0 : (double) beatFrames / perBeat[g];
    }

    void quantize (std::vector<Note>& notes, double grid, long long loopLength, float strength, size_t from)
    {
        for (size_t i = from; i < notes.size(); ++i)
            notes[i].start = snapped (notes[i].start, grid, loopLength, strength);
    }

    void quantizeSelected (std::vector<Note>& notes, const std::vector<char>& selected, double grid, long long loopLength, float strength)
    {
        for (size_t i = 0; i < notes.size(); ++i)
            if (i < selected.size() && selected[i] != 0)
                notes[i].start = snapped (notes[i].start, grid, loopLength, strength);
    }

    void bakeSustain (std::vector<Note>& notes, const std::vector<Pedal>& pedal, long long loopLength)
    {
        if (pedal.empty() || loopLength <= 0)
            return;
        for (auto& n : notes)
        {
            const long long end = n.start + n.length;
            bool down = false;
            long long release = -1;
            for (const auto& p : pedal)
            {
                if (p.at <= end)
                    down = p.down;                  // the pedal's state when the key comes up
                else if (down && ! p.down)
                {
                    release = p.at;                 // ...and its next release
                    break;
                }
                else if (! down)
                    break;
            }
            if (down)
                n.length = std::min (loopLength, (release >= 0 ? release : n.start + loopLength) - n.start);
        }
    }

    void clean (std::vector<Note>& notes, long long loopLength, long long minLength)
    {
        if (loopLength <= 0)
        {
            notes.clear();
            return;
        }
        minLength = std::max (1LL, std::min (minLength, loopLength));
        for (auto& n : notes)
        {
            n.start = posMod (n.start, loopLength);
            n.length = std::min (loopLength, std::max (minLength, n.length));
            n.key = std::min (127, std::max (0, n.key));
            n.velocity = std::min (127, std::max (1, n.velocity));
        }
        std::stable_sort (notes.begin(), notes.end(), [] (const Note& a, const Note& b)
        {
            return a.start != b.start ? a.start < b.start : a.key < b.key;
        });
        // the same key twice at the same start: one (the louder); twice at once: the earlier one cut
        std::vector<Note> out;
        out.reserve (notes.size());
        int last[128];
        for (auto& l : last) l = -1;
        for (const auto& n : notes)
        {
            const int li = last[n.key];
            if (li >= 0)
            {
                auto& prev = out[(size_t) li];
                if (prev.start == n.start)
                {
                    prev.velocity = std::max (prev.velocity, n.velocity);
                    prev.length = std::max (prev.length, n.length);
                    continue;
                }
                if (prev.start + prev.length > n.start)
                    prev.length = std::max (1LL, n.start - prev.start);
            }
            last[n.key] = (int) out.size();
            out.push_back (n);
        }
        // across the loop's end: a note that wraps is cut where the same key starts again
        for (auto& n : out)
        {
            if (n.start + n.length <= loopLength)
                continue;
            const long long over = n.start + n.length - loopLength;
            for (const auto& first : out)
            {
                if (first.start >= over)
                    break;
                if (first.key == n.key && &first != &n)
                {
                    n.length = std::max (1LL, loopLength - n.start + first.start);
                    break;
                }
            }
        }
        notes.swap (out);
    }
}
