// JamRack app (stage B): the metronome's click and beat grid.
//
// The click is the web's (js/audio/metronome.js _click): a square wave, 1900 Hz on beat 1
// (accent) and 1300 Hz on the other beats, its gain ramping linearly from 0 to 0.5 (accent)
// or 0.32 in 1 ms, then exponentially to 0.001 at 50 ms, cut at 70 ms; times the metronome
// volume (the web's metronome gain, 0.5 by default). The square is band-limited (PolyBLEP)
// so that the 1.3 / 1.9 kHz clicks do not alias.
//
// The grid is a frame counter, `clock`: a beat starts where clock % period == 0, beat 1 of
// the bar where (clock / period) % beatsPerBar == 0. The owner (looper/Looper) moves the
// counter (one per frame, every frame) and re-aligns it: to 0 at a count-in, to the loop's
// anchor when the transport restarts. A click starts ON the frame of its beat (its first
// non-zero sample is the frame after: the ramp starts from 0), so its timing error is 0 by
// construction; jamrack_looper_tests metronome checks it from the rendered audio.
//
// Real time, JUCE-free, no allocation.
#pragma once

namespace jamrack::looper
{
    class ClickVoice
    {
    public:
        void prepare (double sampleRate) noexcept;
        void start (bool accent) noexcept;
        /** n samples ADDED to out, times gain. */
        void render (float* out, int n, float gain) noexcept;
        bool isActive() const noexcept { return active; }

    private:
        double sr = 48000.0;
        bool active = false, accent = false;
        long long age = 0;                // samples since the click started
        double phase = 0.0, inc = 0.0;    // square phase 0..1
        double peak = 0.5;
        long long rampEnd = 48, decayEnd = 2400, stopAt = 3360;
        double decayK = 0.0;              // per-sample factor of the exponential ramp
        double env = 0.0;
    };

    class Metronome
    {
    public:
        void prepare (double sampleRate) noexcept { sr = sampleRate > 0 ? sampleRate : 48000.0; voice.prepare (sr); }

        /** The beat in frames for a tempo (rounded to whole frames, as the looper's SYNC). */
        static long long beatFrames (double bpm, double sampleRate) noexcept;

        long long clock = 0;              // frames: the grid position
        long long period = 28800;         // frames per beat (100 BPM at 48 kHz)
        int beatsPerBar = 4;

        /** Is frame `c` of the grid a beat? Its index in the bar (0 = beat 1), or -1. */
        int beatAt (long long c) const noexcept
        {
            if (period <= 0 || c < 0 || c % period != 0)
                return -1;
            return (int) ((c / period) % (beatsPerBar > 0 ? beatsPerBar : 4));
        }

        /** The beat the grid is in (0..beatsPerBar-1). */
        int currentBeat() const noexcept
        {
            if (period <= 0 || clock < 0)
                return 0;
            return (int) ((clock / period) % (beatsPerBar > 0 ? beatsPerBar : 4));
        }

        /**
         * n frames: the clicks of the beats met (audible = true) ADDED to outL / outR (times
         * gain), the clock advanced by n. Returns the number of beats met.
         */
        int render (float* outL, float* outR, int n, bool audible, float gain) noexcept;

        bool isClicking() const noexcept { return voice.isActive(); }

        /** Cuts a sounding click (the metronome switched off). */
        void silence() noexcept { voice = ClickVoice(); voice.prepare (sr); }

    private:
        double sr = 48000.0;
        ClickVoice voice;
    };
}
