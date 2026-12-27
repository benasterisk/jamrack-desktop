// JamRack app (stage B): the parameters of the looper, its six track mixers and the
// metronome. They exist in the APP only (built with JAMRACK_WITH_LOOPER=1): the VST3
// plugins keep the 0.2.0 parameter list. The track INSTRUMENTS use the rack's slot layout
// (rack/RackParams.h, slots maxModules..numSlots-1, ids "t<k>_<name>", names "T<k> ...").
//
//   global        range / default              effect
//   lpBars        1..64 / 4                    LENGTH: the loop in bars (0.4.0; replaces SYNC and MAX
//                                              LENGTH: the loop is bars x beats per bar x the beat)
//   lpAfterRec    REC > PLAY | REC > DUB / PLAY   what a take does after its LENGTH bars
//   lpMon         0..1 / 1                     monitor level of the audio input on an armed AUDIO IN track
//   metMode       NEVER | REC ONLY | REC + PLAY | ALWAYS / REC ONLY   when the click is heard (0.4.0)
//   metVol        0..1 / 0.5                   its volume (the web's metronome gain)
//   metBeats      2..7 / 4                     beats per bar (accent on beat 1)
//   metCountInBars OFF | 1 BAR | 2 BARS / OFF  clicks before a take that starts the transport
//   per track k (1..6), ids "lp<k>_<name>"
//   src           INSTRUMENT | AUDIO IN / INSTRUMENT (track 6: AUDIO IN)
//   vol           0..1 / 0.8 (gain v^2)        the track mixer (the web's defaultTrack)
//   pan           -1..1 / 0
//   cut           0..1 / 1 (40 Hz..18 kHz)     low-pass
//   rev, del      0..1 / 0                     sends to the master reverb and delay
//   mute, solo    off
//   reverse, half off                          playback only
//   fb            0..1 / 1                     overdub feedback (1 = layers never fade)
//   loopStart     off                          (29 October 2026) REC FROM LOOP START: the track's passes start on
//                                              the loop's first bar (REC pressed after it waits for the next cycle)
//                                              and REC ends them there; off: the next bar line, as before
#pragma once

