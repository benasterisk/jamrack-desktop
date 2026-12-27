// MidPluck parameters (docs/plugin-plan.md, contract 3.1). The ids are stable:
// hosts store automation and presets under them, never rename one.
//
//   id         label        range / default            effect
//   gain       GAIN         0.1..10 / 1                multiplies the input before the engines
//   sens       SENS         0..1 / 0.5                 MONO: gate -36..-60 dBFS; no effect in POLY
//   decay      DECAY        0..1 / 0.5                 MONO: note-off 15..45 dB below the peak; POLY fixed (20 dB)
//   dyn        DYN          0..1 / 0.7                 MONO velocity law
//   bend       BEND         on/off / on                MONO: continuous bend or chromatic retrigger
//   range      BEND RANGE   2/12/24/48 semitones / 2   14-bit wheel = 8192 + round(semis / range * 8192), 0..16383
//   octave     OCTAVE       -2..2 / 0                  shift x12
//   transpose  TRANSPOSE    -12..12 / 0                shift in semitones
//   mode       MODE         MONO / POLY (beta) / MONO  engine switch, with flush + reset
//   channel    MIDI CH      1..16 / 1                  output channel
//   bypass     BYPASS       on/off / off               returned by getBypassParameter()
//   style      STYLE        CHORDS / LINES / AUTO / AUTO   POLY note rule (notes.js STYLE): which thresholds
//                                                      decide a note; AUTO picks CHORDS or LINES by itself;
//                                                      no effect in MONO (added in 0.2.0)
//   arpeggio   ARPEGGIO     0..1 in 1/12 steps / 0.5   POLY ARPEGGIO SENS: soft notes over a ringing chord,
//                                                      rise threshold 18 - 12 x dB (OFF at 0, 12 dB at 0.5,
//                                                      6 dB at 1); no effect in MONO (added in 0.2.0)
//
// STYLE and ARPEGGIO come after BYPASS so that the 0.1.0 parameters keep their
// indices; a 0.1.0 state (without them) loads with their defaults
// (MidPluckProcessor::setStateInformation). No value reproduces 0.1.0's POLY
// note rule (rule B), so a 0.1.0 POLY session plays different notes in 0.2.0.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <memory>

namespace midpluck::params
{
    namespace id
    {
        inline constexpr const char* gain = "gain";
        inline constexpr const char* sens = "sens";
        inline constexpr const char* decay = "decay";
        inline constexpr const char* dyn = "dyn";
        inline constexpr const char* bend = "bend";
        inline constexpr const char* range = "range";
        inline constexpr const char* octave = "octave";
        inline constexpr const char* transpose = "transpose";
        inline constexpr const char* mode = "mode";
        inline constexpr const char* channel = "channel";
        inline constexpr const char* bypass = "bypass";
        inline constexpr const char* style = "style";
        inline constexpr const char* arpeggio = "arpeggio";
    }

    enum Mode : int { modeMono = 0, modePoly = 1 };

    /** STYLE choices, in the order of the web card's switch (notes.js STYLES). */
    enum StyleChoice : int { styleChords = 0, styleLines = 1, styleAuto = 2 };

    /** BEND RANGE choices, in semitones (index = the choice parameter's value). */
    inline constexpr int rangeSemis[4] = { 2, 12, 24, 48 };

    inline juce::StringArray rangeChoices() { return { "2", "12", "24", "48" }; }
    inline juce::StringArray modeChoices() { return { "MONO", "POLY (beta)" }; }
    inline juce::StringArray styleChoices() { return { "CHORDS", "LINES", "AUTO" }; }

    /** ARPEGGIO moves in steps of 1/arpSteps, as on the web card (js/state.js
     *  ARP_STEPS): the threshold 18 - 12 x is then always a whole dB (OFF, 17..6 dB). */
    inline constexpr int arpSteps = 12;

    /**
     * A slider value (float) as the double the JS page would hold: the nearest
     * multiple of 1e-6. The float 0.7f is 0.699999988..., the JS default is
     * 0.7; without this the MONO velocity law would differ by an ulp-sized
     * amount from DEFAULT_PARAMS at the default setting.
     */
    inline double sliderValue (float v) noexcept
    {
        return std::round (static_cast<double> (v) * 1e6) / 1e6;
    }

