// JamRack app (stage B): the LOOPER core, a C++ port of js/audio/looper/core.js
// (LooperCore, tested by test/looper-core.test.mjs; the same cases are ported to
// tests/looper_core_tests.cpp). Six synchronised loop tracks over one transport:
//
//   - the FIRST recording sets the loop length: press to start, press to close; with
//     a beat quantum (setSnap) the length snaps to whole beats (or bars) and what was
//     played past the snapped end wraps into the start of the loop
//   - every other track records exactly one loop length, in sync, from wherever the
//     play head is when it starts; after a full cycle it continues as an overdub
//   - toggle(i) cycles REC -> DUB -> PLAY -> DUB -> PLAY...; an overdub mixes the
//     input onto the loop, the old layer scaled by the track's feedback
//   - undo(i) swaps the audio with the copy taken before the last overdub pass
//   - half speed and reverse act on playback only; pause silences one track
//   - latency: the recorder writes inputLatency + outputLatency frames behind the
//     play head (the player plays along with what they hear), and keeps writing for
//     that long after a pass ends; the first loop is only shifted by the input latency
//
// Differences with the web, all about memory (the behaviour is the web's):
//   - ONE INPUT PER TRACK: process() takes six inputs (the app records each track's own
//     instrument, or the audio input); the web's single input = the same pointer six times
//     (the overload process (inL, inR, ...)).
//   - nothing is allocated after construction: the loop memory is a Storage (per track a
//     main buffer of maxFrames + latencyCap frames and an undo buffer of maxFrames, stereo
//     float), made and zeroed off the audio thread. The first loop is a view on its
//     track's main buffer (as the web's storage); a later track records into its main
//     buffer from 0; undo swaps the main and undo pointers (as the web swaps arrays).
//   - the web records a new track into a fresh (zeroed) array. Here a track's main buffer
//     is zero whenever the track is empty: clear() zeroes what the track touched, at once
//     (default, tests) or, with setDeferredZeroing (true) (the app), by the owner's
//     background thread (takeZeroRequest / zeroingDone): until then the track is "dirty"
//     and a toggle on it waits (it is applied at the first block after the zeroing,
//     a few milliseconds later).
//   - endPass (i) (the app's "arm another track"): ends a REC / DUB pass in PLAY, or
//     closes the first loop straight into PLAY with the transport running.
//
// Real time: process() and the commands are audio-thread code without allocation, lock
// or system call; the undo layer is built incrementally (UNDO_FILL frames per block) as
// in the web. Commands are called between process() calls.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace jamrack::looper
{
    constexpr int numTracks = 6;

    /** The loop memory of the six tracks, allocated and zeroed by its constructor (off the
     *  audio thread): main[t][ch] has `capacity` frames, undo[t][ch] has `maxFrames`. */
    class Storage
    {
    public:
        Storage (long long maxFrames, long long latencyCap);

        long long maxFrames() const noexcept { return maxF; }
        long long latencyCap() const noexcept { return latCap; }
        long long capacity() const noexcept { return maxF + latCap; }
        /** Bytes of loop memory (the whole allocation). */
        std::size_t bytes() const noexcept { return total * sizeof (float); }

        float* main[numTracks][2] = {};
        float* undo[numTracks][2] = {};

    private:
        long long maxF = 0, latCap = 0;
        std::size_t total = 0;
        std::unique_ptr<float[]> mem;
    };

    enum class Mode : int { idle = 0, rec = 1, dub = 2, play = 3 };
    enum class Writing : int { none = 0, over = 1, dub = 2 };

    /** A state change (the web's events): {t:'length'} {t:'track'} {t:'transport'} {t:'pause'}. */
    struct Event
    {
        enum class Type : int { length, track, transport, pause } type = Type::track;
        int track = -1;
        Mode mode = Mode::idle;
        bool has = false, undo = false, running = false, paused = false;
        long long length = 0;
    };

    class LooperCore
    {
    public:
        static constexpr double minLoopSeconds = 0.1;
        static constexpr long long undoFill = 1 << 14;     // frames of undo layer copied per block
        static constexpr int maxEvents = 256;

        /** Owns its storage: maxSeconds of loop per track plus latencyCapSeconds of input latency. */
        explicit LooperCore (double sampleRate, double maxSeconds = 300.0, double latencyCapSeconds = 0.5);
        /** Uses `storage` (kept alive by the owner; see adoptStorage). */
        LooperCore (double sampleRate, Storage& storage);

        // ---------------------------------------------------------------- commands
        void setMaxSeconds (double seconds) noexcept;            // capped by the storage
        void setLatency (long long inputFrames, long long outputFrames = 0) noexcept;
        void setSnap (long long frames) noexcept;

        void setFeedback (int i, double feedback) noexcept;
        void setMute (int i, bool mute) noexcept;
        void setHalf (int i, bool half) noexcept;
        void setReverse (int i, bool reverse) noexcept;
        void setPaused (int i, bool paused) noexcept;

        /** The track button: REC -> DUB -> PLAY -> DUB ... */
        void toggle (int i) noexcept;
        void play() noexcept;
        void stop() noexcept;
        void clear (int i) noexcept;
        void clearAll() noexcept;
        void undo (int i) noexcept;
        /** Ends track i's REC / DUB pass in PLAY (latency tail kept); the first loop closes
         *  into PLAY with the transport running. Nothing for a track in PLAY or idle. */
        void endPass (int i) noexcept;

        /** Every loop is dropped and the core uses `storage` (zeroed) from now on: the app's
         *  MAX LENGTH change or a new sample rate. Audio thread, between blocks. */
        void adoptStorage (Storage& storage) noexcept;

        // ---------------------------------------------------------------- memory
        void setDeferredZeroing (bool deferred) noexcept { deferZero = deferred; }
        /** Background thread: frames of track i's main buffer to zero (0 = nothing asked);
         *  the caller zeroes them, then calls zeroingDone (i). */
        long long takeZeroRequest (int i) noexcept { return zeroRequest[i].exchange (0, std::memory_order_acq_rel); }
        void zeroingDone (int i) noexcept { zeroDone[i].store (true, std::memory_order_release); }
        Storage& storage() noexcept { return *store; }

        // ---------------------------------------------------------------- audio
        /** One block of n frames: per track input (inL[i], inR[i]) and output (outL[i], outR[i],
         *  OVERWRITTEN). Events (commands' and the block's) accumulate until clearEvents():
         *  the caller reads them after the commands and after the block (as the worklet
         *  drains the web core's array). */
        void process (const float* const* inL, const float* const* inR, float* const* outL, float* const* outR, int n) noexcept;
        /** The web's single input: every track sees (inL, inR). */
        void process (const float* inL, const float* inR, float* const* outL, float* const* outR, int n) noexcept;

        int numEvents() const noexcept { return eventCount; }
        const Event& event (int k) const noexcept { return events[k]; }
        void clearEvents() noexcept { eventCount = 0; }

        // ---------------------------------------------------------------- state
        struct Track
        {
            Mode mode = Mode::idle;
            bool has = false;
            float* L = nullptr; float* R = nullptr;                  // the loop (length frames)
            float* storeL = nullptr; float* storeR = nullptr;        // first-loop storage
            long long storeCap = 0, stored = 0;
            float* undoL = nullptr; float* undoR = nullptr;
            bool undoValid = false, undoBuilding = false;
            long long undoStart = 0, undoFilled = 0;
            Writing writing = Writing::none;
            long long written = 0, tail = 0;
            bool reverse = false, half = false, mute = false, paused = false;
            double feedback = 1.0;
            double rh = 0.0;                                         // read head for half speed
            float rms = 0.0f, inRms = 0.0f;
            // memory bookkeeping (not in the web)
            long long mainUsed = 0;                                  // frames of the main buffer touched
            bool dirty = false;                                      // main buffer waiting to be zeroed
            bool pendingToggle = false;                              // a toggle that waits for the zeroing
        };

        const Track& track (int i) const noexcept { return tracks[i]; }
        long long length = 0;            // frames; 0 = no loop yet
        long long pos = 0;               // play head, 0..length-1
        bool running = false;
        long long inputLatency = 0, outputLatency = 0, writeLat = 0;
        long long snap = 0;
        long long pendingLength = 0;
        int firstTrack = -1;
        long long maxFrames = 0;
        float inputRms = 0.0f;
        double sampleRate() const noexcept { return sr; }

        /** The web's meter(): pos is the first loop's stored frames while it records. */
        long long meterPos() const noexcept { return firstTrack >= 0 ? tracks[firstTrack].stored : pos; }
        bool isDirty (int i) const noexcept { return tracks[i].dirty; }

    private:
        void init();
        void emit (const Event& e) noexcept;
        void emitTrack (int i) noexcept;
        long long writeHead() const noexcept;
        void startFirst (int i) noexcept;
        void requestClose() noexcept;
        void tryCloseFirst() noexcept;
        void startRec (Track& t) noexcept;
        void allocUndo (Track& t) noexcept;
        void startDub (Track& t) noexcept;
        void startUndo (Track& t, long long start) noexcept;
        void fillUndo (Track& t, int i) noexcept;
        void endPassTo (Track& t, Mode mode) noexcept;
        void dropPass (Track& t) noexcept;
        void resetTrack (int i, bool zero) noexcept;
        void applyPendingToggles() noexcept;

        double sr = 48000.0;
        std::unique_ptr<Storage> owned;
        Storage* store = nullptr;
        Track tracks[numTracks];
        bool closeToPlay = false;
        bool deferZero = false;
        std::atomic<long long> zeroRequest[numTracks];
        std::atomic<bool> zeroDone[numTracks];
        double sq[numTracks] = {}, inSq[numTracks] = {};
        Event events[maxEvents];
        int eventCount = 0;
    };
}
