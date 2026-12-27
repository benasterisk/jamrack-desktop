// JamRack app: the LOOPER (0.3.0: the web's looper with one instrument per track and a
// metronome; 0.4.0: a DAW-like looper on a bar timeline), in the standalone app only (built
// with JAMRACK_WITH_LOOPER=1; the VST3 plugins contain none of this).
//
//   live notes (guitar via MidPluck's engines, MIDI devices, on-screen keyboard)
//     -> rack::Rack routes them: no track armed -> the rack's modules; track k armed -> track
//        k's instrument only (rack slot maxModules + k, GM channel 8 + k), and the notes are
//        told to the looper (liveEvent: the notes of a recording track are stored)
//   track k: instrument (ANALOG | GM | SFZ) or AUDIO IN (the guitar's own audio)
//     -> [RECORDED HERE, before the track mixer] -> BarCore track k
//     -> + the live instrument (or the monitored input, armed AUDIO IN track)
//     -> track mixer (rack::ModuleChain: low-pass, LEVEL, PAN, MUTE / SOLO, REV / DLY sends)
//     -> the rack's buses -> MASTER -> out
//   metronome -> out only (added after the master; never in a loop, never in the WAV)
//
// 0.4.0, the bar timeline (BarCore):
//   LENGTH (lpBars, 1..64 bars) x beats per bar x the beat at the TEMPO = the loop, shared
//   by the six tracks; TEMPO, BEATS and LENGTH are LOCKED while a track holds a loop (or one
//   records, or a count-in runs): a change made then is put back and the window asks whether
//   to clear the loops (lockAsk). The loop memory is made off the audio thread (idle) for that
//   length: 6 tracks x 2 (loop + undo) x stereo float, about 4.6 MB per second of loop at
//   48 kHz; a loop is at most maxLoopSeconds (LENGTH is limited beyond).
//   REC (track k, armed by it): transport stopped -> COUNT-IN (0, 1 or 2 bars of clicks)
//   then the transport starts on the play head's bar line and the take starts there;
//   transport running -> the take waits for the next bar line. LENGTH bars later: PLAY (or
//   DUB, lpAfterRec). REC during a pass ends it at the next bar line.
//   PLAY: from the play head; STOP: the head stays (STOP again: back to bar 1); LOCATE: the
//   play head anywhere (every track at once, a 5 ms crossfade, the click re-phased), refused
//   while a track records or a count-in runs.
// Metronome (metMode): NEVER, REC ONLY (while a pass waits or records), REC + PLAY (while the
// transport runs), ALWAYS (also with the transport stopped, as long as its own START / STOP
// is on: practice). The COUNT-IN is heard whenever it is set, even with NEVER. The grid is the
// loop's: beat 1 of bar 1 is frame 0.
//
// Threads: audio (beginBlock, handleMidi, mix, liveEvent: no allocation, no lock), message
// (post, idle, prepare, state, export, the arrange view's reads), the worker thread (zeroing
// of cleared tracks, the waveform overview). Commands from the window go through a lock-free
// FIFO; the footswitches' actions run on the audio thread directly.
#pragma once

#include "Band.h"
#include "BarCore.h"
#include "Chords.h"
#include "Metronome.h"
#include "MidiLearn.h"
#include "NoteEdit.h"
#include "WavRecorder.h"
#include "LooperParams.h"
#include "rack/ModuleChain.h"
#include "rack/Rack.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <memory>
#include <mutex>

namespace jamrack::looper
{
    class Looper final : public rack::RackGuest
    {
    public:
        static constexpr int maxChunk = rack::Rack::maxChunk;
        static constexpr double latencyCapSeconds = 0.5;
        static constexpr double maxLoopSeconds = 300.0;
        static constexpr int overviewBinFrames = 256;
        static constexpr double maxOverviewRate = 192000.0;
        static constexpr int maxLiveEvents = 512;          // per audio chunk