#include "Params.h"              // plugin/src: SteppedInt
#include "rack/RackParams.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace jamrack::looper::params
{
    namespace id
    {
        inline constexpr const char* bars = "lpBars";
        inline constexpr const char* afterRec = "lpAfterRec";
        inline constexpr const char* monitor = "lpMon";
        inline constexpr const char* metMode = "metMode";
        inline constexpr const char* metVol = "metVol";
        inline constexpr const char* metBeats = "metBeats";
        inline constexpr const char* countIn = "metCountInBars";
    }

    enum Source : int { sourceInstrument = 0, sourceAudioIn = 1 };
    enum AfterRec : int { afterPlay = 0, afterDub = 1 };
    enum MetMode : int { metNever = 0, metRecording = 1, metRecPlay = 2, metAlways = 3 };

    inline constexpr int minBars = 1, maxBars = 64, defaultBars = 4;
    /** The LENGTH presets of the window (any value 1..64 with - / +). */
    inline const int barPresets[9] = { 1, 2, 4, 8, 12, 16, 24, 32, 64 };
    inline juce::StringArray sourceChoices() { return { "INSTRUMENT", "AUDIO IN" }; }
    inline juce::StringArray afterRecChoices() { return { "REC > PLAY", "REC > DUB" }; }
    inline juce::StringArray metModeChoices() { return { "NEVER", "REC ONLY", "REC + PLAY", "ALWAYS" }; }
    inline juce::StringArray countInChoices() { return { "OFF", "1 BAR", "2 BARS" }; }

    enum TrackParam : int { tSrc, tVol, tPan, tCut, tRev, tDel, tMute, tSolo, tReverse, tHalf, tFb, tLoopStart, numTrackParams };

    inline const char* trackParamKey (int p) noexcept
    {
        static const char* const keys[numTrackParams] = { "src", "vol", "pan", "cut", "rev", "del", "mute", "solo",
                                                          "reverse", "half", "fb", "loopStart" };
        return keys[p];
    }

    inline const char* trackParamLabel (int p) noexcept
    {
        static const char* const labels[numTrackParams] = { "SOURCE", "LEVEL", "PAN", "CUT", "REV", "DLY", "MUTE", "SOLO",
                                                            "REVERSE", "HALF SPEED", "FEEDBACK", "REC FROM LOOP START" };
        return labels[p];
    }

    /** "lp3_vol" for track 2 (0-based). */
    inline juce::String trackParamId (int track, int p) { return "lp" + juce::String (track + 1) + "_" + trackParamKey (p); }
    inline juce::String trackParamName (int track, int p) { return "LOOP " + juce::String (track + 1) + " " + trackParamLabel (p); }

    /** The track instruments' factory sounds: a bass, a pad, a lead, a piano, drums, the guitar.
     *  VOLUME: 100, but the web's SFZ banks are far louder than the rest (Synth Basses about
     *  17 dB over a GM piano, README): their tracks start lower. */
    struct TrackDefault { int engine; int sound; int octave; int src; float volume; };
    inline TrackDefault trackDefault (int track) noexcept
    {
        static const TrackDefault d[6] = {
            { rack::engineSfz, 2, -1, sourceInstrument, 0.45f },    // 1: SFZ Synth Basses, an octave down
            { rack::engineGm, 48, 0, sourceInstrument, 1.0f },      // 2: GM String ensemble 1 (a pad)
            { rack::engineAnalog, -1, 0, sourceInstrument, 1.0f },  // 3: ANALOG Supersaw Lead
            { rack::engineGm, 0, 0, sourceInstrument, 1.0f },       // 4: GM Grand piano
            { rack::engineSfz, 0, 0, sourceInstrument, 0.6f },      // 5: SFZ 808 Kit
            { rack::engineGm, 25, 0, sourceAudioIn, 1.0f },         // 6: the guitar's own audio (GM steel guitar if switched)
        };
        return d[track < 0 ? 0 : (track > 5 ? 5 : track)];
    }

    /** The six track instruments (rack slots maxModules..), appended to `layout`: the rack's
     *  slot layout with the factory sounds above, VOLUME 100 (the track mixer's LEVEL 80 then
     *  gives a rack module's level; the SFZ tracks lower), no reverb send (the track mixer has
     *  the sends). */
    inline void addTrackInstruments (juce::AudioProcessorValueTreeState::ParameterLayout& layout)
    {
        for (int t = 0; t < rack::numTracks; ++t)
        {
            const auto td = trackDefault (t);
            rack::SlotDefaults d;
            d.engine = td.engine;
            d.volume = td.volume;
            d.reverb = 0.0f;
            d.octave = td.octave;
            if (td.engine == rack::engineAnalog)
            {
                d.preset = synth::presetIndex ("supersaw");
                const auto& pr = synth::preset (d.preset);
                d.attack = (float) pr.a;
                d.decay = (float) pr.d;
                d.sustain = (float) pr.s;
                d.release = (float) pr.r;
                d.cutoff = (float) pr.filterCut;
                d.reso = (float) pr.filterRes;
            }
            else if (td.engine == rack::engineGm)
            {
                d.gmSound = td.sound;
            }
            else
            {
                d.sfzBank = td.sound;
            }
            rack::addSlotParams (layout, rack::maxModules + t, d, 3);
        }
    }

    /** The looper's parameters, appended to `layout` (the app only). */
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
        const auto lin = [] (float lo, float hi) { return NormalisableRange<float> (lo, hi, 0.001f); };
        const int v = 3;

        const int v4 = 4;      // 0.4.0
        layout.add (std::make_unique<SteppedInt> (ParameterID { id::bars, v4 }, "LOOP LENGTH (BARS)", minBars, maxBars, defaultBars));
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { id::afterRec, v4 }, "LOOP AFTER REC", afterRecChoices(), afterPlay));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::monitor, v }, "LOOP INPUT MONITOR", lin (0, 1), 1.0f,
                                                           floatAttr (rack::percentText, rack::percentFromText)));
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { id::metMode, v4 }, "METRONOME", metModeChoices(), metRecording));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { id::metVol, v }, "METRONOME VOLUME", lin (0, 1), 0.5f,
                                                           floatAttr (rack::percentText, rack::percentFromText)));
        layout.add (std::make_unique<SteppedInt> (ParameterID { id::metBeats, v }, "BEATS PER BAR", 2, 7, 4));
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { id::countIn, v4 }, "COUNT-IN", countInChoices(), 0));

        for (int t = 0; t < 6; ++t)
        {
            const auto pid = [t, v] (int p) { return ParameterID { trackParamId (t, p), v }; };
            const auto nm = [t] (int p) { return trackParamName (t, p); };
            layout.add (std::make_unique<AudioParameterChoice> (pid (tSrc), nm (tSrc), sourceChoices(), trackDefault (t).src));
            layout.add (std::make_unique<AudioParameterFloat> (pid (tVol), nm (tVol), lin (0, 1), 0.8f,
                                                               floatAttr (rack::percentText, rack::percentFromText)));
            layout.add (std::make_unique<AudioParameterFloat> (pid (tPan), nm (tPan), lin (-1, 1), 0.0f,
                                                               floatAttr (rack::panText, rack::panFromText)));
            layout.add (std::make_unique<AudioParameterFloat> (pid (tCut), nm (tCut), lin (0, 1), 1.0f,
                                                               floatAttr (rack::hzText, rack::cutFromText)));
            layout.add (std::make_unique<AudioParameterFloat> (pid (tRev), nm (tRev), lin (0, 1), 0.0f,
                                                               floatAttr (rack::percentText, rack::percentFromText)));
            layout.add (std::make_unique<AudioParameterFloat> (pid (tDel), nm (tDel), lin (0, 1), 0.0f,
                                                               floatAttr (rack::percentText, rack::percentFromText)));
            layout.add (std::make_unique<AudioParameterBool> (pid (tMute), nm (tMute), false));
            layout.add (std::make_unique<AudioParameterBool> (pid (tSolo), nm (tSolo), false));
            layout.add (std::make_unique<AudioParameterBool> (pid (tReverse), nm (tReverse), false));
            layout.add (std::make_unique<AudioParameterBool> (pid (tHalf), nm (tHalf), false));
            layout.add (std::make_unique<AudioParameterFloat> (pid (tFb), nm (tFb), lin (0, 1), 1.0f,
                                                               floatAttr (rack::percentText, rack::percentFromText)));
            layout.add (std::make_unique<AudioParameterBool> (pid (tLoopStart), nm (tLoopStart), false));
        }
    }
}
