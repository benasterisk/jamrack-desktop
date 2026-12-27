// JamRack prototype: the guitar -> MIDI stage, a clean duplicate of MidPluck's
// shell (plugin/src/PluginProcessor.*), so that JamRack sends EXACTLY the MIDI
// MidPluck sends for the same settings (same notes, velocities, bends, channel,
// octave / transpose, same flushes), without touching MidPluck's sources.
//
// What is duplicated, line for line in the same order as MidPluckProcessor:
//   - the two engines of plugin/dsp, used as they are (MONO with pitch bend,
//     POLY beta with STYLE and ARPEGGIO);
//   - NaN/Inf sanitising and GAIN before the engines (channel 0 only);
//   - the flushes at prepare, reset, bypass, mode, MIDI CH and octave /
//     transpose changes; the `sounding` set (plugin/src/Sounding.h, shared);
//   - the POLY state built on a background thread, swapped in through an
//     atomic pointer, retired through a FIFO, never freed on the audio thread.
// The parameters are MidPluck's own (plugin/src/Params.h, shared, same ids).
//
// TODO (after the prototype): factor this and MidPluckProcessor into one
// shared class, once a probe comparison proves MidPluck's MIDI unchanged.
//
// Threads: process() is audio-thread safe (no allocation, no lock); prepare()
// runs where the host calls prepareToPlay; the 100 ms timer runs on the
// message thread.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "midpluck/events.h"
#include "midpluck/mono_tracker.h"
#include "midpluck/poly/engine.h"
#include "Params.h"      // plugin/src (MidPluck's parameters, shared read-only)
#include "Sounding.h"    // plugin/src

