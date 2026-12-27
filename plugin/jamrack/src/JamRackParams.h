// JamRack parameters: MidPluck's 13 (plugin/src/Params.h: same ids, ranges,
// defaults and host texts, in the same order, so that the guitar -> MIDI stage
// behaves exactly as MidPluck), then the sound and MIDI output controls of
// JamRack, then (0.2.0) the rack's 8 module slots and the master section
// (rack/RackParams.h). The ids are stable: hosts store automation and presets
// under them.
//
//   id        label        range / default            effect
//   sound     SOUND        on/off / on                the rack plays (off: muted, MIDI unchanged)
//   level     SYNTH LEVEL  -48..+24 dB / 0 dB         output level of the rack (before the master limiter);
//                                                       0 dB = the web rack's level
//   dry       DRY          0..1 (OFF, -60..0 dB) / 0  the guitar itself in the output (0 = not heard)
//   midiOut   MIDI OUT     on/off / on                the plugin's MIDI output (off: nothing to the host)
//   (0.3.0, after the rack and the master)
//   even      EVEN         on/off / off               every GUITAR note at one velocity (sound and MIDI out;
//                                                       off: MidPluck's velocities); keyboard notes untouched
//   evenVel   EVEN VELOCITY 1..127 / 100              that velocity
//   limiter   LIMITER      on/off / on                the safety limiter at the very end of the output
//   ceiling   CEILING      -24..0 dB / -6 dB          its ceiling (inter-sample peaks included)
// 0.1.0 had a global PRESET (id "preset", the analog patch): 0.2.0 moves it to the
// modules (M1 PRESET...); a 0.1.0 state loads as one ANALOG module with that preset
// (JamRackProcessor::setStateInformation).
#pragma once

#include "Params.h"              // plugin/src: MidPluck's parameters
#include "rack/RackParams.h"
#include "synth/Presets.h"
#if JAMRACK_WITH_LOOPER
 #include "looper/LooperParams.h"
#endif

#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <memory>

namespace jamrack::params
{
    namespace id
    {
        inline constexpr const char* sound = "sound";
        inline constexpr const char* legacyPreset = "preset";    // 0.1.0 only (migrated to M1 PRESET)
        inline constexpr const char* level = "level";
        inline constexpr const char* dry = "dry";
        inline constexpr const char* midiOut = "midiOut";
        // 0.3.0
        inline constexpr const char* even = "even";          // EVEN: every guitar note at one velocity
        inline constexpr const char* evenVel = "evenVel";    // EVEN VELOCITY 1..127 / 100
        inline constexpr const char* limiter = "limiter";    // LIMITER (the safety limiter) on / off
        inline constexpr const char* ceiling = "ceiling";    // CEILING -24..0 dBFS / -6
    }

    inline constexpr float ceilingMinDb = -24.0f, ceilingMaxDb = 0.0f, ceilingDefaultDb = -6.0f;

    /** CEILING text: "-6.0 dB" (0.1 dB grid, reads back exactly). */
    inline juce::String ceilingHostText (float db)
    {
        const float v = std::round (juce::jlimit (ceilingMinDb, ceilingMaxDb, db) * 10.0f) / 10.0f;
        return juce::String (v == 0.0f ? 0.0f : v, 1) + " dB";
    }

    inline float ceilingFromHostText (const juce::String& text)
    {
        const double n = text.trim().retainCharacters ("+-.0123456789").getDoubleValue();
        return juce::jlimit (ceilingMinDb, ceilingMaxDb, (float) n);
    }

    inline constexpr float levelMinDb = -48.0f, levelMaxDb = 24.0f;

    inline juce::StringArray presetChoices()
    {
        juce::StringArray names;
        for (int i = 0; i < synth::numPresets(); ++i)
            names.add (synth::preset (i).name);
        return names;
    }

    /** SYNTH LEVEL text: "+0.0 dB", "-6.0 dB". */
    inline juce::String levelHostText (float db)
    {
        const float v = std::round (juce::jlimit (levelMinDb, levelMaxDb, db) * 10.0f) / 10.0f;
        return (v > 0.0f ? "+" : "") + juce::String (v == 0.0f ? 0.0f : v, 1) + " dB";
    }

    inline float levelFromHostText (const juce::String& text)
    {
        const double n = text.trim().retainCharacters ("+-.0123456789").getDoubleValue();
        return juce::jlimit (levelMinDb, levelMaxDb, (float) n);
    }