        Looper (juce::AudioProcessor& owner, juce::AudioProcessorValueTreeState& apvts);
        ~Looper() override;

        //==============================================================================
        // message thread

        /** prepareToPlay: the loop memory for the LENGTH at this rate. */
        void prepare (double sampleRate, int maxBlock);

        enum class Cmd : int
        {
            rec,           // REC / DUB / PLAY of `track` (-1: the armed one)
            arm,           // arm `track` (-1: RACK)
            play, stop, stopPlay,
            undo,          // `track` (-1: the armed one)
            clear,         // `track` (-1: the armed one)
            clearAll,
            next, prev,
            tap,
            locate,        // the play head to frame `value`
            metStartStop,  // the click's own START / STOP (ALWAYS)
            exportFreeze   // internal
        };
        /** From the window (one producer: the message thread). False when the queue is full. */
        bool post (Cmd c, int track = -1, long long value = 0) noexcept;

        void setDeviceLatency (int inputFrames, int outputFrames) noexcept;

        /** ~30 Hz: the footswitches' METRONOME and TAP TEMPO, the lock, the loop memory. */
        void idle();

        juce::ValueTree saveState() const;
        void loadState (const juce::ValueTree& looperTree);

        bool exportLoops (const juce::File& folder, const juce::String& base, juce::StringArray& written, juce::String& error);

        std::size_t memoryBytes() const noexcept { return memBytes.load(); }
        double secondsAllocated() const noexcept { return memSeconds.load(); }
        juce::String memoryError() const;

        /** The loop for a tempo, beats per bar and LENGTH at a rate: the beat in whole frames
         *  (Metronome::beatFrames), the bar, the loop; LENGTH limited to maxLoopSeconds. */
        struct Timeline
        {
            long long beat = 0, bar = 0, length = 0;
            int bars = 0;               // the LENGTH used (limited)
            bool limited = false;
            double seconds = 0.0;
        };
        static Timeline timelineFor (double bpm, int beatsPerBar, int bars, double rate) noexcept;

        /** The window, after its question: every loop is cleared, then the TEMPO, BEATS and
         *  LENGTH asked are set. */
        void clearAndApply (double bpm, int beats, int bars);

        MidiLearn learn;
        WavRecorder recorder;

        /** Readouts for the window (relaxed atomics, written each block). */
        struct TrackMeter
        {
            std::atomic<int> mode { 0 };            // looper::Mode
            std::atomic<int> pass { 0 };            // BarCore::Pass
            std::atomic<bool> has { false }, undo { false }, dirty { false };   // has: a loop, sound or notes
            std::atomic<bool> notes { false };      // (0.6.0) a NOTES track: it plays its notes through its instrument
            std::atomic<bool> audio { false };      // it holds recorded sound
            std::atomic<float> level { 0.0f };      // loop playback RMS
            std::atomic<double> readHead { 0.0 };   // half speed: the frame of the loop being read
        };
        struct Meters
        {
            std::atomic<long long> length { 0 }, bar { 0 }, beat { 0 }, pos { 0 };
            std::atomic<bool> running { false }, recording { false }, locked { false };
            std::atomic<bool> memoryPending { false }, lengthLimited { false }, clickAudible { false };
            std::atomic<bool> practice { true };     // ALWAYS: the click's own START / STOP
            std::atomic<int> armed { -1 };
            std::atomic<int> countInBeats { 0 };     // beats of count-in left (0: none)
            std::atomic<int> beatInBar { 0 };        // 0 = beat 1
            std::atomic<int> beatsMet { 0 };
            std::atomic<double> loopBpm { 100.0 };   // the timeline's TEMPO, BEATS and LENGTH
            std::atomic<int> loopBeats { 4 }, loopBars { 4 };
            std::atomic<double> sampleRate { 48000.0 };
            std::atomic<int> pendingRec { -1 };
            std::atomic<int> lastAction { -1 };
            std::atomic<int> actions { 0 };
            std::atomic<int> locateRefused { 0 };    // bumped when a jump was refused (a track records)
            TrackMeter tracks[numTracks];
        };
        Meters meters;
        int getArmed() const noexcept { return meters.armed.load (std::memory_order_relaxed); }

