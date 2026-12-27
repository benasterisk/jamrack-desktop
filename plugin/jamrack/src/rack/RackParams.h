// JamRack 0.2.0: the parameters of the rack (8 module slots) and of the master
// section, added after MidPluck's 13 and the 0.1.0 sound / MIDI controls
// (JamRackParams.h). Module k (1..8) owns the ids "m<k>_<name>" and the host
// names "M<k> <NAME>": slot k is the k-th card of the rack, top to bottom.
// Reordering or removing a module moves the VALUES between slots (the message
// thread copies them, see JamRackProcessor::moveModule), so "M1 VOLUME" is
// always the first card's volume.
//
//   per module (web field)           range / default            host text
//   engine    ENGINE (engine)        ANALOG | GM | SFZ / GM     the choice name
//   preset    PRESET (preset)        13 analog presets / Init   the preset name
//   gmSound   GM SOUND (instrument)  128 GM + 9 kits / piano    "Grand piano", "Drums: Standard"
//   gmFont    GM FONT                GeneralUser (GS) | MuseScore (General) | File / GeneralUser
//   sfzBank   SFZ BANK (sfzUrl)      808 Kit | Analog Drums | Synth Basses | File / 808 Kit
//   volume    VOLUME (volume)        0..1 / 0.8 (gain v^2)      0..100
//   pan       PAN (pan)              -1..1 / 0                  L50..C..R50
//   octave    OCTAVE (octave)        -3..3 / 0
//   transpose TRANSPOSE (transpose)  -12..12 / 0
//   lowKey    LOW KEY (rangeLo)      21..108 / 21 (A0)          note name
//   highKey   HIGH KEY (rangeHi)     21..108 / 108 (C8)         note name
//   attack    ATTACK (adsr.a)        1 ms..3 s log / 2 ms
//   decay     DECAY (adsr.d)         10 ms..3 s log / 80 ms
//   sustain   SUSTAIN (adsr.s)       0..1 / 1                   0..100
//   release   RELEASE (adsr.r)       20 ms..5 s log / 350 ms
//   cutoff    CUTOFF (filterCut)     0..1 (40 Hz..18 kHz) / 1   Hz
//   reso      RESO (filterRes)       0..1 / 0                   0..100
//   reverb    REVERB (revSend)       0..1 / 0.25                0..100
//   delay     DELAY (delSend)        0..1 / 0                   0..100
//   mute      MUTE (mute), solo SOLO (solo), play PLAY (keyboardOn, on)
//   repeat    REPEAT (repeatOn) off, repeatDiv REPEAT DIV (repeatDiv) 1/4 1/8 1/8T 1/16 1/16T 1/32 / 1/16
//   master: masterVol MASTER VOLUME 0..1 / 0.85, revDecay REVERB DECAY 0.3..8 s / 2.2 s,
//           delTime DELAY TIME 60 ms..1.5 s / 350 ms, delFb DELAY FEEDBACK 0..0.85 / 0.35,
//           tempo TEMPO 30..300 BPM / 100 (note repeat when the host gives no tempo: the app;
//           the stage-B metronome drives it)
#pragma once

#include "Params.h"              // plugin/src: SteppedInt
#include "gm/GmHost.h"
#include "sfz/SfzBank.h"
#include "synth/Presets.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <memory>

namespace jamrack::rack
{
    constexpr int maxModules = 8;

    // The app (JAMRACK_WITH_LOOPER, stage B) adds one instrument per looper track after the
    // modules: slots maxModules..numSlots-1, ids "t<k>_<name>", GM channels 8..13. The VST3
    // plugins have none (numSlots == maxModules: their parameters are 0.2.0's).
   #if JAMRACK_WITH_LOOPER
    constexpr int numTracks = 6;
   #else
    constexpr int numTracks = 0;
   #endif
    constexpr int numSlots = maxModules + numTracks;

    enum Engine : int { engineAnalog = 0, engineGm = 1, engineSfz = 2 };