#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace jamrack
{
    class GuitarToMidi final : private juce::Timer
    {
    public:
        /** Reads MidPluck's parameters (ids of plugin/src/Params.h) from `apvts`. */
        explicit GuitarToMidi (juce::AudioProcessorValueTreeState& apvts);
        ~GuitarToMidi() override;

        /** MidPluckProcessor::prepareToPlay (engines, POLY state, flush requested). */
        void prepare (double sampleRate, int samplesPerBlock);

        /** MidPluckProcessor::reset / releaseResources: a flag, safe on the audio thread. */
        void requestReset() noexcept { engineResetPending.store (true, std::memory_order_release); }

        /**
         * MidPluckProcessor::processBlock, minus the audio: `midi` must be empty on entry
         * (the caller clears it); the guitar's MIDI is added to it, stamped within the
         * n samples of the block. `in` = channel 0 of the input, nullptr without input.
         * Returns true when BYPASS is on (nothing was sent but the bypass flush).
         */
        bool process (const float* in, int n, juce::MidiBuffer& midi) noexcept;

        /** The notes the host holds (note-on sent, note-off not yet), with their channels. */
        const midpluck::Sounding& held() const noexcept { return sounding; }

        /** Note-offs of every held note + wheel back to 8192 on the channel in use, at
         *  sample `at`, WITHOUT touching the engines or the held set (MIDI OUT off: the
         *  host is told everything ended while the internal synth keeps playing). */
        void sendReleaseOfHeld (juce::MidiBuffer& midi, int at) const noexcept;

        /** The guitar profile the POLY bank is rendered from (29 October 2026: the calibration
         *  assistant, GuitarProfiles.h): nullptr = the generic one. Message thread. The POLY
         *  state is rebuilt on the background thread and swapped in at the next block (the
         *  POLY notes sounding are released first); until then the old bank keeps playing. */
        void setProfile (std::shared_ptr<const midpluck::poly::Profile> profile);
        /** True once the running POLY state was built with the profile last set. */
        bool profileApplied() const noexcept
        {
            return meters.polyProfileGen.load (std::memory_order_relaxed) == wantedGen.load (std::memory_order_relaxed);
        }

        /** Raw-input tap for the calibration dialog (message thread): while capturing, process()
         *  copies the input (channel 0, BEFORE GAIN and the bypass) into a FIFO that
         *  readCapture() drains; 1.3 s of room at 48 kHz, older samples are dropped unread. */
        void startCapture();
        void stopCapture() noexcept { capturing.store (false, std::memory_order_release); }
        bool isCapturing() const noexcept { return capturing.load (std::memory_order_relaxed); }
        /** Copies up to maxSamples captured samples into dst; the count copied. */
        int readCapture (float* dst, int maxSamples) noexcept;

        /** Written by the audio thread, read by the editor at 30 Hz (relaxed atomics),
         *  the same readouts as MidPluckProcessor::Meters. */
        struct Meters
        {
            std::atomic<int> mode { midpluck::params::modeMono };
            std::atomic<bool> bypassed { false };
            std::atomic<bool> polyReady { false };
            std::atomic<float> db { -200.0f };
            std::atomic<float> midiF { std::numeric_limits<float>::quiet_NaN() };
            std::atomic<float> latMs { 0.0f };
            std::atomic<int> voices { 0 };
            std::atomic<float> hopMs { 0.0f };
            std::atomic<float> budgetMs { 0.0f };
            std::atomic<bool> eco { false };
            std::atomic<int> notesSent { 0 };
            std::atomic<int> notesHeld { 0 };
            std::atomic<int> noteOut { -1 };
            std::atomic<int> droppedEvents { 0 };
            std::atomic<int> badSamples { 0 };
            std::atomic<int> polyStyle { -1 };
            std::atomic<int> polyProfileGen { 0 };   // the profile generation the running POLY state has
        };
        Meters meters;

    private:
        using PolyEngineState = midpluck::poly::PolyEngineState;

        struct PolyHolder
        {
            PolyHolder (double sampleRate, const midpluck::poly::Profile& profile, int generation)
                : rate (sampleRate), gen (generation), state (sampleRate, {}, profile) {}
            double rate;
            int gen;
            PolyEngineState state;
        };

        class PolyBuilder final : public juce::Thread
        {
        public:
            explicit PolyBuilder (GuitarToMidi& o) : juce::Thread ("JamRack POLY builder"), owner (o) {}
            void run() override;

        private:
            GuitarToMidi& owner;
        };

        void timerCallback() override;

        void requestPolyBuild();
        void installPolyState (bool emit) noexcept;
        bool retire (PolyHolder* h) noexcept;
        void drainRetired();

        midpluck::MonoParams monoParamsNow() const noexcept;
        void applyPolyRule() noexcept;
        void dispatch (const midpluck::EventList& list, int base) noexcept;
        void flushActive (int at) noexcept;
        void flushSilently() noexcept;
        void resetActive() noexcept;
        void resetEngines() noexcept;
        void releaseAll (int at) noexcept;
        void sendWheel (int value, int at) noexcept;

        std::atomic<float>* pGain = nullptr;
        std::atomic<float>* pSens = nullptr;
        std::atomic<float>* pDecay = nullptr;
        std::atomic<float>* pDyn = nullptr;
        std::atomic<float>* pBend = nullptr;
        std::atomic<float>* pRange = nullptr;
        std::atomic<float>* pOctave = nullptr;
        std::atomic<float>* pTranspose = nullptr;
        std::atomic<float>* pMode = nullptr;
        std::atomic<float>* pChannel = nullptr;
        std::atomic<float>* pBypass = nullptr;
        std::atomic<float>* pStyle = nullptr;
        std::atomic<float>* pArp = nullptr;

        std::unique_ptr<midpluck::MonoTracker> mono;
        double monoRate = 0.0;
        midpluck::MonoParams monoApplied;

        PolyHolder* polyCurrent = nullptr;
        std::atomic<PolyHolder*> polyNext { nullptr };
        std::atomic<double> polyWantedRate { 0.0 };
        std::atomic<bool> polyBuildRequested { false };
        std::atomic<bool> polyRebuildNeeded { false };
        PolyBuilder builder { *this };
        std::mutex profileLock;                                   // message thread <-> builder
        std::shared_ptr<const midpluck::poly::Profile> wantedProfile;   // nullptr = generic
        std::atomic<int> wantedGen { 0 };
        std::atomic<bool> capturing { false };
        static constexpr int captureCapacity = 1 << 16;
        juce::AbstractFifo captureFifo { captureCapacity };
        std::vector<float> captureBuf = std::vector<float> (static_cast<size_t> (captureCapacity), 0.0f);
        static constexpr int retireCapacity = 32;
        juce::AbstractFifo retireFifo { retireCapacity };
        PolyHolder* retireSlots[retireCapacity] = {};

        double hostRate = 48000.0;
        int hostBlock = 512;
        double ecoBudgetMs = 0.0;

        std::atomic<bool> shellFlushPending { false };
        std::atomic<bool> engineResetPending { false };
        int activeMode = midpluck::params::modeMono;
        bool wasBypassed = false;
        int curChannel = 1;
        int lastWheel = -1;
        int appliedOctave = 0, appliedTranspose = 0;
        int bendRange = 2;
        midpluck::Sounding sounding;
        juce::MidiBuffer* midiOut = nullptr;
        int blockSamples = 0;

        static constexpr int maxChunk = 512;
        midpluck::EventList events;
        float scratch[maxChunk] = {};

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GuitarToMidi)
    };
}