        /** A TEMPO / BEATS / LENGTH change while locked: put back, and asked here (serial bumps). */
        struct LockAsk
        {
            std::atomic<int> serial { 0 };
            std::atomic<double> bpm { 0.0 };
            std::atomic<int> beats { 0 }, bars { 0 };
        };
        LockAsk lockAsk;

        // ---- the arrange view (message thread)
        const MidiLane& lane (int k) const noexcept { return lanes[k]; }
        int overviewBins() const noexcept;
        /** The waveform of track k over bin b (overviewBinFrames frames): its min and max. */
        void readOverview (int k, int bin, float& lo, float& hi) const noexcept;
        int overviewSerial() const noexcept { return ovSerial.load (std::memory_order_acquire); }
        /** The pass of track k (the live recording): start, frames written, active. */
        void passProgress (int k, long long& start, long long& written, bool& active) const noexcept;
        /** UI settings kept in the state: the scroll mode and the zoom of the arrange view. */
        std::atomic<int> uiScrollMode { 0 };
        std::atomic<float> uiZoom { 1.0f };

        //==============================================================================
        // audio thread (the processor)

        void beginBlock (int numSamples, double bpm) noexcept;
        bool handleMidi (const juce::uint8* data, int size, int samplePos) noexcept;
        void setLiveInput (const float* l, const float* r) noexcept { liveL = l; liveR = r; }
        void endBlock (int numSamples) noexcept { blockStart += numSamples; }

        const float* takeClickL (int& n) noexcept
        {
            n = clickCount;
            clickCount = 0;
            return n > 0 ? clickL : nullptr;
        }
        const float* clickRight() const noexcept { return clickR; }

        // rack::RackGuest
        int liveTarget() const noexcept override { return armed; }
        bool trackInstrumentActive (int k) const noexcept override { return source[k] == params::sourceInstrument; }
        void mix (float* const* trackL, float* const* trackR, int n,
                  float* dryL, float* dryR, float* revL, float* revR, float* delL, float* delR) noexcept override;
        bool isSilent() const noexcept override { return ! busy; }
        void liveEvent (int kind, int key, int value, int offset) noexcept override;
        int trackNotes (int n, rack::RackGuest::TrackNote* out, int max) noexcept override;

        //==============================================================================
        // BAND (29 October 2026): notes the looper plays itself through a track's instrument
        // (looper/Band.h writes them; the arrange view shows them like recorded notes)

        /** The loop's grid for the chord detection (from the meters: message thread). */
        chords::Grid currentGrid() const noexcept;
        /** The visible notes of track k's lane (hidden undo layer left out), for the chord
         *  detection. Message thread (the lane is read lock-free). */
        std::vector<chords::Note> laneNotes (int k) const;
        /** Replaces track k's notes by `notes` (sorted by start, in loop frames) and plays them
         *  through its instrument from now on. Refused (false) while the track holds audio or
         *  records, or without a loop. Message thread. */
        bool setGeneratedNotes (int k, const std::vector<band::GenNote>& notes);
        /** Stops playing track k's notes and drops them. */
        void clearGeneratedNotes (int k);
        /** Track k is a BAND part (generated; CLEAR drops it). */
        bool isGenerated (int k) const noexcept { return k >= 0 && k < numTracks && bandPart[k].load (std::memory_order_relaxed); }

        //==============================================================================
        // NOTES tracks (0.6.0, 8 December 2026; looper/NoteEdit.h): a track that plays its notes
        // through its instrument instead of a recorded sound. Every change of a track's notes
        // is STAGED here (message thread or worker) and ADOPTED by the audio thread at its next
        // block: the lane is only ever written by the audio thread, the player never sees a
        // half-written set, and the notes that still sound go on sounding.

