// The web app's twelve analog presets (js/audio/presets.js, same order, same
// values) plus "Test click", a prototype-only preset to measure the latency
// with a phone: one bright, very short, percussive tick per note.
#include "Presets.h"

#include <array>
#include <cstring>

namespace jamrack::synth
{
    namespace
    {
        constexpr int count = 13;

        std::array<Patch, count> makePresets()
        {
            std::array<Patch, count> t {};
            int i = 0;
            auto next = [&t, &i] (const char* id, const char* name) -> Patch&
            {
                Patch& p = t[(size_t) i++];
                p = Patch();        // defaultInstance() + defaultSynth()
                p.id = id;
                p.name = name;
                return p;
            };

            {   // Init
                Patch& p = next ("init", "Init");
                p.wave = Wave::sawtooth; p.detune = 7; p.filterCut = 1; p.filterRes = 0;
                p.a = 0.002; p.d = 0.08; p.s = 1; p.r = 0.35;
            }
            {   // Seven detuned saws spread wide: the trance/festival lead.
                Patch& p = next ("supersaw", "Supersaw Lead");
                p.wave = Wave::sawtooth; p.detune = 0; p.filterCut = 0.86; p.filterRes = 0.12;
                p.a = 0.01; p.d = 0.25; p.s = 0.85; p.r = 0.45;
                p.unison = 7; p.uniDetune = 0.32; p.uniSpread = 0.95; p.sub = 0.18; p.drive = 0.22;
            }
            {   // The rave stab: detuned saws, heavy drive and a fast filter sweep.
                Patch& p = next ("hoover", "Hoover");
                p.wave = Wave::sawtooth; p.detune = 0; p.filterCut = 0.62; p.filterRes = 0.42;
                p.a = 0.008; p.d = 0.5; p.s = 0.7; p.r = 0.3;
                p.unison = 5; p.uniDetune = 0.5; p.uniSpread = 0.7; p.osc2 = Wave::square; p.osc2Semi = -12;
                p.osc2Mix = 0.4; p.drive = 0.45; p.fEnvAmt = 0.4; p.fDecay = 0.5; p.fSustain = 0.35;
            }
            {   // Short filter envelope, no sustain: the house/future-bass pluck.
                Patch& p = next ("pluck", "Pluck");
                p.wave = Wave::sawtooth; p.detune = 12; p.filterCut = 0.3; p.filterRes = 0.45;
                p.a = 0.002; p.d = 0.35; p.s = 0; p.r = 0.25;
                p.unison = 3; p.uniDetune = 0.22; p.uniSpread = 0.6; p.fEnvAmt = 0.75; p.fDecay = 0.22; p.fSustain = 0;
                p.drive = 0.15;
            }
            {   // Two heavily detuned saws beating against each other: DnB / dubstep.
                Patch& p = next ("reese", "Reese Bass");
                p.wave = Wave::sawtooth; p.detune = 0; p.filterCut = 0.34; p.filterRes = 0.3;
                p.a = 0.005; p.d = 0.2; p.s = 0.95; p.r = 0.15;
                p.unison = 4; p.uniDetune = 0.55; p.uniSpread = 0.35; p.sub = 0.5; p.subWave = Wave::sine;
                p.drive = 0.4; p.lfoRate = 0.6; p.lfoAmt = 0.25; p.lfoTarget = LfoTarget::filter;
            }
            {   // Almost pure sine with a long tail: the trap/techno low end.
                Patch& p = next ("sub808", "808 Sub");
                p.wave = Wave::sine; p.detune = 0; p.filterCut = 0.28; p.filterRes = 0;
                p.a = 0.004; p.d = 0.6; p.s = 0.6; p.r = 0.7;
                p.unison = 1; p.sub = 0.85; p.subWave = Wave::sine; p.drive = 0.3;
            }
            {   // Squelchy resonant sweep on every note: the TB-303 signature.
                Patch& p = next ("acid", "Acid 303");
                p.wave = Wave::sawtooth; p.detune = 0; p.filterCut = 0.16; p.filterRes = 0.82;
                p.a = 0.003; p.d = 0.3; p.s = 0.25; p.r = 0.12;
                p.unison = 1; p.sub = 0.25; p.drive = 0.5; p.fEnvAmt = 0.8; p.fAttack = 0.002; p.fDecay = 0.28;
                p.fSustain = 0.05; p.glide = 0.06;
            }
            {   // Square sub an octave down against a saw: metallic, aggressive.
                Patch& p = next ("fmbass", "FM Bass");
                p.wave = Wave::sawtooth; p.detune = 4; p.filterCut = 0.4; p.filterRes = 0.25;
                p.a = 0.003; p.d = 0.25; p.s = 0.8; p.r = 0.18;
                p.unison = 2; p.uniDetune = 0.15; p.osc2 = Wave::square; p.osc2Semi = 12; p.osc2Mix = 0.35;
                p.sub = 0.45; p.subWave = Wave::square; p.drive = 0.55;
            }
            {   // Slow attack, wide unison, gentle filter movement.
                Patch& p = next ("dreampad", "Dream Pad");
                p.wave = Wave::sawtooth; p.detune = 0; p.filterCut = 0.5; p.filterRes = 0.1;
                p.a = 0.8; p.d = 1.2; p.s = 0.8; p.r = 1.6;
                p.unison = 5; p.uniDetune = 0.3; p.uniSpread = 1; p.osc2 = Wave::triangle; p.osc2Semi = 12;
                p.osc2Mix = 0.3; p.lfoRate = 0.25; p.lfoAmt = 0.3; p.lfoTarget = LfoTarget::filter;
            }
            {   // LFO swinging the cutoff hard: the dubstep growl.
                Patch& p = next ("wobble", "Wobble");
                p.wave = Wave::sawtooth; p.detune = 0; p.filterCut = 0.35; p.filterRes = 0.6;
                p.a = 0.005; p.d = 0.2; p.s = 0.9; p.r = 0.2;
                p.unison = 3; p.uniDetune = 0.4; p.sub = 0.4; p.drive = 0.5; p.lfoRate = 5.5; p.lfoAmt = 0.85;
                p.lfoTarget = LfoTarget::filter;
            }
            {   // Pure square, no detune, snappy envelope: 8-bit.
                Patch& p = next ("chiptune", "Chiptune");
                p.wave = Wave::square; p.detune = 0; p.filterCut = 1; p.filterRes = 0;
                p.a = 0.001; p.d = 0.06; p.s = 0.7; p.r = 0.08;
                p.unison = 1; p.sub = 0.2; p.subWave = Wave::square;
            }
            {   // Sine stack with a touch of body: mellow electric-piano flavour.
                Patch& p = next ("organ", "Soft Keys");
                p.wave = Wave::sine; p.detune = 5; p.filterCut = 0.78; p.filterRes = 0;
                p.a = 0.006; p.d = 0.5; p.s = 0.55; p.r = 0.4;
                p.unison = 2; p.uniDetune = 0.12; p.osc2 = Wave::triangle; p.osc2Semi = 12; p.osc2Mix = 0.35;
                p.drive = 0.12;
            }
            {   // Prototype only: a bright tick with a 1 ms attack (-20 dB after 27 ms, -40 dB after 63 ms), for the
                // phone latency procedure (plugin/jamrack/README.md): its onset is sharp in a
                // recording, and nothing rings into the next pluck.
                Patch& p = next ("testclick", "Test click");
                p.wave = Wave::square; p.detune = 0; p.filterCut = 1; p.filterRes = 0;
                p.a = 0.001; p.d = 0.012; p.s = 0; p.r = 0.01;
                p.unison = 1; p.osc2 = Wave::sawtooth; p.osc2Semi = 19; p.osc2Mix = 0.6;
                p.level = 2.5;      // about +8 dB: audible next to the strings
            }
            return t;
        }

        const std::array<Patch, count>& table()
        {
            static const std::array<Patch, count> t = makePresets();
            return t;
        }
    }

    int numPresets() noexcept { return count; }

    const Patch& preset (int index) noexcept
    {
        const auto& t = table();
        return t[(size_t) (index < 0 ? 0 : (index >= count ? count - 1 : index))];
    }

    int presetIndex (const char* id) noexcept
    {
        for (int i = 0; i < count; ++i)
            if (std::strcmp (table()[(size_t) i].id, id) == 0)
                return i;
        return -1;
    }
}
