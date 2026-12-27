#include "LooperCore.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace jamrack::looper
{
    namespace
    {
        /** JavaScript's Math.round for the values used here (half up). */
        long long jsRound (double x) noexcept { return (long long) std::floor (x + 0.5); }
        long long posMod (long long a, long long m) noexcept { return ((a % m) + m) % m; }
    }

    //==============================================================================
    Storage::Storage (long long maxFramesIn, long long latencyCapIn)
        : maxF (std::max (1LL, maxFramesIn)), latCap (std::max (0LL, latencyCapIn))
    {
        const std::size_t mainFrames = (std::size_t) (maxF + latCap), undoFrames = (std::size_t) maxF;
        total = (std::size_t) numTracks * 2 * (mainFrames + undoFrames);
        mem.reset (new float[total]());          // value-initialised: zeroed, every page touched here
        float* p = mem.get();
        for (int t = 0; t < numTracks; ++t)
            for (int ch = 0; ch < 2; ++ch)
            {
                main[t][ch] = p;
                p += mainFrames;
                undo[t][ch] = p;
                p += undoFrames;
            }
    }

    //==============================================================================
    LooperCore::LooperCore (double sampleRate, double maxSeconds, double latencyCapSeconds)
        : sr (sampleRate > 0 ? sampleRate : 48000.0)
    {
        owned = std::make_unique<Storage> (jsRound (std::max (minLoopSeconds, maxSeconds) * sr),
                                           jsRound (std::max (0.0, latencyCapSeconds) * sr));
        store = owned.get();
        init();
    }

    LooperCore::LooperCore (double sampleRate, Storage& s)
        : sr (sampleRate > 0 ? sampleRate : 48000.0), store (&s)
    {
        init();
    }

    void LooperCore::init()
    {
        for (int i = 0; i < numTracks; ++i)
        {
            zeroRequest[i].store (0);
            zeroDone[i].store (false);
        }
        maxFrames = store->maxFrames();
    }

    //==============================================================================
    // commands

    void LooperCore::setMaxSeconds (double sec) noexcept
    {
        maxFrames = std::min (store->maxFrames(), jsRound (std::max (minLoopSeconds, sec) * sr));
    }

    void LooperCore::setLatency (long long inputFrames, long long outputFrames) noexcept
    {
        inputLatency = std::min (store->latencyCap(), std::max (0LL, inputFrames));
        outputLatency = std::max (0LL, outputFrames);
        writeLat = inputLatency + outputLatency;
    }

    void LooperCore::setSnap (long long frames) noexcept { snap = std::max (0LL, frames); }

    void LooperCore::setFeedback (int i, double fb) noexcept
    {
        if (i >= 0 && i < numTracks)
            tracks[i].feedback = std::min (1.0, std::max (0.0, fb));
    }

    void LooperCore::setMute (int i, bool m) noexcept
    {
        if (i >= 0 && i < numTracks)
            tracks[i].mute = m;
    }

    void LooperCore::setHalf (int i, bool h) noexcept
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

    void LooperCore::setReverse (int i, bool r) noexcept
    {
        if (i >= 0 && i < numTracks)
            tracks[i].reverse = r;
    }

    void LooperCore::setPaused (int i, bool p) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        if (p == t.paused)
            return;
        t.paused = p;
        // pausing ends a recording / overdub pass: the track keeps what it has
        if (t.paused && (t.mode == Mode::rec || t.mode == Mode::dub))
        {
            endPassTo (t, Mode::play);
            emitTrack (i);
        }
        Event e;
        e.type = Event::Type::pause;
        e.track = i;
        e.paused = t.paused;
        emit (e);
    }

    void LooperCore::toggle (int i) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        if (length == 0)
        {
            if (firstTrack == i) { requestClose(); return; }
            if (firstTrack >= 0) return;                       // one first loop at a time
            if (t.dirty) { t.pendingToggle = true; return; }   // its memory is being zeroed
            startFirst (i);
            return;
        }
        if (! running) { running = true; pos = 0; }
        if (t.mode == Mode::rec || t.mode == Mode::dub)
        {
            endPassTo (t, Mode::play);
        }
        else if (t.has)
        {
            startDub (t);
        }
        else
        {
            if (t.dirty) { t.pendingToggle = true; return; }
            startRec (t);
        }
        emitTrack (i);
    }

    void LooperCore::play() noexcept
    {
        if (length == 0)
            return;
        pos = 0;
        running = true;
        for (auto& t : tracks)
            t.rh = 0.0;
        Event e;
        e.type = Event::Type::transport;
        e.running = true;
        emit (e);
    }

    void LooperCore::stop() noexcept
    {
        // Stopped first: a first loop that closes now (or once its last frames arrive)
        // must land in PLAY, not start an overdub on a frozen head.
        running = false;
        // a REC waiting for its track's memory must not restart the transport afterwards
        for (auto& t : tracks)
            t.pendingToggle = false;
        if (firstTrack >= 0)
            requestClose();
        for (int i = 0; i < numTracks; ++i)
        {
            auto& t = tracks[i];
            // the head no longer moves, so the latency tail has nowhere to go
            if (t.mode == Mode::rec || t.mode == Mode::dub)
            {
                dropPass (t);
                emitTrack (i);
            }
        }
        Event e;
        e.type = Event::Type::transport;
        e.running = false;
        emit (e);
    }

    void LooperCore::resetTrack (int i, bool zero) noexcept
    {
        auto& t = tracks[i];
        const long long used = std::min (store->capacity(), std::max (t.stored, t.mainUsed));
        const double feedbackKeep = t.feedback, rhKeep = t.rh;
        const bool rev = t.reverse, half = t.half, mute = t.mute, paused = t.paused;
        const bool wasDirty = t.dirty;
        t = Track();
        // the web's clear() keeps the track's settings (reverse, half, feedback, mute, pause, read head)
        t.feedback = feedbackKeep;
        t.rh = rhKeep;
        t.reverse = rev;
        t.half = half;
        t.mute = mute;
        t.paused = paused;
        t.dirty = wasDirty;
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

    void LooperCore::clear (int i) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        if (firstTrack == i) { firstTrack = -1; pendingLength = 0; closeToPlay = false; }
        resetTrack (i, true);
        bool any = false;
        for (const auto& x : tracks)
            any = any || x.has;
        if (! any && firstTrack < 0)
        {
            length = 0;
            pos = 0;
            running = false;
            Event e;
            e.type = Event::Type::length;
            e.length = 0;
            emit (e);
        }
        emitTrack (i);
    }

    void LooperCore::clearAll() noexcept
    {
        for (int i = 0; i < numTracks; ++i)
            clear (i);
    }

    void LooperCore::undo (int i) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        if (! t.undoValid)
            return;
        std::swap (t.L, t.undoL);
        std::swap (t.R, t.undoR);
        emitTrack (i);
    }

    void LooperCore::endPass (int i) noexcept
    {
        if (i < 0 || i >= numTracks)
            return;
        auto& t = tracks[i];
        t.pendingToggle = false;
        if (firstTrack == i)
        {
            closeToPlay = true;
            // already closing (its last input-latency frames on the way): keep that length
            if (pendingLength == 0)
                requestClose();
            return;
        }
        if (t.mode == Mode::rec || t.mode == Mode::dub)
        {
            endPassTo (t, Mode::play);
            emitTrack (i);
        }
    }

    void LooperCore::adoptStorage (Storage& s) noexcept
    {
        store = &s;
        for (int i = 0; i < numTracks; ++i)
        {
            resetTrack (i, false);
            tracks[i].dirty = false;                 // a new storage is zeroed
            tracks[i].rh = 0.0;
            zeroRequest[i].store (0);
            zeroDone[i].store (false);
        }
        maxFrames = store->maxFrames();
        inputLatency = std::min (inputLatency, store->latencyCap());
        writeLat = inputLatency + outputLatency;
        length = 0;
        pos = 0;
        running = false;
        firstTrack = -1;
        pendingLength = 0;
        closeToPlay = false;
        Event e;
        e.type = Event::Type::length;
        e.length = 0;
        emit (e);
        for (int i = 0; i < numTracks; ++i)
            emitTrack (i);
    }

    //==============================================================================
    // internals

    void LooperCore::emit (const Event& e) noexcept
    {
        if (eventCount < maxEvents)
            events[eventCount++] = e;
    }

    void LooperCore::emitTrack (int i) noexcept
    {
        const auto& t = tracks[i];
        Event e;
        e.type = Event::Type::track;
        e.track = i;
        e.mode = t.mode;
        e.has = t.has;
        e.undo = t.undoValid;
        emit (e);
    }

    long long LooperCore::writeHead() const noexcept
    {
        // a double modulo: the latency may exceed a very short loop
        return posMod (pos - writeLat, length);
    }

    void LooperCore::startFirst (int i) noexcept
    {
        auto& t = tracks[i];
        // what gets stored is capped by MAX LENGTH + the input latency (the web's allocation)
        t.storeCap = std::min (store->capacity(), maxFrames + inputLatency);
        t.storeL = store->main[i][0];
        t.storeR = store->main[i][1];
        t.stored = 0;
        t.mode = Mode::rec;
        t.writing = Writing::over;
        t.written = 0;
        t.tail = 0;
        firstTrack = i;
        pendingLength = 0;
        closeToPlay = false;
        running = true;
        pos = 0;
        emitTrack (i);
        Event e;
        e.type = Event::Type::transport;
        e.running = true;
        emit (e);
    }

    /** The first loop's closing press: decide the length, close when possible. */
    void LooperCore::requestClose() noexcept
    {
        const auto& t = tracks[firstTrack];
        // press-to-press is the length the player meant, whatever the latency
        long long len = std::max (jsRound (minLoopSeconds * sr), t.stored);
        if (snap > 0)
            len = std::max (snap, jsRound ((double) len / (double) snap) * snap);
        len = std::min (len, maxFrames);
        pendingLength = len;
        tryCloseFirst();
    }

    void LooperCore::tryCloseFirst() noexcept
    {
        const int i = firstTrack;
        if (i < 0 || pendingLength == 0)
            return;
        auto& t = tracks[i];
        const long long lat = inputLatency;
        if (t.stored < lat + pendingLength)
            return;                                       // not enough arrived yet
        const long long len = pendingLength;
        // the loop is a view on the storage: nothing to copy at close
        t.L = t.storeL + lat;
        t.R = t.storeR + lat;
        // what was played past the end (under a beat) belongs to the start of the second cycle
        const long long extra = t.stored - lat - len;
        for (long long j = 0; j < extra; ++j)
        {
            const long long d = j % len;
            t.L[d] = (float) ((double) t.L[d] + (double) t.storeL[lat + len + j]);
            t.R[d] = (float) ((double) t.R[d] + (double) t.storeR[lat + len + j]);
        }
        t.mainUsed = std::max (t.mainUsed, t.stored);
        t.storeL = t.storeR = nullptr;
        t.stored = 0;
        t.storeCap = 0;
        t.has = true;
        allocUndo (t);
        length = len;
        pos = extra % len;
        firstTrack = -1;
        pendingLength = 0;
        if (running && ! closeToPlay)
        {
            t.mode = Mode::dub;
            t.writing = Writing::dub;
            t.written = 0;
            t.tail = 0;
            startUndo (t, writeHead());
        }
        else
        {
            // STOP closed it (the loop exists, nothing moves until PLAY), or the app's endPass
            t.mode = Mode::play;
            t.writing = Writing::none;
            t.written = 0;
            t.tail = 0;
        }
        closeToPlay = false;
        Event e;
        e.type = Event::Type::length;
        e.length = len;
        emit (e);
        emitTrack (i);
    }

    void LooperCore::startRec (Track& t) noexcept
    {
        const int i = (int) (&t - tracks);
        // the main buffer is zero (the track is empty and clean): the web's new Float32Array
        t.L = store->main[i][0];
        t.R = store->main[i][1];
        t.mainUsed = std::max (t.mainUsed, length);
        t.rh = (double) pos;
        t.has = true;
        t.undoValid = false;
        t.undoBuilding = false;
        t.mode = Mode::rec;
        t.writing = Writing::over;
        t.written = 0;
        t.tail = 0;
        allocUndo (t);
    }

    /** The undo layer: the track's undo buffer (sized for MAX LENGTH, never allocated here). */
    void LooperCore::allocUndo (Track& t) noexcept
    {
        if (t.undoL == nullptr)
        {
            const int i = (int) (&t - tracks);
            t.undoL = store->undo[i][0];
            t.undoR = store->undo[i][1];
        }
    }

    void LooperCore::startDub (Track& t) noexcept
    {
        t.mode = Mode::dub;
        t.writing = Writing::dub;
        t.written = 0;
        t.tail = 0;
        startUndo (t, writeHead());
    }

    /**
     * Begins the undo layer of a pass whose first write lands at `start`: the recorder
     * saves each frame just before overwriting it (forward from start), and fillUndo()
     * copies the untouched frames backwards from the end of the pass, a bounded slice
     * per block. The two meet, and only then is the layer valid.
     */
    void LooperCore::startUndo (Track& t, long long start) noexcept
    {
        allocUndo (t);
        t.undoValid = false;
        t.undoBuilding = true;
        t.undoStart = start;
        t.undoFilled = 0;
    }

    void LooperCore::fillUndo (Track& t, int i) noexcept
    {
        const long long len = length;
        const long long left = len - t.written - t.undoFilled;   // neither saved by the recorder nor filled yet
        if (left > 0)
        {
            const long long n = std::min (left, undoFill);
            // the slice just below the filled region, in unwrapped loop coordinates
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
        if (t.written + t.undoFilled >= len)
        {
            t.undoBuilding = false;
            t.undoValid = true;
            emitTrack (i);
        }
    }

    /** Ends a rec / dub pass; the recorder keeps writing for the latency tail. */
    void LooperCore::endPassTo (Track& t, Mode mode) noexcept
    {
        t.mode = mode;
        t.tail = writeLat;
        if (t.tail == 0)
            t.writing = Writing::none;
    }

    /** Ends a pass at once, tail included (the transport stopped). */
    void LooperCore::dropPass (Track& t) noexcept
    {
        t.mode = Mode::play;
        t.writing = Writing::none;
        t.tail = 0;
    }

    void LooperCore::applyPendingToggles() noexcept
    {
        for (int i = 0; i < numTracks; ++i)
        {
            auto& t = tracks[i];
            if (t.dirty && zeroDone[i].exchange (false, std::memory_order_acq_rel))
                t.dirty = false;
            if (t.pendingToggle && ! t.dirty)
            {
                t.pendingToggle = false;
                toggle (i);
            }
        }
    }

    //==============================================================================
    // audio

    void LooperCore::process (const float* inL, const float* inR, float* const* outL, float* const* outR, int n) noexcept
    {
        const float* l[numTracks];
        const float* r[numTracks];
        for (int i = 0; i < numTracks; ++i)
        {
            l[i] = inL;
            r[i] = inR;
        }
        process (l, r, outL, outR, n);
    }

    void LooperCore::process (const float* const* inL, const float* const* inR, float* const* outL, float* const* outR, int n) noexcept
    {
        if (n <= 0)
            return;
        applyPendingToggles();
        for (int i = 0; i < numTracks; ++i)
        {
            std::memset (outL[i], 0, (std::size_t) n * sizeof (float));
            std::memset (outR[i], 0, (std::size_t) n * sizeof (float));
            sq[i] = 0.0;
            inSq[i] = 0.0;
        }

        for (int s = 0; s < n; ++s)
        {
            for (int i = 0; i < numTracks; ++i)
            {
                const double a = inL[i][s], b = inR[i][s];
                inSq[i] += a * a + b * b;
            }

            // ---- first loop: just store what comes in
            if (firstTrack >= 0)
            {
                auto& t = tracks[firstTrack];
                if (t.stored < t.storeCap && t.stored < maxFrames + inputLatency)
                {
                    t.storeL[t.stored] = inL[firstTrack][s];
                    t.storeR[t.stored] = inR[firstTrack][s];
                    ++t.stored;
                }
                else if (pendingLength == 0)
                {
                    pendingLength = std::min (maxFrames, t.stored - inputLatency);
                }
                if (pendingLength != 0)
                    tryCloseFirst();
                // nothing plays until the loop exists (other tracks cannot have audio)
                continue;
            }
            if (length == 0)
                continue;

            const long long len = length, p = pos;
            const long long w = writeHead();
            for (int i = 0; i < numTracks; ++i)
            {
                auto& t = tracks[i];
                if (! t.has)
                    continue;
                // write: only while the head moves (stopped, every sample would land on one frame)
                if (running && t.writing != Writing::none)
                {
                    const float li = inL[i][s], ri = inR[i][s];
                    if (t.writing == Writing::dub)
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
                    if (t.tail > 0 && --t.tail == 0)
                    {
                        t.writing = Writing::none;
                    }
                    else if (t.mode == Mode::rec && t.written >= len)
                    {
                        t.mode = Mode::dub;
                        t.writing = Writing::dub;
                        t.written = 0;
                        startUndo (t, (w + 1) % len);
                        emitTrack (i);
                    }
                }
                // read
                if (! running || t.mute || t.paused)
                    continue;
                double ol, orr;
                if (t.half)
                {
                    // a read head left over from an older (longer) loop: back on the play head
                    // (the web keeps it across clear() too; it would read past this loop)
                    if (! (t.rh >= 0.0 && t.rh < (double) len))
                        t.rh = (double) p;
                    const long long a = (long long) t.rh, b = (a + 1) % len;
                    const double f = t.rh - (double) a;
                    ol = (double) t.L[a] + ((double) t.L[b] - (double) t.L[a]) * f;
                    orr = (double) t.R[a] + ((double) t.R[b] - (double) t.R[a]) * f;
                    t.rh += t.reverse ? -0.5 : 0.5;
                    if (t.rh >= (double) len) t.rh -= (double) len;
                    else if (t.rh < 0.0) t.rh += (double) len;
                }
                else
                {
                    const long long q = t.reverse ? len - 1 - p : p;
                    ol = t.L[q];
                    orr = t.R[q];
                }
                outL[i][s] = (float) ol;
                outR[i][s] = (float) orr;
                sq[i] += ol * ol + orr * orr;
            }
            if (running && ++pos >= len)
                pos = 0;
        }
        for (int i = 0; i < numTracks; ++i)
            if (tracks[i].undoBuilding)
                fillUndo (tracks[i], i);
        double maxIn = 0.0;
        for (int i = 0; i < numTracks; ++i)
        {
            tracks[i].rms = (float) std::sqrt (sq[i] / (2.0 * n));
            tracks[i].inRms = (float) std::sqrt (inSq[i] / (2.0 * n));
            maxIn = std::max (maxIn, (double) tracks[i].inRms);
        }
        inputRms = (float) maxIn;
    }
}