        /** Track k plays its notes (adopted, or staged and about to be). */
        bool playsNotes (int k) const noexcept;
        /** The visible notes of track k's lane, in lane order (the piano roll's source). */
        std::vector<noteedit::Note> notesOf (int k) const;
        /** Replaces track k's notes (cleaned: noteedit::clean). On an instrument track the recorded
         *  sound is DROPPED and the track plays the notes; on an AUDIO IN track they stay beside
         *  the sound (BAND reads them). The notes before are kept for undoTrackNotes. False
         *  while the track records, without a loop, or if the audio does not run (250 ms). */
        bool setTrackNotes (int k, std::vector<noteedit::Note> newNotes);
        /** The notes before the last change come back (again: redo). */
        bool undoTrackNotes (int k);
        bool hasNotesUndo (int k) const;
        /** Bumped when a staged change was refused by the audio thread (a take began meanwhile). */
        int notesRefused() const noexcept { return refusedCount.load (std::memory_order_relaxed); }
        /** How many changes were staged so far (the tests wait on it). */
        int notesStaged() const noexcept { return stagedCount.load (std::memory_order_acquire); }

        /** REC QUANTIZE (kept with the state): noteedit::Grid. Not OFF: a take on an empty
         *  instrument track becomes its notes, quantized, when it ends. */
        struct NoteSettings
        {
            std::atomic<int> recQuantize { noteedit::gridOff };
        };
        NoteSettings noteSettings;

        //==============================================================================
        // PROJECTS (0.7.0): the loops as a project file keeps them (looper/Project.h writes and
        // reads the file). Message thread.

        struct LoopSet
        {
            double sampleRate = 0.0;
            double bpm = 100.0;
            int beats = 4, bars = 4;
            long long beat = 0, bar = 0, length = 0;      // frames at sampleRate; length 0: no loop
            struct Track
            {
                bool audio = false;                       // l / r hold `length` frames
                std::vector<float> l, r;
                bool playsNotes = false;                  // a NOTES track (its instrument plays the notes)
                bool bandPart = false;
                std::vector<noteedit::Note> notes;        // the track's notes (beside its sound on an audio track)
            };
            Track tracks[numTracks];

            bool hasContent() const noexcept
            {
                for (const auto& t : tracks)
                    if (t.audio || ! t.notes.empty())
                        return true;
                return false;
            }
        };
        /** Copies the six tracks (the audio suspended for the time of the copy). False while a
         *  track records or a take is being turned into notes. */
        bool captureLoops (LoopSet& out, juce::String& error);
        /** Every loop of now goes; the processor's state is set (when given: the project's
         *  instruments, mixers, tempo...), then the set's loops and notes are in place, the
         *  transport stopped at bar 1. The set must be at the looper's rate (Project.h resamples). */
        bool restoreLoops (const LoopSet& in, const void* processorState, int stateBytes, juce::String& error);
        /** Changes whenever a loop's sound or notes change (a take, an overdub, an edit, UNDO,
         *  CLEAR, a project opened): the window's "not saved" mark compares it. */
        long long contentSerial() const noexcept;
        double sampleRateNow() const noexcept { return rate; }

        /** The BAND settings kept with the state (message thread; the panel's). */
        struct BandSettings
        {
            std::atomic<int> style { 0 }, intensity { 2 }, chordTrack { -1 }, bassTrack { 0 }, drumTrack { 4 }, seed { 1 };
            /** AUTO (7 December 2026): the band starts by itself when the chord take ends (its
             *  LENGTH bars written, or REC pressed again), no band playing yet. */
            std::atomic<bool> autoStart { false };
        };
        BandSettings bandSettings;

