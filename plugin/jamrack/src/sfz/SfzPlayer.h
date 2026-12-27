// JamRack SFZ engine, part 3: the player of one rack module (engine SFZ), a C++
// port of js/audio/sfz/index.js SfzPlayer and js/audio/sfz/voice.js SfzVoice.
//
// One region = one voice: sample (4-point Hermite interpolation, any file rate)
// -> [filter if the region has a cutoff] -> amp envelope x velocity gain ->
// [pan if the region has one] -> added to the module buffers. A note may start
// several voices (velocity layers, crossfades); they are grouped by note as in
// the JavaScript. Kept from the web player: round robin per (group, key),
// keyswitches (sw_last / sw_default), choke groups (group / off_by, off_mode),
// one_shot (note-off ignored), loop_continuous / loop_sustain / WAV loops,
// release-triggered regions (velocity 64), the same note struck again releases
// its previous voices, the sustain pedal holds note-offs (js Instrument
// .sfzSustained), the module's pitch bend (detune, 10 ms glide).
// Differences: ampeg_delay keeps the voice silent (the web's gain node is at 1
// before its first event); the voice fades out over 3 ms at its stop time
// instead of a hard stop; `end` is ignored as in the web player.
//
// Real time: no allocation, no lock; 64 voices per module (the oldest
// releasing voice, else the oldest, is taken when they are all busy). The bank
// is a raw pointer: rack/Rack.cpp guarantees it outlives every voice that uses
// it (each voice remembers its own bank, see usesBank).
//
// JUCE-free.
#pragma once

#include "SfzBank.h"

#include <cstdint>

namespace jamrack::sfz
{
    class Player
    {
    public:
        static constexpr int maxVoices = 64;

        void prepare (double hostRate) noexcept;
        void reset() noexcept;

        /** The bank new notes use (nullptr = silent). Voices already sounding keep theirs. */
        void setBank (const Bank* b) noexcept;
        const Bank* getBank() const noexcept { return bank; }
        bool ready() const noexcept { return bank != nullptr && bank->ok(); }

        /** True when this note selects an articulation instead of playing. */
        bool isKeyswitchNote (int note) const noexcept;

        void noteOn (int note, int velocity) noexcept;      // velocity 1..127
        void noteOff (int note) noexcept;
        void setSustain (bool down) noexcept;
        void setBendCents (double cents) noexcept { bendTarget = cents; }

        /** immediate: every voice choked (4 ms); else the held ones released (60 ms). */
        void allNotesOff (bool immediate) noexcept;

        /** Renders n samples, ADDED to left / right. */
        void render (float* left, float* right, int n) noexcept;

        int activeVoices() const noexcept;
        bool isSilent() const noexcept { return activeVoices() == 0; }
        /** True while a voice still plays a sample of `b`. */
        bool usesBank (const Bank* b) const noexcept;

    private:
        enum class Stage : unsigned char { idle, wait, delay, attack, hold, decay, release, fade };

        struct Biquad
        {
            double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
            double x1[2] = {}, x2[2] = {}, y1[2] = {}, y2[2] = {};
            double process (int ch, double x) noexcept
            {
                const double y = b0 * x + b1 * x1[ch] + b2 * x2[ch] - a1 * y1[ch] - a2 * y2[ch];
                x2[ch] = x1[ch]; x1[ch] = x;
                y2[ch] = y1[ch]; y1[ch] = y;
                return y;
            }
        };

        struct Voice
        {
            Stage stage = Stage::idle;
            const Bank* bank = nullptr;
            const Region* region = nullptr;
            const Sample* sample = nullptr;
            int note = 0;
            std::uint64_t age = 0;
            bool inNote = false;        // held by `note` (js active map)
            bool released = false;
            bool oneShot = false, loopSustain = false;
            bool chokeMember = false;   // in js byGroup[region.offBy]
            // playback
            double pos = 0, baseInc = 1, bendCents = 0;
            bool loopOn = false;
            double loopStart = 0, loopEnd = 0;
            // envelope (gain)
            double level = 0, peak = 0, sustainLevel = 0;
            long long waitLeft = 0, stageLeft = 0, stopLeft = -1;
            double attackStep = 0, decayCoef = 0, releaseCoef = 0, fadeStep = 0;
            // filter, pan
            bool filtered = false;
            Biquad filter;
            bool panned = false;
            float gainL = 1, gainR = 1;       // mono source pan, or stereo-panner gains
            float crossL = 0, crossR = 0;     // stereo source: R into L / L into R
        };

        Voice* allocate() noexcept;
        void startVoice (Voice& v, const Region& r, int note, int velocity) noexcept;
        void releaseVoice (Voice& v, double forced) noexcept;
        void chokeVoice (Voice& v, bool fast) noexcept;
        void choke (int group) noexcept;
        void renderVoice (Voice& v, float* left, float* right, int n) noexcept;
        double nextRandom() noexcept;

        double hostRate = 48000.0, bendCoef = 0.0, bendTarget = 0.0;
        const Bank* bank = nullptr;
        SeqState seq;
        bool sustainDown = false;
        bool sustained[128] = {};
        std::uint64_t ageCounter = 0, rng = 0x9E3779B97F4A7C15ull;
        Voice voices[maxVoices];
    };
}