    /**
     * An integer parameter hosts see as stepped. JUCE's AudioParameterInt is not
     * discrete for its VST3 wrapper (stepCount 0): Live would show OCTAVE,
     * TRANSPOSE and MIDI CH as continuous controls and keep unsnapped values.
     * Same ids and linear mapping, so states and automation stay valid.
     */
    class SteppedInt final : public juce::AudioParameterInt
    {
    public:
        using juce::AudioParameterInt::AudioParameterInt;
        bool isDiscrete() const override { return true; }
    };

    /**
     * A float parameter on a fixed grid that hosts see as stepped (ARPEGGIO: 13
     * positions, OFF and 17..6 dB). The step count is given, not derived from the
     * float interval (1 / (1/12.0f) only rounds to 12 by luck).
     */
    class SteppedFloat final : public juce::AudioParameterFloat
    {
    public:
        SteppedFloat (const juce::ParameterID& pid, const juce::String& name, juce::NormalisableRange<float> range,
                      float defaultValue, int numSteps, const juce::AudioParameterFloatAttributes& attributes)
            : juce::AudioParameterFloat (pid, name, range, defaultValue, attributes), steps (numSteps) {}
        bool isDiscrete() const override { return true; }
        int getNumSteps() const override { return steps; }

    private:
        int steps;
    };

    //==============================================================================
    // Parameter text, as hosts show it (automation lanes, parameter lists, text
    // entry). It speaks the units of the plugin face and of the web card: GAIN in
    // dB, SENS / DECAY / DYN from 0 to 100. Only the text changes: the stored
    // values, ranges and defaults are the same, so states and automation stay valid.
    // Every text reads back to exactly the value it was made from (0.01 grid),
    // which hosts and vst3_probe --state-test rely on.

    /** v on the 0.01 grid of the slider parameters (what the parameter stores). */
    inline double onGrid (double v) noexcept { return std::round (v * 100.0) / 100.0; }

    /** GAIN (0.1..10) as dB with the fewest decimals (1 to 3) that read back to the
     *  same 0.01 step: 1 -> "+0.0 dB", 2 -> "+6.0 dB", 1.3 -> "+2.3 dB", 9.99 -> "+19.99 dB". */
    inline juce::String gainHostText (float value)
    {
        const double v = onGrid (juce::jlimit (0.1, 10.0, (double) value));
        const double db = 20.0 * std::log10 (v);
        juce::String s;
        for (int decimals = 1; decimals <= 3; ++decimals)
        {
            s = juce::String (db, decimals);
            if (onGrid (std::pow (10.0, s.getDoubleValue() / 20.0)) == v)
                break;
        }
        if (db >= 0.0 && ! s.startsWithChar ('-'))
            s = "+" + s;
        return s + " dB";
    }

    /** Host text entry for GAIN: dB ("+6", "-3.5 dB"), or a factor when it ends in "x" ("2x"). */
    inline float gainFromHostText (const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        if (t.startsWith ("-inf"))
            return 0.1f;
        const double n = t.retainCharacters ("+-.0123456789").getDoubleValue();
        const double v = t.endsWithChar ('x') ? n : std::pow (10.0, n / 20.0);
        return (float) juce::jlimit (0.1, 10.0, onGrid (v));
    }

    /** SENS / DECAY / DYN (0..1) as 0..100, like the web card (fmtPct). */
    inline juce::String percentHostText (float value)
    {
        return juce::String (juce::roundToInt (juce::jlimit (0.0f, 1.0f, value) * 100.0f));
    }

    /** Host text entry for SENS / DECAY / DYN: 0..100. */
    inline float percentFromHostText (const juce::String& text)
    {
        const double n = text.trim().retainCharacters ("+-.0123456789").getDoubleValue();
        return (float) juce::jlimit (0.0, 1.0, onGrid (n / 100.0));
    }

    /** ARPEGGIO as the double the web page holds: exactly k / 12 (js/state.js
     *  Math.round(a * ARP_STEPS) / ARP_STEPS), whatever float the host stored. */
    inline double arpValue (float v) noexcept
    {
        const double x = std::isfinite (v) ? juce::jlimit (0.0, 1.0, (double) v) : 0.0;
        return std::round (x * arpSteps) / arpSteps;
    }

    /** ARPEGGIO text: "OFF" at 0, else the rise threshold in whole dB ("12 dB" at 0.5,
     *  "6 dB" at 1), as the web card's knob. */
    inline juce::String arpHostText (float value)
    {
        const double s = arpValue (value);
        if (s <= 0.0)
            return "OFF";
        return juce::String (juce::roundToInt (18.0 - 12.0 * s)) + " dB";
    }