        /** GENERATE: the chords read from a track's notes (`chordTrack`, else the setting, else
         *  the track with the most notes), the bass and drums written for the whole loop and
         *  played by their tracks. The outcome goes to bandReport(). Message thread, or the
         *  worker for AUTO (one at a time: bandLock). */
        bool generateBand (int chordTrack = -1, bool automatic = false);
        /** CLEAR: the generated parts go. */
        void clearBand();
        struct BandReport
        {
            juce::String status, chords;     // what happened; the chords found, one per bar
            bool warning = false;
            int serial = 0;                  // bumped at each report (the panel shows the new ones)
        };
        BandReport bandReport() const;
        int bandReportSerial() const noexcept { return reportSerial.load (std::memory_order_acquire); }

        /** Tests and tools (read between blocks). */
        const BarCore* getCore() const noexcept { return core.get(); }
        const float* lastTrackOutput (int k, int ch) const noexcept { return ch == 0 ? outL[k] : outR[k]; }
        const Metronome& getMetronome() const noexcept { return metronome; }
        long long framesProcessed() const noexcept { return blockStart; }

    private:
        class Worker;
        struct Command { int cmd = 0, track = -1; long long value = 0; };

        void execute (Cmd c, int track, long long value, long long time) noexcept;
        void pressRec (int track) noexcept;
        void arm (int track) noexcept;
        void startTransport (long long from) noexcept;
        void stopTransport() noexcept;
        void cancelCountIn() noexcept;
        void tap (long long time) noexcept;
        bool clickAudibleNow() const noexcept;
        void publishMeters() noexcept;
        void notify (int what, double value) noexcept;
        bool allocate (double rate, long long frames, juce::String& error);
        int firstEmptyTrack() const noexcept;
        Timeline wantedTimeline() const noexcept;
        void updateOverview() noexcept;     // worker thread, under storageLock
        void autoBand (int track);          // worker thread: AUTO, after track's first take
        void mergeTake (int track);         // worker thread: a NOTES take ended, its notes join the track's
        bool stageNotes (int k, std::vector<noteedit::Note>& cleaned, int expectCount);   // under notesLock
        void adoptStaged() noexcept;        // audio thread, at the block's start
        void resetNotesState() noexcept;    // the loops are gone (audio suspended)
        bool anyNotesTrack() const noexcept;

        juce::AudioProcessor& processor;
        juce::AudioProcessorValueTreeState& state;

        // memory (message / worker threads; swapped with the audio suspended)
        mutable std::mutex storageLock;
        std::unique_ptr<Storage> storage;
        std::unique_ptr<BarCore> core;
        std::unique_ptr<MidiLane[]> lanes;
        std::unique_ptr<std::atomic<std::uint16_t>[]> overview;   // numTracks x overviewCapacity
        int overviewCapacity = 0;
        std::atomic<int> ovSerial { 0 };
        std::atomic<long long> ovLength { 0 };
        struct OverviewState { int audioGen = -1, passGen = -1; long long length = -1, scanned = 0; bool wasActive = false; };
        OverviewState ovState[numTracks];
        std::unique_ptr<Worker> worker;
        // BAND: one generation at a time (the panel's GENERATE, the worker's AUTO)
        mutable std::mutex bandLock;
        BandReport report;
        std::atomic<int> reportSerial { 0 };
        std::atomic<int> bandAutoTrack { -1 };    // audio -> worker: this track's first take just ended
        std::atomic<bool> bandPart[numTracks] = {};
        // NOTES tracks: the staging (message / worker -> audio), one stager at a time
        struct Staging
        {
            std::unique_ptr<noteedit::Note[]> notes;     // MidiLane::capacity
            int count = 0;
            int expectCount = -1;                     // a merge: the lane's count it was read at (-1: any)
            std::atomic<int> state { 0 };             // 0 free, 1 ready for the audio thread
        };
        Staging staged[numTracks];
        mutable std::mutex notesLock;
        std::vector<noteedit::Note> prevNotes[numTracks];    // undo (notesLock)
        bool prevValid[numTracks] = {};
        std::atomic<bool> mergeRequest[numTracks] = {};   // audio -> worker
        std::atomic<int> playCountPub[numTracks] = {};    // the lane's leading notes the player plays (sorted)
        std::atomic<int> refusedCount { 0 }, stagedCount { 0 };
        std::atomic<bool> notesUndoPub[numTracks] = {};   // prevValid, for the meters
        int lastMode[numTracks] = {};             // audio thread: each track's mode at the last block
        std::atomic<std::size_t> memBytes { 0 };
        std::atomic<double> memSeconds { 0.0 };
        juce::String memError;
        double rate = 48000.0;
        int maxBlockSize = 512;
        int lastMetMode = params::metRecPlay;     // the footswitch's METRONOME on / off (message thread)

