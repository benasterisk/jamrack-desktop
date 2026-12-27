// JamRack app 0.4.0: the looper's core on a BAR TIMELINE (the DAW-like looper). It replaces,
// in the app, the port of the web's core (LooperCore.h, kept as the reference of the web's
// looper and still tested against test/looper-core.test.mjs).
//
// The timeline: a loop of `length` frames = LENGTH bars x beats per bar x the beat (whole
// frames, Metronome::beatFrames), shared by the six tracks; bar lines every `bar` frames
// from frame 0 (beat 1 of bar 1). The transport plays it from any frame (start), stops
// (the play head stays), and jumps (locate: every track at once, with a 5 ms crossfade).
//
// A PASS records one track:
//   - a TAKE (empty track) overwrites, an OVERDUB (track holding a loop) mixes onto it, the
//     old layer scaled by the track's feedback (as LooperCore);
//   - it starts on a BAR LINE and records LENGTH bars, in write-head positions: the recorder
//     writes inputLatency + outputLatency frames behind the play head (what the player played
//     along with what they heard lands where they heard it, as LooperCore); a pass pressed
//     with the transport running waits for the write head's next bar line, or starts at once
//     on the bar line just passed when pressed late by no more than the tolerance (the frames
//     between keep what they had);
//   - a take ends by itself after LENGTH bars: the track goes to PLAY, or, with "REC > DUB",
//     straight on as an overdub; an overdub goes on cycle after cycle (each cycle a pass of its
//     own: a new undo layer, a new note layer) until REC, which ends a pass at the write
//     head's next bar line (then PLAY); REC on a waiting pass cancels it;
//   - undo (as LooperCore): the copy taken before the last overdub pass, built incrementally;
//     undo again = redo.
//
// The NOTES played into the track (MidiLane, below) are stored with the audio, timestamped
// at the write head (where their sound lands), one LAYER per pass: undo hides the last
// overdub's notes, redo shows them again, a new pass after an undo discards them. Kept for a
// later "play a recorded track through another instrument"; the arrange view draws them.
//
// Memory: a Storage (LooperCore.h) of at least `length` frames, given by the owner (made off
// the audio thread); a cleared track is zeroed by the owner's thread (deferred zeroing, as
// LooperCore). The lanes are the owner's (fixed capacity, never reallocated).
//
// Real time: process() and the commands allocate nothing, take no lock, make no system call.
// The window and the owner's overview thread read the published atomics only.
#pragma once

#include "LooperCore.h"

#include <atomic>
#include <cstdint>

namespace jamrack::looper
{
    /** The notes of one track (and its sustain pedal), fixed capacity, written by the audio
     *  thread, read lock-free by the window. An entry is two atomics: the packed start /
     *  key / velocity / layer / kind, and the length (-1 while the key is held). */
    struct MidiLane
    {
        static constexpr int capacity = 16384;
        enum Kind : int { note = 0, sustain = 1 };

        struct Entry
        {
            std::atomic<std::uint64_t> word { 0 };
            std::atomic<std::int32_t> length { -1 };
        };

        static std::uint64_t pack (long long start, int key, int velocity, int layer, int kind) noexcept
        {
            return ((std::uint64_t) (std::uint32_t) start) | ((std::uint64_t) (key & 0xff) << 32)
                 | ((std::uint64_t) (velocity & 0xff) << 40) | ((std::uint64_t) (layer & 0xff) << 48)
                 | ((std::uint64_t) (kind & 0xff) << 56);
        }
        static long long startOf (std::uint64_t w) noexcept { return (long long) (std::uint32_t) (w & 0xffffffffu); }
        static int keyOf (std::uint64_t w) noexcept { return (int) ((w >> 32) & 0xff); }
        static int velocityOf (std::uint64_t w) noexcept { return (int) ((w >> 40) & 0xff); }
        static int layerOf (std::uint64_t w) noexcept { return (int) ((w >> 48) & 0xff); }
        static int kindOf (std::uint64_t w) noexcept { return (int) ((w >> 56) & 0xff); }

        Entry entries[capacity];
        std::atomic<int> count { 0 };
        std::atomic<int> hiddenLayer { -1 };    // the undone overdub (redo shows it again)
        std::atomic<int> generation { 0 };      // bumped when entries go (clear, a discarded layer)
        std::atomic<int> dropped { 0 };         // events refused because the lane is full
    };

