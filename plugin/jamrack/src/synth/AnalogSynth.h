// JamRack: the web app's analog engine in C++ (js/audio/instance.js,
// _buildAnalogVoice / noteOn / _release / _stealIfNeeded), one per rack module
// (engine ANALOG). Faithful in spirit, not bit-exact with Web Audio.
//
// Voice (as in the JavaScript):
//   [unison osc 1, panned] --+
//   [osc 2]                  +--> (drive) --> (voice low-pass + its envelope + LFO) --+--> x amp ADSR
//   [sub, one octave down] ----------------------------------------------------------+
// The voices are summed and ADDED to the caller's buffers. What follows them in
// the web instance (module low-pass filterCut / filterRes, volume, pan, mute,
// sends) is the module chain (rack/ModuleChain.h), shared by every engine; the
// master limiter is in rack/MasterBus.h. (0.1.0 had them inside this class.)
//
// The patch: setPatch() gives the module's current sound (the preset's
// oscillator section + the module's ADSR / CUTOFF / RESO knobs, as the web
// instance holds them after applyPreset and the user's tweaks). A voice copies
// the patch at its note-on (changing the preset or a knob never alters a note
// already sounding), except the release time, read when the release starts
// (the web reads s.adsr.r in _release).
//
// Notes are keyed by the INPUT key (the note before the module's octave /
// transpose, as js Instrument.voices is keyed by inputMidi): noteOff (key) finds
// the voice even if OCTAVE moved meanwhile; `note` is the pitch it sounds.
//
// Choices of the port (plugin/jamrack/README.md):
//   - oscillators: PolyBLEP saw and square, PolyBLAMP triangle, sine; all start
//     on the phase Web Audio's do (0, rising), unison voices in phase as in JS;
//   - voice filter: TPT state-variable low-pass (= the bilinear low-pass of a Web
//     Audio BiquadFilterNode, Q in dB as the spec reads it), coefficients at
//     control rate (every 16 samples);
//   - drive: the web curve ((1+k)x)/(1+k|x|), k = 60 x amount (0.025 steps),
//     input clamped to [-1, 1] like a WaveShaperNode, 2x oversampled (crude),
//     then the 1/(1 + 2.2 drive) trim;
//   - tremolo (LFO -> volume) multiplies the envelope (JS adds to the gain);
//   - a released voice fades out over 5 ms at r + 0.1 s (JS cuts it there).
//
// Real time: no allocation, no lock, no exception; fixed pools. 16 voices
// sound at most (maxVoices); a steal fades the stolen voice over 6 ms in one
// of the spare slots. Sample-rate independent. Denormals: the caller runs it
// under juce::ScopedNoDenormals (FTZ / DAZ); voices end below -120 dB.
//
// JUCE-free.
#pragma once

#include "Presets.h"

#include <cstdint>

namespace jamrack::synth
{
    class AnalogSynth
    {
    public:
        static constexpr int maxVoices = 16;    // notes sounding (held or releasing)
        static constexpr int poolSize = 24;     // + slots for voices fading out after a steal
        static constexpr int maxUnison = 7;
        static constexpr int controlRate = 16;  // samples between control updates

        AnalogSynth();

        /** Sets the rate and silences everything. No allocation. */
        void prepare (double sampleRate) noexcept;

        /** Silence now (all voices). */
        void reset() noexcept;

        /** The module's current sound; new notes take it. */
        void setPatch (const Patch& p) noexcept { patch = p; }
        const Patch& getPatch() const noexcept { return patch; }

        /** Pitch bend of every voice, cents (glides there in ~10 ms, as setTargetAtTime 0.01). */
        void setBendCents (double cents) noexcept { bendTarget = cents; }

        /** The sustain pedal (js Instrument.setSustain). */
        void setSustain (bool down) noexcept;

        /** key = input note (0..127, for noteOff), note = the pitch played, velocity 1..127. */
        void noteOn (int key, int note, int velocity) noexcept;
        void noteOff (int key) noexcept;

        /** Releases every note (fast = 6 ms fade instead of each release). */
        void allNotesOff (bool fast) noexcept;

        /** Renders n samples, ADDED to left / right. */
        void render (float* left, float* right, int n) noexcept;

        /** Voices sounding (held, sustained or releasing; fading steals excluded). */
        int activeVoices() const noexcept;
        bool isSilent() const noexcept;

    private:
        enum class Stage : unsigned char { idle, attack, decay, release, kill };

        struct Svf      // TPT state-variable low-pass, one channel
        {
            double ic1 = 0, ic2 = 0;
            double process (double v0, double a1, double a2, double a3) noexcept
            {
                const double v3 = v0 - ic2;
                const double v1 = a1 * ic1 + a2 * v3;
                const double v2 = ic2 + a2 * ic1 + a3 * v3;
                ic1 = 2.0 * v1 - ic1;
                ic2 = 2.0 * v2 - ic2;
                return v2;
            }
        };

        struct Voice
        {
            Stage stage = Stage::idle;
            bool held = false;          // key down (no note-off yet)
            bool sustained = false;     // note-off arrived while the pedal was down
            int key = 60, note = 60;
            std::uint64_t age = 0;      // start order
            Patch p;                    // the sound at note-on

            // oscillators
            int uni = 1;
            bool panned = false;
            double freq = 440.0;        // the note's frequency, Hz
            double cents[maxUnison] = {};
            float panL[maxUnison] = {}, panR[maxUnison] = {};
            double ph[maxUnison] = {}, inc[maxUnison] = {};
            double ph2 = 0, inc2 = 0, phSub = 0, incSub = 0;
            double osc2Gain = 0, subGain = 0;

            // amp envelope
            double peak = 0, env = 0, attackStep = 0, decayCoef = 0, sustainLevel = 0;
            double releaseCoef = 0, killStep = 0;
            long long releaseLeft = 0;  // samples until the release ends (then a 5 ms fade)

            // drive (2x crude oversampling)
            bool useDrive = false;
            double driveK = 0, driveTrim = 1, prevL = 0, prevR = 0;

            // voice filter + its envelope
            bool useFilter = false;
            double fBase = 0, fTop = 0, fSus = 0, fEnv = 0, fAttackLeft = 0, fAttackLen = 0, fDecayCoef = 0;
            double qInv = 1;
            double a1 = 1, a2 = 0, a3 = 0;
            Svf svfL, svfR;

            // LFO
            double lfoPhase = 0, lfoInc = 0, lfoAmt = 0, lfoValue = 0;
            LfoTarget lfoTarget = LfoTarget::filter;

            // pitch: bend (smoothed), glide
            double bendCents = 0;
            double glideSemis0 = 0, glideLeft = 0, glideLen = 0;

            int ctlLeft = 0;            // samples until the next control update
        };

        Voice* allocate() noexcept;
        void startVoice (Voice& v, int key, int note, int velocity) noexcept;
        void releaseVoice (Voice& v, double forcedRelease) noexcept;
        void killVoice (Voice& v) noexcept;
        void stealIfNeeded (const Voice* fresh) noexcept;
        void updateControl (Voice& v) noexcept;
        void renderVoice (Voice& v, float* left, float* right, int n) noexcept;

        double sr = 48000.0;
        double bendCoef = 0.0;          // bend smoothing per control step (setTargetAtTime 10 ms)
        double bendTarget = 0.0;
        bool sustainPedal = false;
        double lastFreq = 0.0;          // glide starts from the previous note (instance-wide, as in JS)
        std::uint64_t ageCounter = 0;
        Patch patch;
        Voice voices[poolSize];
    };
}