        // parameters
        std::atomic<float>* pBars = nullptr;
        std::atomic<float>* pAfterRec = nullptr;
        std::atomic<float>* pMon = nullptr;
        std::atomic<float>* pMetMode = nullptr;
        std::atomic<float>* pMetVol = nullptr;
        std::atomic<float>* pBeats = nullptr;
        std::atomic<float>* pCountIn = nullptr;
        std::atomic<float>* pTempo = nullptr;
        std::atomic<float>* pTrack[numTracks][params::numTrackParams] = {};

        // commands (message -> audio) and notifications (audio -> message)
        static constexpr int fifoSize = 64;
        juce::AbstractFifo commandFifo { fifoSize };
        Command commands[fifoSize];
        struct Note { int what = 0; double value = 0.0; };
        enum NoteKind : int { noteMetronome = 1, noteTempo = 2, noteUndoNotes = 3 };
        juce::AbstractFifo noteFifo { fifoSize };
        Note notes[fifoSize];

        std::atomic<int> latIn { 0 }, latOut { 0 };
        std::atomic<int> exportState { 0 };
        std::atomic<bool> lockedNow { false };
        std::atomic<double> lockedBpm { 100.0 };
        std::atomic<int> lockedBeats { 4 }, lockedBars { 4 };

        // audio thread
        int armed = -1;
        int source[numTracks] = {};
        int metMode = params::metRecording;
        int countInBars = 0;
        bool thenDub = false;
        float metGain = 0.5f, monGain = 1.0f;
        int beatsPerBar = 4;
        Timeline timeline;
        bool countIn = false;
        int countInTrack = -1;
        long long countInLeft = 0, countInStart = 0;
        int pendingRec = -1;
        long long blockStart = 0;
        long long lastTap = -1;
        long long tapIntervals[4] = {};
        int tapCount = 0;
        bool busy = false;
        Metronome metronome;
        rack::ModuleChain chains[numTracks];
        const float* liveL = nullptr;
        const float* liveR = nullptr;
        BarCore::LiveEvent liveEvents[maxLiveEvents];
        int numLiveEvents = 0;
        BarCore::LiveEvent spanEvents[maxLiveEvents];
        // the lane players (BAND): one cursor per track in its lane, the notes it holds
        struct LanePlayer
        {
            int cursor = 0, generation = -1;
            long long expectedPos = -1;
            struct Held { int key = 0; long long left = 0; };
            Held held[32];
            int numHeld = 0;
        };
        LanePlayer players[numTracks];
        std::atomic<bool> lanePlay[numTracks] = {};
        int playCount[numTracks] = {};            // audio thread: playCountPub
        bool notesTake[numTracks] = {};           // this take becomes notes when it ends (its sound is never heard)
        void releaseLane (int k, int offset, rack::RackGuest::TrackNote* out, int& count, int max) noexcept;
        float outL[numTracks][maxChunk] = {}, outR[numTracks][maxChunk] = {};
        float mixL[maxChunk] = {}, mixR[maxChunk] = {};
        float silence[maxChunk] = {};
        float clickL[maxChunk] = {}, clickR[maxChunk] = {};
        int clickCount = 0;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Looper)
    };
}