    class BarCore
    {
    public:
        static constexpr long long undoFill = LooperCore::undoFill;
        static constexpr int maxLayers = 255;
        static constexpr double crossfadeSeconds = 0.005;

        /** A live event of the track instrument the player plays (Looper -> process()). */
        struct LiveEvent
        {
            int offset = 0;       // frame of the process() call
            int track = -1;
            int kind = 0;         // MidiLane::Kind
            int key = 0;          // note: the key; sustain: unused
            int value = 0;        // note: velocity (0 = released); sustain: 0..127
        };

        enum class Pass : int { none = 0, waiting = 1, writing = 2 };

        BarCore (double sampleRate, Storage& storage, MidiLane* lanes);

        // ---------------------------------------------------------------- the timeline
        /** The loop's length and bar, in frames (length a whole number of bars). Refused while
         *  a track holds audio or a pass is set, or when the storage is too small. */
        bool setLength (long long frames, long long barFrames) noexcept;
        /** No track holds audio, no pass waits or writes: the timeline may change. */
        bool isEmpty() const noexcept;
        void setLatency (long long inputFrames, long long outputFrames) noexcept;
        /** A pass pressed this late after the write head's bar line starts at once on it. */
        void setLateTolerance (long long frames) noexcept { lateTolerance = frames < 0 ? 0 : frames; }
        /** (29 October 2026) Track i's passes start on the LOOP'S START (frame 0) instead of any
         *  bar line: pressed later, they wait for the next cycle (the late tolerance applies to
         *  the loop's start); REC during a pass ends it at the loop's end. Off: any bar line. */
        void setRecAtLoopStart (int i, bool loopStart) noexcept
        {
            if (i >= 0 && i < numTracks) tracks[i].loopStart = loopStart;
        }

        // ---------------------------------------------------------------- transport
        /** Runs from frame `from` (clamped into the loop). */
        void start (long long from) noexcept;
        /** Stops; a waiting pass is cancelled, a writing one ends here; the play head stays. */
        void stop() noexcept;
        /** The play head to frame `to`: refused (false) while a pass waits or writes. Running:
         *  every track jumps at once, crossfaded over crossfadeSeconds. */
        bool locate (long long to) noexcept;

        // ---------------------------------------------------------------- tracks
        /** REC / DUB / PLAY of track i with the transport running: an empty track waits for
         *  a take, a playing track for an overdub (next bar line of the write head, or the one
         *  just passed within the tolerance); a pass that writes ends at the next bar line;
         *  a waiting pass is cancelled. thenDub: a take goes on as an overdub (REC > DUB). */
        void pressRec (int i, bool thenDub) noexcept;
        /** A pass that starts on the bar line `barLine` (the transport starting there). */
        void beginPassAt (int i, long long barLine, bool thenDub) noexcept;
        /** The pass of track i ends at the next bar line (another track armed); a waiting
         *  pass is cancelled. */
        void endPassAtBar (int i) noexcept;
        void undo (int i) noexcept;
        void clear (int i) noexcept;
        void clearAll() noexcept;
        /** (0.6.0) The track's sound goes, its notes stay (a NOTES track: the lane's own). */
        void dropAudio (int i) noexcept;
        /** (0.7.0, a project opened) Track i holds the `length` frames at l / r from now on, as
         *  after a take that ended (it plays). Only on an empty, clean track, with the timeline
         *  set and the transport stopped; called with the audio suspended. */
        bool loadLoop (int i, const float* l, const float* r) noexcept;

        void setFeedback (int i, double feedback) noexcept;
        void setMute (int i, bool mute) noexcept;
        void setHalf (int i, bool half) noexcept;
        void setReverse (int i, bool reverse) noexcept;

        /** Every loop is dropped and `storage` (zeroed) is used from now on (length 0 until
         *  setLength). Audio thread, between blocks. */
        void adoptStorage (Storage& storage) noexcept;

        // ---------------------------------------------------------------- memory
        void setDeferredZeroing (bool deferred) noexcept { deferZero = deferred; }
        long long takeZeroRequest (int i) noexcept { return zeroRequest[i].exchange (0, std::memory_order_acq_rel); }
        void zeroingDone (int i) noexcept { zeroDone[i].store (true, std::memory_order_release); }
        Storage& storage() noexcept { return *store; }

