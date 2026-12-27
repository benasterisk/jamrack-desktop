#include "BarCore.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace jamrack::looper
{
    namespace
    {
        long long posMod (long long a, long long m) noexcept { return m <= 0 ? 0 : ((a % m) + m) % m; }
    }

    //==============================================================================
    BarCore::BarCore (double sampleRate, Storage& s, MidiLane* l)
        : sr (sampleRate > 0 ? sampleRate : 48000.0), store (&s), lanes (l)
    {
        for (int i = 0; i < numTracks; ++i)
        {
            zeroRequest[i].store (0);
            zeroDone[i].store (false);
            for (auto& o : tracks[i].open)
                o = -1;
            publishBuffer (i);
        }
        xfadeFrames = std::max (16, (int) std::lround (crossfadeSeconds * sr));
    }

    //==============================================================================
    // the timeline

    bool BarCore::isEmpty() const noexcept
    {
        for (const auto& t : tracks)
            if (t.has || t.pass != Pass::none)
                return false;
        return true;
    }

    bool BarCore::anyPass() const noexcept
    {
        for (const auto& t : tracks)
            if (t.pass != Pass::none)
                return true;
        return false;
    }

    bool BarCore::setLength (long long frames, long long barFrames) noexcept
    {
        if (frames == length && barFrames == bar)
            return true;
        if (! isEmpty() || frames <= 0 || barFrames <= 0 || frames > store->maxFrames())
            return false;
        length = frames;
        bar = barFrames;
        if (pos >= length)
            pos = 0;
        xfadeLeft = 0;
        for (int i = 0; i < numTracks; ++i)
        {
            tracks[i].rh = (double) pos;
            published[i].audioGen.fetch_add (1, std::memory_order_release);
        }
        return true;
    }

    void BarCore::setLatency (long long inputFrames, long long outputFrames) noexcept
    {
        inputLatency = std::min (store->latencyCap(), std::max (0LL, inputFrames));
        outputLatency = std::max (0LL, outputFrames);
        writeLat = inputLatency + outputLatency;
    }

    long long BarCore::writeHead() const noexcept { return posMod (pos - writeLat, length); }

    long long BarCore::framesToNextBar (long long w) const noexcept
    {
        if (bar <= 0)
            return length;
        return bar - posMod (w, bar);
    }

    long long BarCore::framesToNextStart (const Track& t, long long w) const noexcept
    {
        if (t.loopStart && length > 0)
            return length - posMod (w, length);
        return framesToNextBar (w);
    }

    //==============================================================================
    // transport

    void BarCore::start (long long from) noexcept
    {
        if (length <= 0)
            return;
        pos = posMod (from, length);
        running = true;
        xfadeLeft = 0;
        for (auto& t : tracks)
            t.rh = (double) pos;
    }

    void BarCore::stop() noexcept
    {
        const long long w = writeHead();
        running = false;
        xfadeLeft = 0;
        for (int i = 0; i < numTracks; ++i)
        {
            auto& t = tracks[i];
            t.pendingRec = false;
            if (t.pass == Pass::waiting)
            {
                t.pass = Pass::none;
                t.mode = t.has ? Mode::play : Mode::idle;
            }
            else if (t.pass == Pass::writing)
            {
                endPass (i, w);          // the head no longer moves: the pass ends here
            }
        }
    }

    bool BarCore::locate (long long to) noexcept
    {
        if (length <= 0 || anyPass())
            return false;
        to = posMod (to, length);
        if (running)
        {
            xOldPos = pos;
            for (int i = 0; i < numTracks; ++i)
                xOldRh[i] = tracks[i].rh;
            xfadeLeft = xfadeFrames;
        }
        pos = to;
        for (auto& t : tracks)
            t.rh = (double) to;
        return true;
    }

    //==============================================================================
    // tracks

    void BarCore::pressRec (int i, bool thenDub) noexcept
    {
        if (i < 0 || i >= numTracks || length <= 0)
            return;
        auto& t = tracks[i];
        if (t.pass == Pass::waiting)
        {
            t.pass = Pass::none;                       // a second press before it started: cancelled
            t.mode = t.has ? Mode::play : Mode::idle;
            return;
        }
        if (t.pass == Pass::writing)
        {
            t.passLeft = std::min (t.passLeft, framesToNextStart (t, writeHead()));
            t.thenDub = false;
            t.endRequested = true;
            return;
        }
        if (t.dirty)
        {
            t.pendingRec = true;                       // its memory is being zeroed: a few ms
            t.pendingThenDub = thenDub;
            return;
        }
        if (! running)
        {
            const long long s = t.loopStart ? 0 : (bar > 0 ? (pos / bar) * bar : 0);
            start (s);
            beginPassAt (i, s, thenDub);
            return;
        }
        const long long w = writeHead();
        // the grid the pass may start on: every bar line, or (REC FROM LOOP START) the loop's start
        const long long period = t.loopStart ? length : bar;
        const long long since = period > 0 ? posMod (w, period) : 0;
        t.overdub = t.has;
        t.thenDub = thenDub && ! t.has;
        t.mode = t.has ? Mode::dub : Mode::rec;
        if (since <= lateTolerance)
        {
            // pressed on the bar line, or just after it: the pass is that bar line's (it writes
            // from here to the bar line one loop later; the frames passed keep what they had)
            beginWriting (i, w, length - since);
        }
        else
        {
            t.pass = Pass::waiting;
            t.passStart = posMod (w - since + period, length);
        }
    }

    void BarCore::beginPassAt (int i, long long barLine, bool thenDub) noexcept
    {
        if (i < 0 || i >= numTracks || length <= 0)
            return;
        auto& t = tracks[i];
        if (t.pass != Pass::none)
            return;
        if (t.dirty)
        {
            t.pendingRec = true;
            t.pendingThenDub = thenDub;
            return;
        }
        t.overdub = t.has;
        t.thenDub = thenDub && ! t.has;
        t.mode = t.has ? Mode::dub : Mode::rec;
        t.pass = Pass::waiting;
        t.passStart = posMod (barLine, length);
    }

    void BarCore::endPassAtBar (int i) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        t.pendingRec = false;
        if (t.pass == Pass::waiting)
        {
            t.pass = Pass::none;
            t.mode = t.has ? Mode::play : Mode::idle;
        }
        else if (t.pass == Pass::writing)
        {
            t.passLeft = std::min (t.passLeft, framesToNextStart (t, writeHead()));
            t.thenDub = false;
            t.endRequested = true;
        }
    }

    void BarCore::undo (int i) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        if (! t.undoValid || t.pass != Pass::none)
            return;
        std::swap (t.L, t.undoL);
        std::swap (t.R, t.undoR);
        publishBuffer (i);
        // the notes of the undone overdub hide (redo: they come back)
        if (lanes != nullptr && t.layers >= 2)
        {
            auto& lane = lanes[i];
            const int h = lane.hiddenLayer.load (std::memory_order_relaxed);
            lane.hiddenLayer.store (h >= 0 ? -1 : t.layers - 1, std::memory_order_release);
        }
    }

    void BarCore::dropAudio (int i) noexcept
    {
        if (i >= 0 && i < numTracks)
            resetTrack (i, true, true);
    }

    bool BarCore::loadLoop (int i, const float* l, const float* r) noexcept
    {
        if (i < 0 || i >= numTracks || l == nullptr || r == nullptr || length <= 0 || length > store->maxFrames() || running)
            return false;
        auto& t = tracks[i];
        if (t.has || t.pass != Pass::none || t.pendingRec || t.dirty || zeroRequest[i].load (std::memory_order_acquire) > 0)
            return false;
        std::memcpy (store->main[i][0], l, (std::size_t) length * sizeof (float));
        std::memcpy (store->main[i][1], r, (std::size_t) length * sizeof (float));
        t.L = store->main[i][0];
        t.R = store->main[i][1];
        t.mainUsed = std::max (t.mainUsed, length);
        t.has = true;
        t.undoValid = false;
        t.undoBuilding = false;
        if (t.undoL == nullptr)
        {
            t.undoL = store->undo[i][0];
            t.undoR = store->undo[i][1];
        }
        t.layers = 1;                      // the project's notes are layer 0: an overdub's get their own
        t.layer = 0;
        t.layerStart[0] = 0;
        t.mode = Mode::play;
        t.rh = (double) pos;
        publishBuffer (i);
        return true;
    }

    void BarCore::resetTrack (int i, bool zero, bool keepLane) noexcept
    {
        auto& t = tracks[i];
        const long long used = std::min (store->capacity(), t.mainUsed);
        const double feedbackKeep = t.feedback, rhKeep = t.rh;
        const bool rev = t.reverse, half = t.half, mute = t.mute, wasDirty = t.dirty;
        unsigned char heldKeep[128];
        std::memcpy (heldKeep, t.held, sizeof (heldKeep));
        t = Track();
        t.feedback = feedbackKeep;
        t.rh = rhKeep;
        t.reverse = rev;
        t.half = half;
        t.mute = mute;
        t.dirty = wasDirty;
        std::memcpy (t.held, heldKeep, sizeof (heldKeep));
        for (auto& o : t.open)
            o = -1;
        published[i].passActive.store (false, std::memory_order_release);
        if (lanes != nullptr && ! keepLane)
        {
            auto& lane = lanes[i];
            lane.count.store (0, std::memory_order_release);
            lane.hiddenLayer.store (-1, std::memory_order_release);
            lane.dropped.store (0, std::memory_order_relaxed);
            lane.generation.fetch_add (1, std::memory_order_release);
        }
        publishBuffer (i);
        if (! zero || used <= 0)
            return;
        if (deferZero)
        {
            t.dirty = true;
            const long long before = zeroRequest[i].load (std::memory_order_acquire);
            zeroRequest[i].store (std::max (before, used), std::memory_order_release);
        }
        else
        {
            std::memset (store->main[i][0], 0, (std::size_t) used * sizeof (float));
            std::memset (store->main[i][1], 0, (std::size_t) used * sizeof (float));
        }
    }

    void BarCore::clear (int i) noexcept
    {
        if (i >= 0 && i < numTracks)
            resetTrack (i, true);
    }

    void BarCore::clearAll() noexcept
    {
        for (int i = 0; i < numTracks; ++i)
            clear (i);
    }

    void BarCore::setFeedback (int i, double fb) noexcept
    {
        if (i >= 0 && i < numTracks)
            tracks[i].feedback = std::min (1.0, std::max (0.0, fb));
    }

    void BarCore::setMute (int i, bool m) noexcept
    {
        if (i >= 0 && i < numTracks)
            tracks[i].mute = m;
    }

    void BarCore::setHalf (int i, bool h) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        if (h != t.half)
        {
            t.half = h;
            t.rh = (double) pos;
        }
    }

    void BarCore::setReverse (int i, bool r) noexcept
    {
        if (i >= 0 && i < numTracks)
            tracks[i].reverse = r;
    }

    void BarCore::adoptStorage (Storage& s) noexcept
    {
        store = &s;
        for (int i = 0; i < numTracks; ++i)
        {
            tracks[i].mainUsed = 0;
            resetTrack (i, false);
            tracks[i].dirty = false;                   // a new storage is zeroed
            tracks[i].rh = 0.0;
            zeroRequest[i].store (0);
            zeroDone[i].store (false);
        }
        inputLatency = std::min (inputLatency, store->latencyCap());
        writeLat = inputLatency + outputLatency;
        length = 0;
        bar = 0;
        pos = 0;
        running = false;
        xfadeLeft = 0;
    }

    //==============================================================================
    // internals

    void BarCore::publishBuffer (int i) noexcept
    {
        published[i].L.store (tracks[i].L, std::memory_order_release);
        published[i].R.store (tracks[i].R, std::memory_order_release);
        published[i].audioGen.fetch_add (1, std::memory_order_release);
    }

    void BarCore::newLayer (int i) noexcept
    {
        auto& t = tracks[i];
        if (lanes == nullptr)
            return;
        auto& lane = lanes[i];
        const int hidden = lane.hiddenLayer.load (std::memory_order_relaxed);
        if (hidden >= 0 && hidden == t.layers - 1)
        {
            // the undone overdub is gone for good (as its audio): its notes too, its index reused
            lane.count.store (t.layerStart[hidden], std::memory_order_release);
            lane.generation.fetch_add (1, std::memory_order_release);
            lane.hiddenLayer.store (-1, std::memory_order_release);
            t.layers = hidden;
        }
        if (t.layers <= maxLayers)
        {
            t.layer = t.layers;
            t.layerStart[t.layer] = lane.count.load (std::memory_order_relaxed);
            ++t.layers;
        }
        else
        {
            t.layer = maxLayers;                       // past 255 passes, the last layer takes them all
        }
    }

    void BarCore::addEntry (int i, long long start, int key, int vel, int kind, std::int32_t len) noexcept
    {
        auto& t = tracks[i];
        if (lanes == nullptr)
            return;
        auto& lane = lanes[i];
        const int c = lane.count.load (std::memory_order_relaxed);
        if (c >= MidiLane::capacity)
        {
            lane.dropped.fetch_add (1, std::memory_order_relaxed);
            if (kind == MidiLane::note)
                t.open[key & 127] = -1;
            return;
        }
        lane.entries[c].word.store (MidiLane::pack (start, key, vel, std::max (0, t.layer), kind), std::memory_order_relaxed);
        lane.entries[c].length.store (len, std::memory_order_relaxed);
        lane.count.store (c + 1, std::memory_order_release);
        if (kind == MidiLane::note)
            t.open[key & 127] = c;
    }

    void BarCore::closeOpenNotes (int i, long long endPos) noexcept
    {
        auto& t = tracks[i];
        if (lanes == nullptr)
            return;
        auto& lane = lanes[i];
        for (auto& o : t.open)
        {
            if (o < 0)
                continue;
            const long long start = MidiLane::startOf (lane.entries[o].word.load (std::memory_order_relaxed));
            long long len = posMod (endPos - start, length);
            if (len == 0)
                len = length;
            lane.entries[o].length.store ((std::int32_t) std::min (len, 0x7fffffffLL), std::memory_order_release);
            o = -1;
        }
    }

    void BarCore::liveEvent (const LiveEvent& e, long long w, bool canWrite) noexcept
    {
        const int i = e.track;
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        const bool writing = canWrite && t.pass == Pass::writing;
        if (e.kind == MidiLane::note)
        {
            const int key = std::max (0, std::min (127, e.key));
            if (e.value > 0)
            {
                t.held[key] = (unsigned char) std::min (127, e.value);
                if (! writing)
                    return;
                if (t.open[key] >= 0 && lanes != nullptr)
                {
                    // re-struck while held: the previous one ends here
                    auto& en = lanes[i].entries[t.open[key]];
                    long long len = posMod (w - MidiLane::startOf (en.word.load (std::memory_order_relaxed)), length);
                    en.length.store ((std::int32_t) std::max (1LL, len), std::memory_order_release);
                    t.open[key] = -1;
                }
                addEntry (i, w, key, t.held[key], MidiLane::note, -1);
            }
            else
            {
                t.held[key] = 0;
                if (t.open[key] >= 0 && lanes != nullptr)
                {
                    auto& en = lanes[i].entries[t.open[key]];
                    long long len = posMod (w - MidiLane::startOf (en.word.load (std::memory_order_relaxed)), length);
                    en.length.store ((std::int32_t) std::max (1LL, len), std::memory_order_release);
                    t.open[key] = -1;
                }
            }
        }
        else if (e.kind == MidiLane::sustain)
        {
            if (writing)
                addEntry (i, w, 64, std::max (0, std::min (127, e.value)), MidiLane::sustain, 0);
        }
        else
        {
            // every note off (a hard stop of the rack): the held notes end here
            if (writing)
                closeOpenNotes (i, w);
            for (auto& o : t.open)
                o = -1;
            std::memset (t.held, 0, sizeof (t.held));
        }
    }

    void BarCore::beginWriting (int i, long long w, long long left) noexcept
    {
        auto& t = tracks[i];
        if (! t.overdub)
        {
            // a take: the main buffer is zero (the track is empty and clean)
            t.L = store->main[i][0];
            t.R = store->main[i][1];
            t.mainUsed = std::max (t.mainUsed, length);
            t.has = true;
            t.undoValid = false;
            t.undoBuilding = false;
            if (t.undoL == nullptr)
            {
                t.undoL = store->undo[i][0];
                t.undoR = store->undo[i][1];
            }
            t.layers = 0;
            t.mode = Mode::rec;
            publishBuffer (i);
        }
        else
        {
            startUndo (t, w);
            t.mode = Mode::dub;
        }
        newLayer (i);
        t.pass = Pass::writing;
        t.endRequested = false;
        t.passStart = w;
        t.passLeft = std::max (1LL, left);
        t.written = 0;
        passWrittenNow[i] = 0;
        auto& pub = published[i];
        pub.passStart.store (w, std::memory_order_relaxed);
        pub.passWritten.store (0, std::memory_order_relaxed);
        pub.passActive.store (true, std::memory_order_relaxed);
        pub.passGen.fetch_add (1, std::memory_order_release);
        // keys already held when the pass begins: their notes start here
        for (int key = 0; key < 128; ++key)
            if (t.held[key] > 0 && t.open[key] < 0)
                addEntry (i, w, key, t.held[key], MidiLane::note, -1);
    }

    void BarCore::endPass (int i, long long endPos) noexcept
    {
        auto& t = tracks[i];
        closeOpenNotes (i, endPos);
        t.pass = Pass::none;
        t.mode = t.has ? Mode::play : Mode::idle;
        t.thenDub = false;
        published[i].passWritten.store (passWrittenNow[i], std::memory_order_release);
        published[i].passActive.store (false, std::memory_order_release);
    }

    void BarCore::startUndo (Track& t, long long start) noexcept
    {
        if (t.undoL == nullptr)
        {
            const int i = (int) (&t - tracks);
            t.undoL = store->undo[i][0];
            t.undoR = store->undo[i][1];
        }
        t.undoValid = false;
        t.undoBuilding = true;
        t.undoStart = start;
        t.undoFilled = 0;
        t.written = 0;
    }

    /** As LooperCore::fillUndo: the frames the recorder has not saved, backwards from the end
     *  of the pass, a bounded slice per block, until the two meet. */
    void BarCore::fillUndo (Track& t) noexcept
    {
        const long long len = length;
        const long long left = len - t.written - t.undoFilled;
        if (left > 0)
        {
            const long long n = std::min (left, undoFill);
            const long long end = t.undoStart + len - t.undoFilled;
            long long start = end - n;
            while (start < end)
            {
                const long long a = start % len, m = std::min (end - start, len - a);
                std::memcpy (t.undoL + a, t.L + a, (std::size_t) m * sizeof (float));
                std::memcpy (t.undoR + a, t.R + a, (std::size_t) m * sizeof (float));
                start += m;
            }
            t.undoFilled += n;
        }
        // during the pass the recorder saves its frames; the layer is complete once both meet
        if (t.written + t.undoFilled >= len)
        {
            t.undoBuilding = false;
            t.undoValid = true;
        }
    }

    void BarCore::applyPending() noexcept
    {
        for (int i = 0; i < numTracks; ++i)
        {
            auto& t = tracks[i];
            if (t.dirty && zeroDone[i].exchange (false, std::memory_order_acq_rel))
                t.dirty = false;
            if (t.pendingRec && ! t.dirty)
            {
                t.pendingRec = false;
                if (running)
                    pressRec (i, t.pendingThenDub);
            }
        }
    }

    //==============================================================================
    // audio

    void BarCore::process (const float* const* inL, const float* const* inR, float* const* outL, float* const* outR, int n,
                           const LiveEvent* events, int numEvents) noexcept
    {
        if (n <= 0)
            return;
        applyPending();
        for (int i = 0; i < numTracks; ++i)
        {
            std::memset (outL[i], 0, (std::size_t) n * sizeof (float));
            std::memset (outR[i], 0, (std::size_t) n * sizeof (float));
            sq[i] = 0.0;
        }
        const long long len = length;
        int ei = 0;

        const auto sampleAt = [len] (const Track& t, long long p, double rh, double& l, double& r) noexcept
        {
            if (t.half)
            {
                if (! (rh >= 0.0 && rh < (double) len))
                    rh = (double) p;
                const long long a = (long long) rh, b = (a + 1) % len;
                const double f = rh - (double) a;
                l = (double) t.L[a] + ((double) t.L[b] - (double) t.L[a]) * f;
                r = (double) t.R[a] + ((double) t.R[b] - (double) t.R[a]) * f;
            }
            else
            {
                const long long q = t.reverse ? len - 1 - p : p;
                l = t.L[q];
                r = t.R[q];
            }
        };

        for (int s = 0; s < n; ++s)
        {
            const long long w = len > 0 ? writeHead() : 0;
            while (ei < numEvents && events[ei].offset <= s)
                liveEvent (events[ei++], w, running && len > 0);
            if (len <= 0)
                continue;

            // ---- write: the passes (only while the head moves)
            if (running)
            {
                for (int i = 0; i < numTracks; ++i)
                {
                    auto& t = tracks[i];
                    if (t.pass == Pass::waiting && w == t.passStart)
                        beginWriting (i, w, len);
                    if (t.pass != Pass::writing)
                        continue;
                    const float li = inL[i][s], ri = inR[i][s];
                    if (t.overdub)
                    {
                        if (t.undoBuilding)
                        {
                            t.undoL[w] = t.L[w];
                            t.undoR[w] = t.R[w];
                        }
                        t.L[w] = (float) ((double) t.L[w] * t.feedback + (double) li);
                        t.R[w] = (float) ((double) t.R[w] * t.feedback + (double) ri);
                    }
                    else
                    {
                        t.L[w] = li;
                        t.R[w] = ri;
                    }
                    ++t.written;
                    ++passWrittenNow[i];
                    if (--t.passLeft <= 0)
                    {
                        const long long endPos = (w + 1) % len;
                        if (! t.endRequested && (t.overdub || t.thenDub))
                        {
                            // REC > DUB after a take, or an overdub going on: a new pass from the
                            // next frame (a new undo layer, a new note layer)
                            closeOpenNotes (i, endPos);
                            published[i].passWritten.store (passWrittenNow[i], std::memory_order_release);
                            t.overdub = true;
                            t.thenDub = false;
                            beginWriting (i, endPos, len);
                        }
                        else
                        {
                            endPass (i, endPos);
                        }
                    }
                }
            }

            // ---- read (a jump crossfades from the old position)
            if (running)
            {
                const double g = xfadeLeft > 0 ? (double) xfadeLeft / (double) xfadeFrames : 0.0;
                for (int i = 0; i < numTracks; ++i)
                {
                    auto& t = tracks[i];
                    if (! t.has || t.mute)
                        continue;
                    double ol, orr;
                    sampleAt (t, pos, t.rh, ol, orr);
                    if (xfadeLeft > 0)
                    {
                        double xl, xr;
                        sampleAt (t, xOldPos, xOldRh[i], xl, xr);
                        ol = ol * (1.0 - g) + xl * g;
                        orr = orr * (1.0 - g) + xr * g;
                    }
                    outL[i][s] = (float) ol;
                    outR[i][s] = (float) orr;
                    sq[i] += ol * ol + orr * orr;
                }
                for (auto& t : tracks)
                    if (t.half)
                    {
                        if (! (t.rh >= 0.0 && t.rh < (double) len))
                            t.rh = (double) pos;
                        t.rh += t.reverse ? -0.5 : 0.5;
                        if (t.rh >= (double) len) t.rh -= (double) len;
                        else if (t.rh < 0.0) t.rh += (double) len;
                    }
                if (xfadeLeft > 0)
                {
                    xOldPos = (xOldPos + 1) % len;
                    for (int i = 0; i < numTracks; ++i)
                        if (tracks[i].half)
                        {
                            double& r = xOldRh[i];
                            if (! (r >= 0.0 && r < (double) len))
                                r = (double) xOldPos;
                            r += tracks[i].reverse ? -0.5 : 0.5;
                            if (r >= (double) len) r -= (double) len;
                            else if (r < 0.0) r += (double) len;
                        }
                    --xfadeLeft;
                }
                if (++pos >= len)
                    pos = 0;
            }
        }
        // events at the end of the span (none expected)
        const long long wEnd = len > 0 ? writeHead() : 0;
        while (ei < numEvents)
            liveEvent (events[ei++], wEnd, running && len > 0);

        for (int i = 0; i < numTracks; ++i)
        {
            auto& t = tracks[i];
            if (t.undoBuilding && len > 0)
                fillUndo (t);
            t.rms = (float) std::sqrt (sq[i] / (2.0 * n));
            if (t.pass == Pass::writing)
                published[i].passWritten.store (passWrittenNow[i], std::memory_order_release);
        }
    }
}