    /** Host text entry for ARPEGGIO: "off" (or "0") = OFF, otherwise a threshold in
     *  dB ("9", "9 dB"): 6 dB and below = 1, 18 dB and above = OFF, in between the
     *  nearest step. Text without a number: the default (0.5). */
    inline float arpFromHostText (const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        if (t.startsWith ("off"))
            return 0.0f;
        const auto digits = t.retainCharacters ("+-.0123456789");
        if (! digits.containsAnyOf ("0123456789"))
            return 0.5f;
        const double db = digits.getDoubleValue();
        if (db == 0.0)
            return 0.0f;
        const double s = juce::jlimit (0.0, 1.0, (18.0 - db) / 12.0);
        return (float) (std::round (s * arpSteps) / arpSteps);
    }

    /** Host text entry for STYLE: "chords" / "lines" / "auto" (any case, French
     *  "accords" / "lignes" too) or the index 0 / 1 / 2; anything else is AUTO, as an
     *  unknown style is 'auto' in notes.js. */
    inline int styleFromHostText (const juce::String& text)
    {
        const auto t = text.trim().toLowerCase();
        if (t == "0" || t.startsWith ("ch") || t.startsWith ("acc")) return styleChords;
        if (t == "1" || t.startsWith ("li")) return styleLines;
        return styleAuto;
    }

    inline juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        using namespace juce;
        AudioProcessorValueTreeState::ParameterLayout layout;

        const auto percent = AudioParameterFloatAttributes()
                                 .withStringFromValueFunction ([] (float v, int) { return percentHostText (v); })
                                 .withValueFromStringFunction ([] (const String& t) { return percentFromHostText (t); });

        NormalisableRange<float> gainRange (0.1f, 10.0f, 0.01f);
        gainRange.setSkewForCentre (1.0f);
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::gain, 1 }, "GAIN", gainRange, 1.0f,
                                                           AudioParameterFloatAttributes()
                                                               .withStringFromValueFunction ([] (float v, int) { return gainHostText (v); })
                                                               .withValueFromStringFunction ([] (const String& t) { return gainFromHostText (t); })));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::sens, 1 }, "SENS",
                                                           NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.5f, percent));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::decay, 1 }, "DECAY",
                                                           NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.5f, percent));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::dyn, 1 }, "DYN",
                                                           NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.7f, percent));
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { id::bend, 1 }, "BEND", true));
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { id::range, 1 }, "BEND RANGE", rangeChoices(), 0,
                                                            AudioParameterChoiceAttributes().withLabel ("st")));
        layout.add (std::make_unique<SteppedInt> (ParameterID { id::octave, 1 }, "OCTAVE", -2, 2, 0));
        layout.add (std::make_unique<SteppedInt> (ParameterID { id::transpose, 1 }, "TRANSPOSE", -12, 12, 0,
                                                         AudioParameterIntAttributes().withLabel ("st")));
        // "poly", "POLY (beta)", "1" all select POLY; anything else MONO (host text entry, vst3_probe --param mode=poly)
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { id::mode, 1 }, "MODE", modeChoices(), modeMono,
                                                            AudioParameterChoiceAttributes().withValueFromStringFunction (
                                                                [] (const String& text)
                                                                {
                                                                    const auto t = text.trim().toLowerCase();
                                                                    return (t.startsWith ("poly") || t == "1") ? int (modePoly) : int (modeMono);
                                                                })));
        layout.add (std::make_unique<SteppedInt> (ParameterID { id::channel, 1 }, "MIDI CH", 1, 16, 1));
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { id::bypass, 1 }, "BYPASS", false));

        // 0.2.0: the POLY note rule's two controls (version hint 2: added after 0.1.0)
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { id::style, 2 }, "STYLE", styleChoices(), styleAuto,
                                                            AudioParameterChoiceAttributes().withValueFromStringFunction (
                                                                [] (const String& text) { return styleFromHostText (text); })));
        layout.add (std::make_unique<SteppedFloat> (ParameterID { id::arpeggio, 2 }, "ARPEGGIO",
                                                    NormalisableRange<float> (0.0f, 1.0f, 1.0f / (float) arpSteps), 0.5f, arpSteps + 1,
                                                    AudioParameterFloatAttributes()
                                                        .withStringFromValueFunction ([] (float v, int) { return arpHostText (v); })
                                                        .withValueFromStringFunction ([] (const String& t) { return arpFromHostText (t); })));
        return layout;
    }
}
