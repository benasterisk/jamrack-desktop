// JamRack prototype: the analog engine's patch and its factory presets, ported
// from the web app (js/audio/presets.js ANALOG_PRESETS on top of js/state.js
// defaultSynth() and defaultInstance()). A Patch holds what applyPreset()
// leaves in an instance: the instance fields (wave, detune, filterCut,
// filterRes), the amp envelope (adsr) and the synth section (synth.*), with
// the same names, units and defaults as the JavaScript.
//
// JUCE-free (portable: Windows now, Linux later).
#pragma once

namespace jamrack::synth
{
    /** Oscillator shapes of the web engine (OscillatorNode.type), plus "off" for osc 2. */
    enum class Wave : unsigned char { off, sine, square, sawtooth, triangle };

    enum class LfoTarget : unsigned char { filter, pitch, volume };

    struct Patch
    {
        const char* id = "init";
        const char* name = "Init";

        // ---- instance fields (defaultInstance / preset.patch)
        Wave wave = Wave::sawtooth;
        double detune = 7;          // cents; used only without unison (the oscillator is offset by detune / 2)
        double filterCut = 1;       // 0..1 log -> 40 Hz..18 kHz (module filter, and the voice filter's base)
        double filterRes = 0;       // 0..1

        // ---- amp envelope (adsr), seconds / level
        double a = 0.002, d = 0.08, s = 1, r = 0.35;

        // ---- synth section (defaultSynth)
        int unison = 1;             // 1..7 detuned copies of oscillator 1
        double uniDetune = 0.18;    // 0..1 spread between unison voices
        double uniSpread = 0.7;     // 0..1 stereo width of the unison stack
        Wave osc2 = Wave::off;
        double osc2Semi = 0;        // semitones
        double osc2Mix = 0.5;       // 0..1
        double sub = 0;             // 0..1 level of the sub oscillator (one octave down)
        Wave subWave = Wave::sine;  // sine | square
        double fEnvAmt = 0;         // 0..1 how far the filter envelope opens the cutoff (up to 5 octaves)
        double fAttack = 0.005;
        double fDecay = 0.25;
        double fSustain = 0.2;      // 0..1 sustained cutoff level
        double lfoRate = 5;         // Hz
        double lfoAmt = 0;          // 0..1
        LfoTarget lfoTarget = LfoTarget::filter;
        double drive = 0;           // 0..1 waveshaper saturation
        double glide = 0;           // portamento, seconds

        // ---- C++ prototype only
        double level = 1;           // output trim of the preset (the "Test click" is louder)
    };

    /** Number of factory presets (the PRESET parameter's choices, same order). */
    int numPresets() noexcept;

    /** Preset `index`, clamped to the table. */
    const Patch& preset (int index) noexcept;

    /** Index of the preset whose id is `id`, -1 if none. */
    int presetIndex (const char* id) noexcept;
}