    enum SlotParam : int
    {
        pEngine, pPreset, pGmSound, pGmFont, pSfzBank, pVolume, pPan, pOctave, pTranspose, pLowKey, pHighKey,
        pAttack, pDecay, pSustain, pRelease, pCutoff, pReso, pReverb, pDelay, pMute, pSolo, pPlay, pRepeat,
        pRepeatDiv, numSlotParams
    };

    inline const char* slotParamKey (int p) noexcept
    {
        static const char* const keys[numSlotParams] = {
            "engine", "preset", "gmSound", "gmFont", "sfzBank", "volume", "pan", "octave", "transpose", "lowKey",
            "highKey", "attack", "decay", "sustain", "release", "cutoff", "reso", "reverb", "delay", "mute", "solo",
            "play", "repeat", "repeatDiv"
        };
        return keys[p];
    }

    inline const char* slotParamLabel (int p) noexcept
    {
        static const char* const labels[numSlotParams] = {
            "ENGINE", "PRESET", "GM SOUND", "GM FONT", "SFZ BANK", "VOLUME", "PAN", "OCTAVE", "TRANSPOSE", "LOW KEY",
            "HIGH KEY", "ATTACK", "DECAY", "SUSTAIN", "RELEASE", "CUTOFF", "RESO", "REVERB", "DELAY", "MUTE", "SOLO",
            "PLAY", "REPEAT", "REPEAT DIV"
        };
        return labels[p];
    }

    /** "m3_volume" for slot 2 (0-based); a looper track's instrument (app): "t1_volume" for slot 8. */
    inline juce::String slotParamId (int slot, int p)
    {
        if (slot >= maxModules)
            return "t" + juce::String (slot - maxModules + 1) + "_" + slotParamKey (p);
        return "m" + juce::String (slot + 1) + "_" + slotParamKey (p);
    }
    inline juce::String slotParamName (int slot, int p)
    {
        if (slot >= maxModules)
            return "T" + juce::String (slot - maxModules + 1) + " " + slotParamLabel (p);
        return "M" + juce::String (slot + 1) + " " + slotParamLabel (p);
    }

    namespace master
    {
        inline constexpr const char* volume = "masterVol";
        inline constexpr const char* revDecay = "revDecay";
        inline constexpr const char* delTime = "delTime";
        inline constexpr const char* delFb = "delFb";
        inline constexpr const char* tempo = "tempo";
    }

    // ---- choices
    inline juce::StringArray engineChoices() { return { "ANALOG", "GM", "SFZ" }; }

    inline juce::StringArray presetChoices()
    {
        juce::StringArray names;
        for (int i = 0; i < synth::numPresets(); ++i)
            names.add (synth::preset (i).name);
        return names;
    }

    inline juce::StringArray gmSoundChoices()
    {
        juce::StringArray names;
        for (int i = 0; i < gm::numSounds(); ++i)
            names.add (juce::String (gm::soundName (i)));
        return names;
    }

    inline juce::StringArray gmFontChoices()
    {
        return { "GeneralUser", "MuseScore", "File" };     // short: they show in the module's LCD
    }

    /** The built-in SFZ banks, then "File" (a .sfz chosen on disk). */
    inline juce::StringArray sfzBankChoices()
    {
        juce::StringArray names;
        for (int i = 0; i < sfz::numBuiltinBanks(); ++i)
            names.add (sfz::builtinBank (i).name);
        names.add ("File");
        return names;
    }
    inline int sfzFileChoice() noexcept { return sfz::numBuiltinBanks(); }

