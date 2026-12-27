// JamRack app 0.4.0: the arrange view's geometry, as pure functions (unit-tested in
// jamrack_looper_tests, group "arrange").
//   - scroll modes: PAGE (the view flips a page when the play head leaves it), CENTER (the play
//     head stays in the middle, the content scrolls; clamped at the loop's ends), MANUAL (no
//     follow);
//   - zoom: the span shown = loop / zoom, from the whole loop (zoom 1) down to half a beat;
//     zooming around a point keeps the frame under it in place;
//   - REVERSE and HALF SPEED: where a stretch of a track's loop is HEARD within the loop
//     (reverse: mirrored; half speed: stretched twice, one half of the loop per cycle, the
//     half being played chosen from the track's read head);
//   - the play head snapped to the nearest beat.
#pragma once

#include <algorithm>
#include <cmath>

namespace jamrack::arrange
{
    enum class Scroll : int { page = 0, centre = 1, manual = 2 };

    inline double clampStart (double start, double span, double length) noexcept
    {
        if (! (span < length))
            return 0.0;
        return std::max (0.0, std::min (length - span, start));
    }

    /** Where the view starts (frames) so that it follows the play head in `mode`. */
    inline double followStart (Scroll mode, double playhead, double start, double span, double length) noexcept
    {
        if (! (span < length) || span <= 0.0)
            return 0.0;
        switch (mode)
        {
            case Scroll::page:
                if (playhead < start || playhead >= start + span)
                    start = std::floor (playhead / span) * span;
                break;
            case Scroll::centre:
                start = playhead - 0.5 * span;
                break;
            case Scroll::manual:
            default:
                break;
        }
        return clampStart (start, span, length);
    }

    /** The largest zoom: half a beat across the view. */
    inline double maxZoom (double length, double beat) noexcept
    {
        return beat > 0.0 && length > 0.0 ? std::max (1.0, length / (0.5 * beat)) : 1.0;
    }

    inline double clampZoom (double zoom, double length, double beat) noexcept
    {
        return std::max (1.0, std::min (maxZoom (length, beat), std::isfinite (zoom) ? zoom : 1.0));
    }

    inline double spanFor (double zoom, double length, double beat) noexcept
    {
        return length > 0.0 ? length / clampZoom (zoom, length, beat) : 0.0;
    }

    /** The new start after a zoom to newSpan that keeps `anchor` (a frame) where it was. */
    inline double zoomAround (double start, double span, double newSpan, double anchor, double length) noexcept
    {
        const double rel = span > 0.0 ? (anchor - start) / span : 0.5;
        return clampStart (anchor - rel * newSpan, newSpan, length);
    }

    /** Half speed: which half of the loop (0 or 1) the track plays during this cycle. */
    inline int halfCycle (double readHead, double pos, double length, bool reverse) noexcept
    {
        if (length <= 0.0)
            return 0;
        const double rh = reverse ? length - readHead : readHead;
        const double c = std::floor ((2.0 * rh - pos) / length + 0.5);
        return ((long long) c % 2 + 2) % 2 == 0 ? 0 : 1;
    }

    /**
     * Where the stretch [b0, b1) of a track's loop (b1 may pass the end: it wraps) is heard in
     * the loop [0, length) for this cycle: up to four pieces in out[k][0..1]; returns how many.
     */
    inline int playbackSpans (double b0, double b1, double length, bool reverse, bool half, int cycle, double (&out)[4][2]) noexcept
    {
        int n = 0;
        if (length <= 0.0 || b1 <= b0)
            return 0;
        double pieces[2][2] = { { b0, std::min (b1, length) }, { 0.0, b1 - length } };
        const int numPieces = b1 > length ? 2 : 1;
        for (int p = 0; p < numPieces && n < 4; ++p)
        {
            double t0 = pieces[p][0], t1 = pieces[p][1];
            if (t1 <= t0)
                continue;
            if (half)
            {
                t0 = 2.0 * t0 - cycle * length;
                t1 = 2.0 * t1 - cycle * length;
                t0 = std::max (0.0, t0);
                t1 = std::min (length, t1);
                if (t1 <= t0)
                    continue;
            }
            if (reverse)
            {
                const double r0 = length - t1, r1 = length - t0;
                t0 = r0;
                t1 = r1;
            }
            out[n][0] = t0;
            out[n][1] = t1;
            ++n;
        }
        return n;
    }

    /** The frame of the track's loop heard at time t of the loop (the inverse, for waveforms). */
    inline double bufferFrameAt (double t, double length, bool reverse, bool half, int cycle) noexcept
    {
        if (reverse)
            t = length - t;
        if (half)
            t = 0.5 * (t + cycle * length);
        return std::max (0.0, std::min (length, t));
    }

    /** The nearest beat to `frame` in [0, length). */
    inline long long snapToBeat (double frame, long long beat, long long length) noexcept
    {
        if (beat <= 0 || length <= 0)
            return 0;
        long long b = (long long) std::floor (frame / (double) beat + 0.5) * beat;
        if (b >= length)
            b = 0;
        return std::max (0LL, b);
    }
}