    /** DRY text entry: "off" (or "-inf") = 0, otherwise dB ("-6", "-6 dB", "0" = unity); on the
     *  parameter's 0.001 grid. */
    inline float dryFromHostText (const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        if (t.startsWith ("off") || t.startsWith ("-inf") || t.isEmpty())
            return 0.0f;
        const auto digits = t.retainCharacters ("+-.0123456789");
        if (! digits.containsAnyOf ("0123456789"))
            return 0.0f;
        const double db = juce::jlimit (-60.0, 0.0, digits.getDoubleValue());
        return (float) juce::jlimit (0.0, 1.0, std::round (std::pow (10.0, db / 20.0) * 1000.0) / 1000.0);
    }

    /** DRY (a linear gain 0..1) as dB, "OFF" at 0: "-6.0 dB", "-5.72 dB" (the fewest decimals,
     *  1 to 3, that read back to the same 0.001 step). */
    inline juce::String dryHostText (float g)
    {
        g = std::round (juce::jlimit (0.0f, 1.0f, g) * 1000.0f) / 1000.0f;
        if (! (g > 0.0005f))
            return "OFF";
        const float db = 20.0f * std::log10 (g);
        for (int d = 1; d <= 3; ++d)
        {
            const float r = std::round (db * std::pow (10.0f, (float) d)) / std::pow (10.0f, (float) d);
            const auto t = juce::String (r == 0.0f ? 0.0f : r, d) + " dB";
            if (d == 3 || std::abs (dryFromHostText (t) - g) <= 1e-6f)
                return t;
        }
        return {};
    }

    inline float dbToGain (float db) noexcept { return std::pow (10.0f, db / 20.0f); }

    /** A preset by text (tools, migration): a name (any case, or its start: "supersaw",
     *  "dream"), or its number 1..13 ("2" = Supersaw Lead); else Init. */
    inline int presetFromHostText (const juce::String& text)
    {
        const auto t = text.trim();
        const auto names = presetChoices();
        for (int i = 0; i < names.size(); ++i)
            if (names[i].equalsIgnoreCase (t))
                return i;
        if (t.isNotEmpty() && t.containsOnly ("0123456789"))
            return juce::jlimit (0, names.size() - 1, t.getIntValue() - 1);
        for (int i = 0; i < names.size(); ++i)
            if (t.isNotEmpty() && names[i].startsWithIgnoreCase (t))
                return i;
        return 0;
    }

    /** MidPluck's layout, then JamRack's own parameters (after them: MidPluck's keep their indices),
     *  then the rack and the master. */
    inline juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        using namespace juce;
        auto layout = midpluck::params::createLayout();

        layout.add (std::make_unique<AudioParameterBool> (ParameterID { id::sound, 1 }, "SOUND", true));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::level, 1 }, "SYNTH LEVEL",
                                                           NormalisableRange<float> (levelMinDb, levelMaxDb, 0.1f), 0.0f,
                                                           AudioParameterFloatAttributes()
                                                               .withLabel ("dB")
                                                               .withStringFromValueFunction ([] (float v, int) { return levelHostText (v); })
                                                               .withValueFromStringFunction ([] (const String& t) { return levelFromHostText (t); })));
        NormalisableRange<float> dryRange (0.0f, 1.0f, 0.001f);
        dryRange.setSkewForCentre (0.25f);     // the middle of the knob = -12 dB
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::dry, 1 }, "DRY", dryRange, 0.0f,
                                                           AudioParameterFloatAttributes()
                                                               .withStringFromValueFunction ([] (float v, int) { return dryHostText (v); })
                                                               .withValueFromStringFunction ([] (const String& t) { return dryFromHostText (t); })));
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { id::midiOut, 1 }, "MIDI OUT", true));
        rack::addLayout (layout);
        // 0.3.0: EVEN (guitar notes at one velocity, off: MidPluck's MIDI) and the safety limiter
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { id::even, 4 }, "EVEN", false));
        layout.add (std::make_unique<midpluck::params::SteppedInt> (ParameterID { id::evenVel, 4 }, "EVEN VELOCITY", 1, 127, 100));
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { id::limiter, 4 }, "LIMITER", true));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::ceiling, 4 }, "CEILING",
                                                           NormalisableRange<float> (ceilingMinDb, ceilingMaxDb, 0.1f), ceilingDefaultDb,
                                                           AudioParameterFloatAttributes()
                                                               .withLabel ("dB")
                                                               .withStringFromValueFunction ([] (float v, int) { return ceilingHostText (v); })
                                                               .withValueFromStringFunction ([] (const String& t) { return ceilingFromHostText (t); })));
       #if JAMRACK_WITH_LOOPER
        // the app only (stage B): the looper tracks' instruments, the looper, the metronome
        looper::params::addTrackInstruments (layout);
        looper::params::addLayout (layout);
       #endif
        return layout;
    }
}