        // ---------------------------------------------------------------- audio
        /** n frames: per track input and output (OVERWRITTEN); the live events of the span,
         *  sorted by offset. */
        void process (const float* const* inL, const float* const* inR, float* const* outL, float* const* outR, int n,
                      const LiveEvent* events = nullptr, int numEvents = 0) noexcept;

        // ---------------------------------------------------------------- state
        struct Track
        {
            Mode mode = Mode::idle;          // idle (empty), rec (a take), dub (an overdub), play
            bool has = false;
            float* L = nullptr; float* R = nullptr;
            float* undoL = nullptr; float* undoR = nullptr;
            bool undoValid = false, undoBuilding = false;
            long long undoStart = 0, undoFilled = 0, written = 0;
            Pass pass = Pass::none;
            bool overdub = false;            // the pass mixes onto the loop
            long long passStart = 0;         // write position of its first frame (a bar line)
            long long passLeft = 0;          // frames still to write
            bool thenDub = false;
            bool endRequested = false;       // REC (or another arm) asked the pass to end at a bar line
            bool reverse = false, half = false, mute = false;
            bool loopStart = false;          // passes start and end on the loop's start (setRecAtLoopStart)
            double feedback = 1.0;
            double rh = 0.0;                 // read head of half speed
            float rms = 0.0f;
            long long mainUsed = 0;
            bool dirty = false, pendingRec = false, pendingThenDub = false;
            // the notes
            int layer = -1, layers = 0;
            int layerStart[maxLayers + 1] = {};
            int open[128];                   // the entry of each key held in this pass (-1)
            unsigned char held[128] = {};    // keys held on the track's instrument now (velocity)
        };

        const Track& track (int i) const noexcept { return tracks[i]; }
        long long length = 0;
        long long bar = 0;
        long long pos = 0;
        bool running = false;
        long long inputLatency = 0, outputLatency = 0, writeLat = 0;
        double sampleRate() const noexcept { return sr; }
        long long writeHead() const noexcept;
        bool anyPass() const noexcept;
        bool isDirty (int i) const noexcept { return tracks[i].dirty; }

        /** For the window and the overview thread (atomics). */
        struct Published
        {
            std::atomic<const float*> L { nullptr }, R { nullptr };
            std::atomic<int> audioGen { 0 };            // the buffer changed as a whole
            std::atomic<int> passGen { 0 };             // a pass began writing
            std::atomic<long long> passStart { 0 };     // its first write position
            std::atomic<long long> passWritten { 0 };   // frames written since (wrapping)
            std::atomic<bool> passActive { false };
        };
        Published published[numTracks];

    private:
        void beginWriting (int i, long long w, long long left) noexcept;
        void endPass (int i, long long endPos) noexcept;
        void startUndo (Track& t, long long start) noexcept;
        void fillUndo (Track& t) noexcept;
        void resetTrack (int i, bool zero, bool keepLane = false) noexcept;
        void applyPending() noexcept;
        void liveEvent (const LiveEvent& e, long long w, bool canWrite) noexcept;
        void addEntry (int i, long long start, int key, int vel, int kind, std::int32_t len) noexcept;
        void closeOpenNotes (int i, long long endPos) noexcept;
        void newLayer (int i) noexcept;
        void publishBuffer (int i) noexcept;
        long long framesToNextBar (long long w) const noexcept;
        /** Where track t's pass may end from write position w: the next bar line, or the loop's start. */
        long long framesToNextStart (const Track& t, long long w) const noexcept;

        double sr = 48000.0;
        Storage* store = nullptr;
        MidiLane* lanes = nullptr;
        Track tracks[numTracks];
        bool deferZero = false;
        long long lateTolerance = 0;
        std::atomic<long long> zeroRequest[numTracks];
        std::atomic<bool> zeroDone[numTracks];
        double sq[numTracks] = {};
        long long passWrittenNow[numTracks] = {};
        // the crossfade of a jump
        int xfadeFrames = 240, xfadeLeft = 0;
        long long xOldPos = 0;
        double xOldRh[numTracks] = {};
    };
}