    inline juce::StringArray repeatDivChoices() { return { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32" }; }
    /** Fraction of a quarter note per division (js/main.js REP_FRAC). */
    inline double repeatFraction (int div) noexcept
    {
        static const double frac[6] = { 1.0, 1.0 / 2.0, 1.0 / 3.0, 1.0 / 4.0, 1.0 / 6.0, 1.0 / 8.0 };
        return frac[div < 0 ? 0 : (div > 5 ? 5 : div)];
    }

    /** js/audio/instance.js MAKEUP_DB: analog 0, sfz +6 (the web's values); GM (FluidSynth,
     *  synth.gain 1): +3 dB, measured so that a GeneralUser GS piano triad has the RMS of the
     *  analog Init triad (jamrack_tests levels, README). */
    inline double makeupDb (int engine) noexcept
    {
        switch (engine)
        {
            case engineSfz: return 6.0;
            case engineGm:  return 3.0;
            default:        return 0.0;
        }
    }

    // ---- texts. Every host text reads back to exactly the value it was made from (the
    // parameter's grid: 0.001 for the linear ones, 0.1 ms for the times), as MidPluck's do:
    // hosts and vst3_probe --state-test rely on it. The fewest decimals that do it are used.

    /** The fewest decimals (0..maxDecimals) for which parse (format (v, d)) == v. */
    template <typename Format, typename Parse>
    juce::String exactText (float v, Format format, Parse parse, int maxDecimals = 4)
    {
        for (int d = 0; d < maxDecimals; ++d)
        {
            const auto t = format (v, d);
            if (std::abs (parse (t) - v) <= 1e-6f)
                return t;
        }
        return format (v, maxDecimals);
    }

    /** The 0.001 grid of the linear parameters, from `start`. */
    inline float onGrid (float v, float start = 0.0f) { return start + std::round ((v - start) * 1000.0f) / 1000.0f; }

    /** The 0.1 ms grid of the times (logRange's snap). */
    inline float onTimeGrid (float v) { return std::round (v * 10000.0f) / 10000.0f; }

    inline juce::String noteName (int midi)
    {
        static const char* const names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        midi = juce::jlimit (0, 127, midi);
        return juce::String (names[midi % 12]) + juce::String (midi / 12 - 1);
    }

    inline int noteFromText (const juce::String& text, int fallback)
    {
        const auto t = text.trim();
        if (t.containsOnly ("0123456789") && t.isNotEmpty())
            return t.getIntValue();
        for (int m = 0; m < 128; ++m)
            if (noteName (m).equalsIgnoreCase (t))
                return m;
        return fallback;
    }

    inline float secondsFromText (const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        const double n = t.retainCharacters ("+-.0123456789").getDoubleValue();
        return onTimeGrid ((float) (t.endsWith ("ms") ? n / 1000.0 : n));
    }

    /** "51 ms", "51.2 ms", "1.25 s" (0.1 ms precision when needed). */
    inline juce::String secondsText (float v)
    {
        v = onTimeGrid (v);
        return exactText (v, [] (float x, int d)
                          {
                              return x < 1.0f ? juce::String (x * 1000.0f, d) + " ms" : juce::String (x, d + 2) + " s";
                          },
                          secondsFromText, 3);
    }

    inline float percentFromText (const juce::String& t) { return onGrid ((float) (t.retainCharacters ("+-.0123456789").getDoubleValue() / 100.0)); }

    /** 0..1 as 0..100 ("72", "72.3"). */
    inline juce::String percentText (float v)
    {
        v = onGrid (v);
        return exactText (v, [] (float x, int d) { return juce::String (x * 100.0f, d); }, percentFromText, 2);
    }

    inline float panFromText (const juce::String& text)
    {
        const auto t = text.trim().toUpperCase();
        if (t.startsWith ("C")) return 0.0f;
        const float n = (float) t.retainCharacters (".0123456789").getDoubleValue() / 50.0f;
        return onGrid (juce::jlimit (-1.0f, 1.0f, t.startsWith ("L") ? -n : (t.startsWith ("R") ? n : (float) t.getDoubleValue())), -1.0f);
    }

    /** "C", "L25", "R16.05" (the web's L/R x 50). */
    inline juce::String panText (float v)
    {
        v = onGrid (v, -1.0f);
        if (v == 0.0f) return "C";
        return exactText (v, [] (float x, int d) { return (x < 0 ? "L" : "R") + juce::String (std::abs (x) * 50.0f, d); },
                          panFromText, 3);
    }

    inline float cutFromText (const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        double hz = t.retainCharacters (".0123456789").getDoubleValue();
        if (t.contains ("k")) hz *= 1000.0;
        if (hz <= 1.0) return onGrid ((float) juce::jlimit (0.0, 1.0, hz));      // a 0..1 value typed as is
        return onGrid ((float) juce::jlimit (0.0, 1.0, std::log (hz / 40.0) / std::log (450.0)));
    }

    /** CUTOFF (0..1, log 40 Hz..18 kHz) in Hz: "690 Hz", "2.13 kHz". */
    inline juce::String hzText (float cut)
    {
        cut = onGrid (cut);
        return exactText (cut, [] (float x, int d)
                          {
                              const double hz = 40.0 * std::pow (450.0, (double) x);
                              return hz < 1000.0 ? juce::String (hz, d) + " Hz" : juce::String (hz / 1000.0, d + 1) + " kHz";
                          },
                          cutFromText, 3);
    }

    /** min..max with a logarithmic knob (min x (max / min)^x), snapped to 1e-4 of a second. */
    inline juce::NormalisableRange<float> logRange (float lo, float hi)
    {
        return juce::NormalisableRange<float> (
            lo, hi,
            [] (float a, float b, float x) { return a * std::pow (b / a, juce::jlimit (0.0f, 1.0f, x)); },
            [] (float a, float b, float v) { return std::log (juce::jlimit (a, b, v) / a) / std::log (b / a); },
            [] (float a, float b, float v) { return juce::jlimit (a, b, std::round (v * 10000.0f) / 10000.0f); });
    }

    //==============================================================================
    /** The default values of one slot's parameters (a rack module: 0.2.0's). */
    struct SlotDefaults
    {
        int engine = engineGm, preset = 0, gmSound = 0, gmFont = gm::fontGeneralUser, sfzBank = 0;
        float volume = 0.8f, pan = 0.0f;
        int octave = 0, transpose = 0, lowKey = 21, highKey = 108;
        float attack = 0.002f, decay = 0.08f, sustain = 1.0f, release = 0.35f, cutoff = 1.0f, reso = 0.0f;
        float reverb = 0.25f, delay = 0.0f;
        bool mute = false, solo = false, play = true, repeat = false;
        int repeatDiv = 3;
    };

    /** The 24 parameters of slot `s` (ParameterID version `version`), appended to `layout`. */
    inline void addSlotParams (juce::AudioProcessorValueTreeState::ParameterLayout& layout, int s, const SlotDefaults& d,
                               int version = 2)
    {
        using namespace juce;
        using midpluck::params::SteppedInt;
        const auto floatAttr = [] (auto toText, auto fromText)
        {
            return AudioParameterFloatAttributes()
                .withStringFromValueFunction ([toText] (float v, int) { return toText (v); })
                .withValueFromStringFunction ([fromText] (const String& t) { return fromText (t); });
        };
        const auto lin = [] (float lo, float hi, float step) { return NormalisableRange<float> (lo, hi, step); };

        const auto pid = [s, version] (int p) { return ParameterID { slotParamId (s, p), version }; };
        const auto nm = [s] (int p) { return slotParamName (s, p); };
        const auto choice = [&] (int p, const StringArray& names, int def)
        {
            layout.add (std::make_unique<AudioParameterChoice> (pid (p), nm (p), names, def));
        };
        choice (pEngine, engineChoices(), d.engine);
        choice (pPreset, presetChoices(), d.preset);
        choice (pGmSound, gmSoundChoices(), d.gmSound);
        choice (pGmFont, gmFontChoices(), d.gmFont);
        choice (pSfzBank, sfzBankChoices(), d.sfzBank);
        layout.add (std::make_unique<AudioParameterFloat> (pid (pVolume), nm (pVolume), lin (0, 1, 0.001f), d.volume,
                                                           floatAttr (percentText, percentFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pPan), nm (pPan), lin (-1, 1, 0.001f), d.pan,
                                                           floatAttr (panText, panFromText)));
        layout.add (std::make_unique<SteppedInt> (pid (pOctave), nm (pOctave), -3, 3, d.octave));
        layout.add (std::make_unique<SteppedInt> (pid (pTranspose), nm (pTranspose), -12, 12, d.transpose));
        const auto noteAttr = AudioParameterIntAttributes()
                                  .withStringFromValueFunction ([] (int v, int) { return noteName (v); })
                                  .withValueFromStringFunction ([] (const String& t) { return noteFromText (t, 60); });
        layout.add (std::make_unique<SteppedInt> (pid (pLowKey), nm (pLowKey), 21, 108, d.lowKey, noteAttr));
        layout.add (std::make_unique<SteppedInt> (pid (pHighKey), nm (pHighKey), 21, 108, d.highKey, noteAttr));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pAttack), nm (pAttack), logRange (0.001f, 3.0f), d.attack,
                                                           floatAttr (secondsText, secondsFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pDecay), nm (pDecay), logRange (0.01f, 3.0f), d.decay,
                                                           floatAttr (secondsText, secondsFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pSustain), nm (pSustain), lin (0, 1, 0.001f), d.sustain,
                                                           floatAttr (percentText, percentFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pRelease), nm (pRelease), logRange (0.02f, 5.0f), d.release,
                                                           floatAttr (secondsText, secondsFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pCutoff), nm (pCutoff), lin (0, 1, 0.001f), d.cutoff,
                                                           floatAttr (hzText, cutFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pReso), nm (pReso), lin (0, 1, 0.001f), d.reso,
                                                           floatAttr (percentText, percentFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pReverb), nm (pReverb), lin (0, 1, 0.001f), d.reverb,
                                                           floatAttr (percentText, percentFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (pid (pDelay), nm (pDelay), lin (0, 1, 0.001f), d.delay,
                                                           floatAttr (percentText, percentFromText)));
        layout.add (std::make_unique<AudioParameterBool> (pid (pMute), nm (pMute), d.mute));
        layout.add (std::make_unique<AudioParameterBool> (pid (pSolo), nm (pSolo), d.solo));
        layout.add (std::make_unique<AudioParameterBool> (pid (pPlay), nm (pPlay), d.play));
        layout.add (std::make_unique<AudioParameterBool> (pid (pRepeat), nm (pRepeat), d.repeat));
        choice (pRepeatDiv, repeatDivChoices(), d.repeatDiv);
    }

    /** The rack's and the master's parameters, appended to `layout`. */
    inline void addLayout (juce::AudioProcessorValueTreeState::ParameterLayout& layout)
    {
        using namespace juce;
        using midpluck::params::SteppedInt;
        const auto floatAttr = [] (auto toText, auto fromText)
        {
            return AudioParameterFloatAttributes()
                .withStringFromValueFunction ([toText] (float v, int) { return toText (v); })
                .withValueFromStringFunction ([fromText] (const String& t) { return fromText (t); });
        };
        const auto lin = [] (float lo, float hi, float step) { return NormalisableRange<float> (lo, hi, step); };

        for (int s = 0; s < maxModules; ++s)
            addSlotParams (layout, s, SlotDefaults());

        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { master::volume, 2 }, "MASTER VOLUME", lin (0, 1, 0.001f), 0.85f,
                                                           floatAttr (percentText, percentFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { master::revDecay, 2 }, "REVERB DECAY", logRange (0.3f, 8.0f), 2.2f,
                                                           floatAttr (secondsText, secondsFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { master::delTime, 2 }, "DELAY TIME", logRange (0.06f, 1.5f), 0.35f,
                                                           floatAttr (secondsText, secondsFromText)));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { master::delFb, 2 }, "DELAY FEEDBACK", lin (0, 0.85f, 0.001f), 0.35f,
                                                           floatAttr (percentText, percentFromText)));
        layout.add (std::make_unique<SteppedInt> (ParameterID { master::tempo, 2 }, "TEMPO", 30, 300, 100,
                                                  AudioParameterIntAttributes().withLabel ("BPM")));
    }
}
