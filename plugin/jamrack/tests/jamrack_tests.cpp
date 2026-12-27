// jamrack_tests: the JamRack 0.2.0 rack's tests, one ctest per group (plugin/CMakeLists.txt):
//
//   jamrack_tests sfz      the SFZ parser (notes, #define, comments, spaced paths, inheritance,
//                          defaults) and every built-in bank: loads, region counts, the opcodes
//                          each uses (one_shot, pitch_keytrack 0, choke groups, round robin,
//                          keyswitches), and every region of every bank renders non-silent audio
//   jamrack_tests routing  js/main.js routeNoteOn / routeNoteOff through the processor: key-range
//                          split, the module's octave / transpose, a note held by two sources,
//                          PLAY off, SFZ keyswitches outside the range, MUTE and SOLO (the web's
//                          rule and the output), the guitar's pitch wheel
//   jamrack_tests repeat   note repeat: first re-strike one division after the note, then every
//                          division, at 60 / 100 / 120 / 174.3 BPM and 1/4, 1/8T, 1/16, 1/32
//                          (within one sample), stops when the note is released
//   jamrack_tests gm       FluidSynth: every one of the 128 GM programs and every drum kit renders
//                          non-silent audio with GeneralUser GS, and with MuseScore General
//   jamrack_tests state    getStateInformation -> setStateInformation into a new instance: every
//                          parameter, the module count and the files; a 0.1.0 state loads as one
//                          ANALOG module with its preset, envelope and filter, no reverb
//
// Exit code 0 when every check passes. The SoundFonts are looked for in JAMRACK_SOUNDFONT_DIR
// (D:/JamRack-app/soundfonts by default) or in the folder given by --soundfonts.

#include "JamRackProcessor.h"
#include "GuitarProfiles.h"
#include "gm/GmHost.h"
#include "sfz/SfzBank.h"
#include <fluidsynth.h>
#include "sfz/SfzParser.h"
#include "sfz/SfzPlayer.h"
#include "ui/Layout.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <functional>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <cstdio>
#include <vector>

namespace
{
    namespace rk = jamrack::rack;
    namespace sfz = jamrack::sfz;
    namespace gm = jamrack::gm;

    int failures = 0, checks = 0;

    void check (bool ok, const juce::String& what)
    {
        ++checks;
        if (! ok)
        {
            ++failures;
            std::printf ("FAIL  %s\n", what.toRawUTF8());
        }
    }

    double rms (const float* x, int n)
    {
        double s = 0.0;
        for (int i = 0; i < n; ++i) s += (double) x[i] * x[i];
        return n > 0 ? std::sqrt (s / n) : 0.0;
    }

    juce::File soundFontDir;

    double centsOff (double f, int note) { return 1200.0 * std::log2 (f / (440.0 * std::pow (2.0, (note - 69) / 12.0))); }

    /** The strongest partial of x between fMin and fMax (Hann-windowed DFT scan, 0.25 Hz steps). */
    double strongestPartial (const float* x, int n, double rate, double fMin, double fMax)
    {
        double bestF = fMin, best = -1.0;
        for (double f = fMin; f <= fMax; f += 0.25)
        {
            double re = 0.0, im = 0.0;
            const double w = 2.0 * 3.14159265358979323846 * f / rate;
            for (int i = 0; i < n; ++i)
            {
                const double win = 0.5 - 0.5 * std::cos (2.0 * 3.14159265358979323846 * i / (n - 1));
                re += x[i] * win * std::cos (w * i);
                im -= x[i] * win * std::sin (w * i);
            }
            const double mag = re * re + im * im;
            if (mag > best) { best = mag; bestF = f; }
        }
        return bestF;
    }

    //==============================================================================
    // SFZ
    int testSfz()
    {
        int note = 0;
        check (sfz::parseNote ("c4", note) && note == 60, "parseNote c4 = 60");
        check (sfz::parseNote ("C#4", note) && note == 61, "parseNote C#4 = 61");
        check (sfz::parseNote ("db-1", note) && note == 1, "parseNote db-1 = 1");
        check (sfz::parseNote ("60", note) && note == 60, "parseNote 60");
        check (sfz::parseNote ("a0", note) && note == 21, "parseNote a0 = 21");
        check (! sfz::parseNote ("h4", note) && ! sfz::parseNote ("", note), "parseNote rejects h4 and empty");

        {
            const auto inst = sfz::parse ("// a comment\n#define $K 40\n<control> default_path=samples\\ note_offset=0\n"
                                          "<global> ampeg_release=0.3 lovel=10\n<group> key=$K volume=-3 // trailing\n"
                                          "<region> sample=My Piano C4.wav tune=12\n<region> sample=b.wav hikey=50 lokey=c3 "
                                          "loop_mode=loop_continuous trigger=release\n<group>\n<region> sample=c.wav\n");
            check (inst.regions.size() == 3, "parse: 3 regions");
            if (inst.regions.size() == 3)
            {
                const auto& a = inst.regions[0];
                check (a.sample == "My Piano C4.wav", "parse: spaced sample path kept (" + juce::String (a.sample) + ")");
                check (a.lokey == 40 && a.hikey == 40 && a.keycenter == 40, "parse: #define + key shorthand");
                check (std::abs (a.volume + 3.0) < 1e-9 && std::abs (a.tune - 12.0) < 1e-9, "parse: group + region opcodes");
                check (std::abs (a.ampeg.release - 0.3) < 1e-9 && a.lovel == 10, "parse: <global> inherited");
                check (sfz::samplePath (a, inst) == "samples/My Piano C4.wav", "parse: default_path with backslash");
                const auto& b = inst.regions[1];
                // the group's key= is inherited and, as in parser.js, the key shorthand wins over lokey / hikey
                check (b.lokey == 40 && b.hikey == 40 && b.keycenter == 40, "parse: an inherited key= wins over lokey / hikey");
                check (b.loopKind == sfz::Region::Loop::continuous && b.triggerKind == sfz::Region::Trigger::release,
                       "parse: loop_mode / trigger kinds");
                const auto& c = inst.regions[2];
                check (c.lokey == 0 && c.hikey == 127 && c.keycenter == 60 && c.volume == 0.0 && c.lovel == 10,
                       "parse: a new <group> resets the group, keeps the global");
                check (std::abs (c.ampeg.release - 0.3) < 1e-9 && c.ampeg.sustain == 1.0, "parse: envelope defaults");
            }
        }
        {
            // velocity curve (sfizz): veltrack 100 at 127 = 1, at 64 ~ (64/127)^2
            sfz::Region r;
            check (std::abs (sfz::regionGain (r, 127) - 1.0) < 1e-9, "regionGain at 127 = 1");
            check (std::abs (sfz::regionGain (r, 64) - std::pow (64.0 / 127.0, 2.0)) < 1e-9, "regionGain at 64 = (64/127)^2");
            r.volume = -6;
            check (std::abs (sfz::regionGain (r, 127) - std::pow (10.0, -0.3)) < 1e-9, "regionGain volume -6 dB");
            sfz::Region k;
            k.keycenter = 60;
            check (std::abs (sfz::pitchRatio (k, 72) - 2.0) < 1e-12, "pitchRatio: an octave up");
            k.keytrack = 0;
            check (std::abs (sfz::pitchRatio (k, 72) - 1.0) < 1e-12, "pitchRatio: pitch_keytrack 0");
        }

        // the built-in banks
        const int expectedRegions[3] = { 19, 11, 18 };
        for (int b = 0; b < sfz::numBuiltinBanks(); ++b)
        {
            auto bank = sfz::Library::instance().loadBuiltin (b);
            const juce::String name (sfz::builtinBank (b).name);
            check (bank != nullptr && bank->ok(), name + ": loads");
            if (bank == nullptr || ! bank->ok())
                continue;
            check ((int) bank->inst.regions.size() == expectedRegions[b],
                   name + ": " + juce::String ((int) bank->inst.regions.size()) + " regions (expected " + juce::String (expectedRegions[b]) + ")");
            check (bank->missingSamples == 0, name + ": every sample decoded");
            for (const auto& r : bank->inst.regions)
                check (r.sampleIndex >= 0 && bank->samples[(size_t) r.sampleIndex].length > 1000, name + ": region sample " + juce::String (r.sample));
            std::printf ("%-13s %2d regions, %2d samples, %.2f MB decoded\n", name.toRawUTF8(), (int) bank->inst.regions.size(),
                         (int) bank->samples.size(), (double) bank->bytes() / (1024.0 * 1024.0));

            // every region renders: play its key at velocity 100 (keyswitches first for the basses)
            sfz::Player player;
            player.prepare (48000.0);
            player.setBank (bank.get());
            int silent = 0, regionIndex = 0;
            for (const auto& r : bank->inst.regions)
            {
                player.allNotesOff (true);
                std::vector<float> l (4800 * 3, 0.0f), rr (4800 * 3, 0.0f);
                player.render (l.data(), rr.data(), 2400);    // the choke ends
                std::fill (l.begin(), l.end(), 0.0f);
                std::fill (rr.begin(), rr.end(), 0.0f);
                if (r.hasSwLast)
                    player.noteOn (r.swLast, 100);              // select its articulation
                const int key = juce::jlimit (r.lokey, r.hikey, r.keycenter);   // never a keyswitch of the bank
                player.noteOn (key, 100);
                player.render (l.data(), rr.data(), 4800);
                const double level = rms (l.data(), 4800);
                if (level < 1e-4)
                {
                    ++silent;
                    std::printf ("  silent: %s region %d (%s)\n", name.toRawUTF8(), regionIndex, r.sample.c_str());
                }
                player.noteOff (key);
                ++regionIndex;
            }
            check (silent == 0, name + ": every region renders audio");
        }
        {
            auto kit = sfz::Library::instance().loadBuiltin (0);   // 808 Kit
            if (kit != nullptr && kit->ok())
            {
                bool oneShot = true, keytrack0 = true;
                int chokers = 0;
                for (const auto& r : kit->inst.regions)
                {
                    oneShot = oneShot && r.loopKind == sfz::Region::Loop::oneShot;
                    keytrack0 = keytrack0 && r.keytrack == 0.0;
                    chokers += r.group == 1 && r.offBy == 1 ? 1 : 0;
                }
                check (oneShot && keytrack0, "808 Kit: one_shot, pitch_keytrack 0 on every region");
                check (chokers == 3, "808 Kit: the three hi-hats choke each other");
            }
            auto drums = sfz::Library::instance().loadBuiltin (1);  // Analog Drums: kick round robin
            if (drums != nullptr && drums->ok())
            {
                sfz::SeqState seq;
                int out[16];
                int seen[3] = {};
                for (int k = 0; k < 6; ++k)
                {
                    const int n = sfz::matchRegions (drums->inst, 36, 100, seq, false, 0.5, out, 16);
                    check (n == 1, "Analog Drums: one kick per hit");
                    if (n == 1)
                        seen[drums->inst.regions[(size_t) out[0]].seqPosition - 1]++;
                }
                check (seen[0] == 2 && seen[1] == 2 && seen[2] == 2, "Analog Drums: 3-way round robin");
            }
            auto basses = sfz::Library::instance().loadBuiltin (2); // Synth Basses: keyswitches C0 / C#0 / D0
            if (basses != nullptr && basses->ok())
                for (const double rate : { 44100.0, 48000.0 })
                    for (const int key : { 40, 48 })
                    {
                        // the Sub articulation (an 808-style sine): its pitch is the note's, at any host rate
                        sfz::Player player;
                        player.prepare (rate);
                        player.setBank (basses.get());
                        player.noteOn (13, 100);
                        player.noteOn (key, 100);
                        std::vector<float> l (8192, 0.0f), r (8192, 0.0f);
                        player.render (l.data(), r.data(), 8192);
                        const double f = strongestPartial (l.data() + 2048, 4096, rate, 30.0, 400.0);
                        const double off = centsOff (f, key);
                        check (std::abs (off) < 15.0, "Synth Basses Sub at " + juce::String (rate, 0) + " Hz: note " + juce::String (key)
                                                          + " plays " + juce::String (f, 1) + " Hz (" + juce::String (off, 1) + " cents)");
                    }
            if (basses != nullptr && basses->ok())
            {
                check (sfz::isKeyswitch (basses->inst, 12) && sfz::isKeyswitch (basses->inst, 14) && ! sfz::isKeyswitch (basses->inst, 40),
                       "Synth Basses: keyswitch range 12..14");
                sfz::SeqState seq;
                int out[16];
                int n = sfz::matchRegions (basses->inst, 40, 100, seq, false, 0.5, out, 16);
                check (n == 1 && basses->inst.regions[(size_t) out[0]].sample.find ("reese") != std::string::npos,
                       "Synth Basses: sw_default = Reese");
                seq.hasKeyswitch = true;
                seq.lastKeyswitch = 13;
                n = sfz::matchRegions (basses->inst, 40, 100, seq, false, 0.5, out, 16);
                check (n == 1 && basses->inst.regions[(size_t) out[0]].sample.find ("sub") != std::string::npos,
                       "Synth Basses: C#0 selects Sub");
            }
        }
        return 0;
    }

    //==============================================================================
    // A processor with a given rack, driven block by block
    struct Rig
    {
        std::unique_ptr<JamRackProcessor> proc = std::make_unique<JamRackProcessor>();
        juce::AudioBuffer<float> buf { 2, 128 };
        juce::MidiBuffer midi;
        double rate = 48000.0;
        int block = 128;

        void set (const juce::String& id, float plain)
        {
            auto* p = proc->apvts.getParameter (id);
            jassert (p != nullptr);
            p->setValueNotifyingHost (p->convertTo0to1 (plain));
        }
        void setSlot (int slot, int param, float plain) { set (rk::slotParamId (slot, param), plain); }

        void prepare()
        {
            proc->setRateAndBufferSizeDetails (rate, block);
            proc->prepareToPlay (rate, block);
            proc->waitForResources (20000);
        }

        /** One block; MIDI events (status, d1, d2, offset) are fed to the plugin's input. */
        double run (std::initializer_list<std::array<int, 4>> events = {})
        {
            buf.clear();
            midi.clear();
            for (const auto& e : events)
                midi.addEvent (juce::MidiMessage ((juce::uint8) e[0], (juce::uint8) e[1], (juce::uint8) e[2]), e[3]);
            proc->processBlock (buf, midi);
            return juce::jmax (rms (buf.getReadPointer (0), block), rms (buf.getReadPointer (1), block));
        }

        double runFor (double seconds)
        {
            double peak = 0.0;
            for (int i = 0; i < (int) (seconds * rate / block); ++i)
                peak = juce::jmax (peak, run());
            return peak;
        }
    };

    int testRouting()
    {
        check (rk::moduleAudible (false, false, false), "audible: plain");
        check (! rk::moduleAudible (true, false, false), "muted: silent");
        check (! rk::moduleAudible (false, false, true), "another module soloed: silent");
        check (rk::moduleAudible (false, true, true), "soloed: audible");
        check (! rk::moduleAudible (true, true, true), "soloed but muted: silent");

        Rig rig;
        rig.set (jamrack::params::id::sound, 1.0f);
        rig.prepare();
        auto& p = *rig.proc;
        check (p.getModuleCount() == 1, "a new instance has one module");
        {
            // the analog Init saw: A3 plays 220 Hz through the module chain
            rig.setSlot (0, rk::pEngine, rk::engineAnalog);
            rig.setSlot (0, rk::pReverb, 0.0f);
            rig.run();
            std::vector<float> out;
            rig.run ({ { 0x90, 57, 100, 0 } });
            for (int b = 0; b < 48; ++b)
            {
                rig.run();
                out.insert (out.end(), rig.buf.getReadPointer (0), rig.buf.getReadPointer (0) + rig.block);
            }
            rig.run ({ { 0x80, 57, 0, 0 } });
            const double f = strongestPartial (out.data() + 1024, 4096, rig.rate, 100.0, 600.0);
            check (std::abs (centsOff (f, 57)) < 15.0, "analog Init: A3 plays " + juce::String (f, 1) + " Hz");
            rig.setSlot (0, rk::pReverb, 0.25f);
        }
        check (p.addModule (rk::engineAnalog), "add an ANALOG module");
        check (p.getModuleCount() == 2, "two modules");
        // split: module 1 plays up to B3, module 2 from C4
        rig.setSlot (0, rk::pEngine, rk::engineAnalog);
        rig.setSlot (0, rk::pHighKey, 59);
        rig.setSlot (1, rk::pLowKey, 60);
        rig.run();
        const auto& rack = p.getRack();
        rig.run ({ { 0x90, 50, 100, 10 } });
        check (rack.soundingNote (0, 50) == 50 && rack.soundingNote (1, 50) == -1, "split: 50 -> module 1 only");
        rig.run ({ { 0x90, 70, 100, 0 } });
        check (rack.soundingNote (1, 70) == 70 && rack.soundingNote (0, 70) == -1, "split: 70 -> module 2 only");
        rig.run ({ { 0x80, 50, 0, 0 }, { 0x80, 70, 0, 5 } });
        check (rack.soundingNote (0, 50) == -1 && rack.soundingNote (1, 70) == -1, "note-offs release");

        // the module's octave and transpose (on top of the note), the range checked on the incoming note
        rig.setSlot (0, rk::pOctave, 1);
        rig.setSlot (0, rk::pTranspose, -2);
        rig.run();
        rig.run ({ { 0x90, 50, 100, 0 } });
        check (rack.soundingNote (0, 50) == 60, "octave +1, transpose -2: 50 plays 60 (got " + juce::String (rack.soundingNote (0, 50)) + ")");
        check (rack.soundingNote (1, 50) == -1, "the range is checked on the incoming note (50 < C4)");
        // a second source holding the same note: one release does not stop it
        rig.run ({ { 0x91, 50, 90, 0 } });
        rig.run ({ { 0x80, 50, 0, 0 } });
        check (rack.soundingNote (0, 50) == 60, "held by two sources: the first release keeps it");
        rig.run ({ { 0x81, 50, 0, 0 } });
        check (rack.soundingNote (0, 50) == -1, "held by two sources: the second release stops it");
        rig.setSlot (0, rk::pOctave, 0);
        rig.setSlot (0, rk::pTranspose, 0);

        // PLAY off: the module ignores the notes
        rig.setSlot (1, rk::pPlay, 0);
        rig.run();
        rig.run ({ { 0x90, 72, 100, 0 } });
        check (rack.soundingNote (1, 72) == -1, "PLAY off: no note");
        rig.run ({ { 0x80, 72, 0, 0 } });
        rig.setSlot (1, rk::pPlay, 1);

        // SFZ keyswitches pass whatever the range (Synth Basses, range from E2)
        rig.setSlot (1, rk::pEngine, rk::engineSfz);
        rig.setSlot (1, rk::pSfzBank, 2);
        rig.setSlot (1, rk::pLowKey, 40);
        p.waitForResources (10000);
        rig.run();
        rig.run ({ { 0x90, 13, 100, 0 } });
        check (rack.soundingNote (1, 13) == 13, "SFZ keyswitch C#0 outside the range reaches the bank");
        check (rack.soundingNote (0, 13) == -1 || rack.soundingNote (0, 13) == 13, "module 1 (from A0... B3) may play it too");
        rig.run ({ { 0x80, 13, 0, 0 } });
        rig.setSlot (1, rk::pEngine, rk::engineAnalog);
        rig.setSlot (1, rk::pLowKey, 60);

        // SOLO / MUTE on the output: module 1 plays 50; module 2 soloed -> silence (no reverb send:
        // a reverb tail goes on after a mute, on the web too)
        rig.setSlot (0, rk::pReverb, 0.0f);
        rig.setSlot (1, rk::pReverb, 0.0f);
        rig.runFor (3.0);
        rig.run ({ { 0x90, 50, 110, 0 } });
        const double alone = rig.runFor (0.3);
        check (alone > 1e-3, "module 1 sounds (rms " + juce::String (alone, 5) + ")");
        rig.setSlot (1, rk::pSolo, 1);
        rig.runFor (0.1);
        const double soloed = rig.runFor (0.2);
        check (soloed < alone * 0.02, "module 2 soloed: module 1 silent (rms " + juce::String (soloed, 6) + ")");
        rig.setSlot (1, rk::pSolo, 0);
        rig.setSlot (0, rk::pMute, 1);
        rig.runFor (0.1);
        const double muted = rig.runFor (0.2);
        check (muted < alone * 0.02, "module 1 muted: silent (rms " + juce::String (muted, 6) + ")");
        rig.setSlot (0, rk::pMute, 0);
        rig.runFor (0.1);
        const double back = rig.runFor (0.2);
        check (back > alone * 0.2, "unmuted: the held note is heard again, as on the web (rms " + juce::String (back, 5) + ")");
        rig.run ({ { 0x80, 50, 0, 0 } });

        // removal and reorder keep slot k = card k
        check (p.moveModule (1, -1), "move module 2 up");
        check ((int) p.slotParam (0, rk::pLowKey).convertFrom0to1 (p.slotParam (0, rk::pLowKey).getValue()) == 60,
               "moved: module 1 now has LOW KEY C4");
        check (p.removeModule (0), "remove module 1");
        check (p.getModuleCount() == 1 && (int) p.slotParam (0, rk::pHighKey).convertFrom0to1 (p.slotParam (0, rk::pHighKey).getValue()) == 59,
               "removed: the remaining module is the old module 1 (HIGH KEY B3)");
        check (! p.removeModule (0), "the last module cannot be removed");
        for (int i = 0; i < 7; ++i)
            p.addModule (rk::engineGm);
        check (p.getModuleCount() == 8 && ! p.addModule (rk::engineSfz), "8 modules at most");
        return 0;
    }

    //==============================================================================
    int testRepeat()
    {
        struct Case { double bpm; int div; };
        const Case cases[] = { { 60.0, 0 }, { 100.0, 3 }, { 120.0, 3 }, { 120.0, 2 }, { 174.3, 5 }, { 100.0, 4 }, { 120.0, 1 } };
        for (const auto& c : cases)
        {
            Rig rig;
            rig.setSlot (0, rk::pEngine, rk::engineAnalog);
            rig.setSlot (0, rk::pRepeat, 1);
            rig.setSlot (0, rk::pRepeatDiv, (float) c.div);
            rig.set (rk::master::tempo, (float) std::round (c.bpm));
            rig.prepare();
            // the TEMPO parameter is whole BPM: 174.3 runs at 174
            const double bpm = std::round (c.bpm);
            const double interval = 60.0 / bpm * rk::repeatFraction (c.div) * rig.rate;
            const auto& rack = rig.proc->getRack();
            rig.run();
            const long long noteAt = rack.samplesRendered() + 37;
            rig.run ({ { 0x90, 64, 100, 37 } });
            const int blocks = (int) std::ceil ((interval * 6.5) / rig.block) + 2;
            for (int i = 0; i < blocks; ++i)
                rig.run();
            const long long strikes = rack.repeatStrikes (0);
            check (strikes == 6, juce::String (c.bpm, 1) + " BPM " + rk::repeatDivChoices()[c.div] + ": 6 re-strikes in 6.5 divisions (got "
                                     + juce::String (strikes) + ")");
            double worst = 0.0;
            for (int k = 0; k < (int) std::min<long long> (strikes, 64); ++k)
            {
                const double expected = (double) noteAt + (k + 1) * interval;
                worst = juce::jmax (worst, std::abs ((double) rack.strikeAt (0, k) - expected));
            }
            check (worst <= 1.0, juce::String (c.bpm, 1) + " BPM " + rk::repeatDivChoices()[c.div] + ": strikes on the grid (worst "
                                     + juce::String (worst, 2) + " samples)");
            std::printf ("repeat %6.1f BPM %-5s interval %9.2f samples, %lld strikes, worst offset %.2f samples\n", bpm,
                         rk::repeatDivChoices()[c.div].toRawUTF8(), interval, strikes, worst);
            rig.run ({ { 0x80, 64, 0, 0 } });
            const long long after = rack.repeatStrikes (0);
            for (int i = 0; i < blocks; ++i)
                rig.run();
            check (rack.repeatStrikes (0) == after, "released: no more re-strikes");
        }
        return 0;
    }

    //==============================================================================
    int renderGm (gm::GmHost& host, int sound, double rate)
    {
        constexpr int n = 512;
        static float bufL[gm::maxSlots][n], bufR[gm::maxSlots][n];
        float* l[gm::maxSlots];
        float* r[gm::maxSlots];
        for (int s = 0; s < gm::maxSlots; ++s) { l[s] = bufL[s]; r[s] = bufR[s]; }
        host.setSound (0, sound);
        host.setEnvelope (0, 0.002, 0.08, 1.0, 0.35);
        host.setBend (0, 8192, 2);
        host.beginBlock();
        const bool kit = gm::isDrumKit (sound);
        // a C major triad; kits: a spread of keys (the SFX kits have nothing on the drum keys)
        static const std::vector<int> triad { 60, 64, 67 }, kitKeys { 36, 38, 42, 46, 49, 55, 60, 64, 70, 76, 82 };
        const auto& notes = kit ? kitKeys : triad;
        for (int note : notes)
            host.noteOn (0, note, 100);
        double energy = 0.0;
        for (int b = 0; b < (int) (0.4 * rate / n); ++b)
        {
            for (int s = 0; s < gm::maxSlots; ++s)
            {
                std::fill (bufL[s], bufL[s] + n, 0.0f);
                std::fill (bufR[s], bufR[s] + n, 0.0f);
            }
            host.beginBlock();
            host.render (l, r, n);
            energy = juce::jmax (energy, rms (bufL[0], n), rms (bufR[0], n));
        }
        for (int note : notes)
            host.noteOff (0, note);
        host.allNotesOff (0, true);
        for (int b = 0; b < 8; ++b)
        {
            host.beginBlock();
            host.render (l, r, n);
        }
        return energy > 1e-4 ? 1 : 0;
    }

    /** Not a test: the level of a C major triad (velocity 100, 1 s) through one module, no
     *  reverb, for the engines' make-up calibration (README). */
    int measureLevels()
    {
        struct Case { const char* name; int engine; int sound; int font; };
        const Case cases[] = {
            { "ANALOG Init", rk::engineAnalog, 0, 0 }, { "ANALOG Supersaw", rk::engineAnalog, 1, 0 },
            { "ANALOG Soft Keys", rk::engineAnalog, 11, 0 },
            { "GM piano (GeneralUser)", rk::engineGm, 0, 0 }, { "GM piano (MuseScore)", rk::engineGm, 0, 1 },
            { "GM strings (GeneralUser)", rk::engineGm, 48, 0 }, { "GM finger bass (GeneralUser)", rk::engineGm, 33, 0 },
            { "GM EP1 (GeneralUser)", rk::engineGm, 4, 0 }, { "SFZ Synth Basses", rk::engineSfz, 2, 0 },
        };
        for (const auto& c : cases)
        {
            Rig rig;
            rig.setSlot (0, rk::pEngine, (float) c.engine);
            rig.setSlot (0, rk::pReverb, 0.0f);
            if (c.engine == rk::engineAnalog)
                rig.proc->selectPreset (0, c.sound);
            else if (c.engine == rk::engineGm)
            {
                rig.setSlot (0, rk::pGmSound, (float) c.sound);
                rig.setSlot (0, rk::pGmFont, (float) c.font);
            }
            else
                rig.setSlot (0, rk::pSfzBank, (float) c.sound);
            rig.prepare();
            rig.run();
            const int notes[3] = { 48, 52, 55 };
            rig.run ({ { 0x90, notes[0], 100, 0 }, { 0x90, notes[1], 100, 0 }, { 0x90, notes[2], 100, 0 } });
            double sum = 0.0, peak = 0.0;
            const int blocks = (int) (1.0 * rig.rate / rig.block);
            for (int b = 0; b < blocks; ++b)
            {
                rig.run();
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < rig.block; ++i)
                    {
                        const double v = rig.buf.getSample (ch, i);
                        sum += v * v;
                        peak = juce::jmax (peak, std::abs (v));
                    }
            }
            const double rmsDb = 10.0 * std::log10 (sum / (2.0 * blocks * rig.block) + 1e-20);
            std::printf ("%-30s rms %6.1f dBFS  peak %6.1f dBFS\n", c.name, rmsDb, 20.0 * std::log10 (peak + 1e-20));
        }
        return 0;
    }

    int testFluidMin (int channels, int nout, int len)
    {
        std::printf ("fluidmin channels %d nout %d len %d\n", channels, nout, len);
        std::fflush (stdout);
        auto* settings = new_fluid_settings();
        fluid_settings_setnum (settings, "synth.sample-rate", 48000.0);
        fluid_settings_setint (settings, "synth.audio-channels", channels);
        fluid_settings_setint (settings, "synth.audio-groups", channels);
        fluid_settings_setint (settings, "synth.reverb.active", 0);
        fluid_settings_setint (settings, "synth.chorus.active", 0);
        fluid_settings_setint (settings, "synth.threadsafe-api", 0);
        auto* synth = new_fluid_synth (settings);
        const int id = fluid_synth_sfload (synth, soundFontDir.getChildFile ("GeneralUser-GS.sf2").getFullPathName().toRawUTF8(), 1);
        std::printf ("sfload %d\n", id);
        std::fflush (stdout);
        std::vector<std::vector<float>> bufs ((size_t) nout, std::vector<float> ((size_t) len, 0.0f));
        std::vector<float*> out;
        for (auto& b : bufs) out.push_back (b.data());
        std::puts ("process silent");
        std::fflush (stdout);
        fluid_synth_process (synth, len, 0, nullptr, nout, out.data());
        std::puts ("noteon");
        std::fflush (stdout);
        fluid_synth_noteon (synth, 0, 60, 100);
        for (int k = 0; k < 20; ++k)
            fluid_synth_process (synth, len, 0, nullptr, nout, out.data());
        std::printf ("rms %.5f\n", rms (bufs[0].data(), len));
        delete_fluid_synth (synth);
        delete_fluid_settings (settings);
        return 0;
    }

    int testGm()
    {
        for (int font : { (int) gm::fontGeneralUser, (int) gm::fontMuseScore })
        {
            const auto file = soundFontDir.getChildFile (gm::fontFileName (font));
            check (file.existsAsFile(), juce::String (gm::fontDisplayName (font)) + " found in " + soundFontDir.getFullPathName());
            if (! file.existsAsFile())
                continue;
            gm::GmHost host;
            host.prepare (48000.0);
            juce::String paths[gm::maxSlots];
            paths[0] = file.getFullPathName();
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            host.setWanted (paths, file.getFullPathName());
            check (host.waitUntilReady (60000), juce::String (gm::fontDisplayName (font)) + ": built");
            const double loadMs = juce::Time::getMillisecondCounterHiRes() - t0;
            host.beginBlock();
            check (host.slotStatus (0) == gm::GmHost::Status::ready, juce::String (gm::fontDisplayName (font)) + ": ready");
            int ok = 0, silentList = 0;
            for (int sound = 0; sound < gm::numSounds(); ++sound)
            {
                const int sounding = renderGm (host, sound, 48000.0);
                ok += sounding;
                if (! sounding)
                {
                    ++silentList;
                    std::printf ("  silent: %s %s\n", gm::fontDisplayName (font), gm::soundName (sound));
                }
            }
            {
                // pitch: the piano's C4 and A3 are where they belong (FluidSynth at 48 kHz)
                for (const int note : { 57, 60 })
                {
                    constexpr int n = 512;
                    static float bl[gm::maxSlots][n], br[gm::maxSlots][n];
                    float* l[gm::maxSlots];
                    float* r[gm::maxSlots];
                    for (int k = 0; k < gm::maxSlots; ++k) { l[k] = bl[k]; r[k] = br[k]; }
                    host.setSound (0, 0);
                    host.beginBlock();
                    host.noteOn (0, note, 100);
                    std::vector<float> out;
                    for (int b = 0; b < 16; ++b)
                    {
                        for (int k = 0; k < gm::maxSlots; ++k) { std::fill (bl[k], bl[k] + n, 0.0f); std::fill (br[k], br[k] + n, 0.0f); }
                        host.beginBlock();
                        host.render (l, r, n);
                        out.insert (out.end(), bl[0], bl[0] + n);
                    }
                    host.noteOff (0, note);
                    host.allNotesOff (0, true);
                    for (int b = 0; b < 8; ++b) { host.beginBlock(); host.render (l, r, n); }
                    // a piano's strongest partial may be its 2nd to 4th harmonic: f / k for the nearest k >= 1
                    const double f = strongestPartial (out.data() + 2400, 4096, 48000.0, 100.0, 1200.0);
                    const double f0 = 440.0 * std::pow (2.0, (note - 69) / 12.0);
                    const int k = juce::jmax (1, (int) std::lround (f / f0));
                    const double off = centsOff (f / k, note);
                    check (std::abs (off) < 15.0, juce::String (gm::fontDisplayName (font)) + " piano: note " + juce::String (note)
                                                      + ", strongest partial " + juce::String (f, 1) + " Hz = harmonic " + juce::String (k)
                                                      + " (" + juce::String (off, 1) + " cents)");
                }
            }
            check (ok == gm::numSounds(), juce::String (gm::fontDisplayName (font)) + ": " + juce::String (ok) + " / "
                                              + juce::String (gm::numSounds()) + " sounds render audio");
            std::printf ("%-18s loaded in %.0f ms, %d / %d sounds non-silent (128 programs + %d kits)\n", gm::fontDisplayName (font),
                         loadMs, ok, gm::numSounds(), gm::numSounds() - 128);
        }
        return 0;
    }

    //==============================================================================
    // 0.3.0: EVEN and the safety limiter

    /** A GuitarSet take, mono, at `rate`. */
    juce::AudioBuffer<float> loadTake (const juce::String& path, double rate)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (path)));
        if (reader == nullptr)
            return {};
        const int fileLen = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> file (1, fileLen);
        reader->read (&file, 0, fileLen, 0, true, false);
        const double ratio = reader->sampleRate / rate;
        const int total = (int) std::floor (fileLen / ratio);
        juce::AudioBuffer<float> out (1, total);
        juce::LagrangeInterpolator interp;
        interp.process (ratio, file.getReadPointer (0), out.getWritePointer (0), total, fileLen, 0);
        return out;
    }

    /** A GuitarSet take (mono pickup mix): in the folder JAMRACK_GUITARSET when it is set, else in
     *  D:/guitarset (Windows) or ~/guitarset (Linux). */
    juce::String guitarSetTake (const char* file)
    {
        auto dir = juce::SystemStats::getEnvironmentVariable ("JAMRACK_GUITARSET", {});
        if (dir.isEmpty())
           #if JUCE_WINDOWS
            dir = "D:/guitarset";
           #else
            dir = juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("guitarset").getFullPathName();
           #endif
        return dir + "/audio_mono-pickup_mix/" + file;
    }
    const juce::String compTakePath = guitarSetTake ("00_BN2-166-Ab_comp_mix.wav");
    const juce::String soloTakePath = guitarSetTake ("00_BN1-129-Eb_solo_mix.wav");
    const char* const compTake = compTakePath.toRawUTF8();
    const char* const soloTake = soloTakePath.toRawUTF8();

    struct NoteOn { int channel, note, velocity; };

    /** Runs `seconds` of a take through the rig (the guitar on input 0, both channels), MIDI
     *  `events` at block `atBlock`; collects the note-ons sent and, optionally, the output. */
    void runTake (Rig& rig, const juce::AudioBuffer<float>& take, double seconds, std::vector<NoteOn>& out,
                  std::vector<float>* capL = nullptr, std::vector<float>* capR = nullptr, float gain = 1.0f,
                  int atBlock = -1, std::initializer_list<std::array<int, 4>> events = {})
    {
        const int blocks = (int) (seconds * rig.rate / rig.block);
        for (int b = 0; b < blocks; ++b)
        {
            rig.buf.clear();
            for (int i = 0; i < rig.block; ++i)
            {
                const int at = b * rig.block + i;
                const float v = at < take.getNumSamples() ? gain * take.getSample (0, at) : 0.0f;
                rig.buf.setSample (0, i, v);
                rig.buf.setSample (1, i, v);
            }
            rig.midi.clear();
            if (b == atBlock)
                for (const auto& e : events)
                    rig.midi.addEvent (juce::MidiMessage ((juce::uint8) e[0], (juce::uint8) e[1], (juce::uint8) e[2]), e[3]);
            rig.proc->processBlock (rig.buf, rig.midi);
            for (const auto meta : rig.midi)
                if (meta.numBytes == 3 && (meta.data[0] & 0xF0) == 0x90 && meta.data[2] > 0)
                    out.push_back ({ (meta.data[0] & 0x0F) + 1, meta.data[1], meta.data[2] });
            if (capL != nullptr)
            {
                capL->insert (capL->end(), rig.buf.getReadPointer (0), rig.buf.getReadPointer (0) + rig.block);
                capR->insert (capR->end(), rig.buf.getReadPointer (1), rig.buf.getReadPointer (1) + rig.block);
            }
        }
    }

    void warmPoly (Rig& rig)
    {
        juce::Thread::sleep (2500);          // the POLY state, built on its thread...
        rig.runFor (0.2);                    // ...installed by the first blocks
    }

    int testEven()
    {
        const auto take = loadTake (compTake, 48000.0);
        check (take.getNumSamples() > 0, "the comp take loads");
        if (take.getNumSamples() == 0)
            return 0;
        std::vector<NoteOn> plain, even, mono;
        {
            Rig rig;
            rig.set (midpluck::params::id::mode, 1.0f);
            rig.prepare();
            warmPoly (rig);
            runTake (rig, take, 12.0, plain);
        }
        {
            Rig rig;
            rig.set (midpluck::params::id::mode, 1.0f);
            rig.set (jamrack::params::id::even, 1.0f);
            rig.set (jamrack::params::id::evenVel, 100.0f);
            rig.prepare();
            warmPoly (rig);
            // a keyboard note on channel 2 (MIDI in) at block 300, velocity 37
            runTake (rig, take, 12.0, even, nullptr, nullptr, 1.0f, 300, { { 0x91, 72, 37, 5 } });
        }
        std::vector<int> velPlain;
        for (const auto& n : plain)
            if (n.channel == 1)
                velPlain.push_back (n.velocity);
        std::vector<NoteOn> guitarEven;
        bool keyboardKept = false;
        for (const auto& n : even)
        {
            if (n.channel == 1)
                guitarEven.push_back (n);
            else if (n.channel == 2 && n.note == 72)
                keyboardKept = n.velocity == 37;
        }
        std::sort (velPlain.begin(), velPlain.end());
        const int median = velPlain.empty() ? 0 : velPlain[velPlain.size() / 2];
        check (! velPlain.empty() && velPlain.front() != velPlain.back(), "EVEN off: POLY's own velocities ("
                                                                             + juce::String ((int) velPlain.size()) + " notes, median "
                                                                             + juce::String (median) + ")");
        bool all100 = ! guitarEven.empty();
        for (const auto& n : guitarEven)
            all100 = all100 && n.velocity == 100;
        check (all100, "EVEN on: every guitar note at 100 (" + juce::String ((int) guitarEven.size()) + " notes)");
        bool sameNotes = guitarEven.size() == velPlain.size();
        for (size_t i = 0, j = 0; sameNotes && i < plain.size(); ++i)
            if (plain[i].channel == 1)
                sameNotes = guitarEven[j++].note == plain[i].note;
        check (sameNotes, "EVEN changes no note, only the velocities");
        check (keyboardKept, "a keyboard note keeps its velocity (37) with EVEN on");
        {
            Rig rig;
            rig.set (jamrack::params::id::even, 1.0f);
            rig.set (jamrack::params::id::evenVel, 64.0f);
            rig.prepare();
            const auto solo = loadTake (soloTake, 48000.0);
            runTake (rig, solo, 8.0, mono);
        }
        bool all64 = ! mono.empty();
        for (const auto& n : mono)
            all64 = all64 && (n.channel != 1 || n.velocity == 64);
        check (all64, "EVEN on, MONO, VELOCITY 64: every guitar note at 64 (" + juce::String ((int) mono.size()) + " notes)");
        // the sound follows: the same take, GM piano, EVEN 127 vs 20
        double level[2] = {};
        for (int k = 0; k < 2; ++k)
        {
            Rig rig;
            rig.set (jamrack::params::id::even, 1.0f);
            rig.set (jamrack::params::id::evenVel, k == 0 ? 127.0f : 20.0f);
            rig.setSlot (0, rk::pReverb, 0.0f);
            rig.prepare();
            std::vector<NoteOn> ignore;
            std::vector<float> l, r;
            const auto solo = loadTake (soloTake, 48000.0);
            runTake (rig, solo, 8.0, ignore, &l, &r);
            level[k] = rms (l.data(), (int) l.size());
        }
        check (level[0] > level[1] * 2.0, "the internal sound follows EVEN's velocity (127: " + juce::String (20.0 * std::log10 (level[0]), 1)
                                              + " dBFS, 20: " + juce::String (20.0 * std::log10 (level[1]), 1) + " dBFS)");
        std::printf ("even: POLY %d notes (median velocity %d off), EVEN 100: %d notes all at 100; MONO EVEN 64: %d notes; "
                     "piano at 127 / 20: %.1f / %.1f dBFS\n", (int) velPlain.size(), median, (int) guitarEven.size(), (int) mono.size(),
                     20.0 * std::log10 (level[0]), 20.0 * std::log10 (level[1]));
        return 0;
    }

    //==============================================================================
    /** The true peak of x: the largest of |x| and of 3 points between each pair of samples,
     *  interpolated with a 64-tap Kaiser-windowed sinc (4x oversampling, as a meter would). */
    long long truePeakAt = -1;
    double truePeak (const std::vector<float>& x)
    {
        static double c[3][64];
        static bool ready = false;
        if (! ready)
        {
            const auto i0 = [] (double v)
            {
                double sum = 1.0, term = 1.0;
                for (int k = 1; k < 30; ++k)
                {
                    term *= (v / (2.0 * k)) * (v / (2.0 * k));
                    sum += term;
                }
                return sum;
            };
            const double beta = 9.0;
            for (int p = 0; p < 3; ++p)
            {
                const double f = (p + 1) / 4.0;
                for (int i = -31; i <= 32; ++i)
                {
                    const double t = f - i;
                    const double sinc = std::abs (t) < 1e-12 ? 1.0 : std::sin (3.14159265358979323846 * t) / (3.14159265358979323846 * t);
                    const double u = t / 32.5;
                    const double w = std::abs (u) >= 1.0 ? 0.0 : i0 (beta * std::sqrt (1.0 - u * u)) / i0 (beta);
                    c[p][i + 31] = sinc * w;
                }
            }
            ready = true;
        }
        double peak = 0.0;
        const int n = (int) x.size();
        truePeakAt = -1;
        for (int k = 0; k < n; ++k)
        {
            if (std::abs (x[(size_t) k]) > peak) { peak = std::abs (x[(size_t) k]); truePeakAt = k; }
            // the points between samples where the whole kernel lies inside the capture (its
            // ends are cut, not silent: a step to zero there would ring)
            if (k < 31 || k > n - 33)
                continue;
            for (int p = 0; p < 3; ++p)
            {
                double v = 0.0;
                for (int i = -31; i <= 32; ++i)
                    v += c[p][i + 31] * x[(size_t) (k + i)];
                if (std::abs (v) > peak) { peak = std::abs (v); truePeakAt = k; }
            }
        }
        return peak;
    }

    double dbOf (double v) { return v > 0.0 ? 20.0 * std::log10 (v) : -400.0; }

    int testLimiter()
    {
        const double sr = 48000.0;
        // 1. the limiter alone on worst cases, CEILING -6 dBFS
        {
            rk::SafetyLimiter lim;
            lim.prepare (sr);
            check (lim.latencySamples() == 72, "look-ahead 1.5 ms = 72 frames at 48 kHz (" + juce::String (lim.latencySamples()) + ")");
            // the rates the Steinberg validator runs (1234.5678 Hz once crashed it: a negative window)
            for (double rate : { 1234.5678, 12345.678, 22050.0, 44100.0, 384000.0, 1234567.8 })
            {
                rk::SafetyLimiter other;
                other.prepare (rate);
                std::vector<float> xl (4096), xr (4096);
                for (size_t i = 0; i < xl.size(); ++i)
                    xl[i] = xr[i] = (i % 7) < 3 ? 2.0f : -2.0f;
                for (int at = 0; at < 4096; at += 256)
                    other.process (xl.data() + at, xr.data() + at, nullptr, nullptr, 256);
                float peakOut = 0.0f;
                for (size_t i = 1024; i < xl.size(); ++i)
                    peakOut = juce::jmax (peakOut, std::abs (xl[i]), std::abs (xr[i]));
                check (other.latencySamples() >= 40 && peakOut <= 0.5012f && peakOut > 0.3f,
                       "at " + juce::String (rate, 4) + " Hz: look-ahead " + juce::String (other.latencySamples())
                       + " frames, +6 dBFS square out at " + juce::String (dbOf (peakOut), 2) + " dBFS");
            }
            lim.setCeilingDb (-6.0);
            const double ceil = std::pow (10.0, -6.0 / 20.0);
            struct Signal { const char* name; std::function<float (int, int)> f; };
            const double pi = 3.14159265358979323846;
            const Signal signals[] = {
                { "sine 997 Hz at 0 dBFS", [pi, sr] (int i, int) { return (float) std::sin (2.0 * pi * 997.0 * i / sr); } },
                { "sine at fs/4, 45 degrees, +6 dBFS (inter-sample peaks 3 dB over the samples)",
                  [pi] (int i, int) { return (float) (2.0 * std::sin (pi * i / 2.0 + pi / 4.0)); } },
                { "square 1 kHz at +12 dBFS", [sr] (int i, int) { return std::fmod (i * 1000.0 / sr, 1.0) < 0.5 ? 4.0f : -4.0f; } },
                { "white noise at +12 dBFS RMS", [] (int, int) { static juce::Random rnd (7); return (float) (4.0 * (2.0 * rnd.nextDouble() - 1.0) * 1.732); } },
                { "spikes of +12 dBFS every 10 ms", [sr] (int i, int ch) { return i % (int) (0.01 * sr) == 0 ? (ch == 0 ? 4.0f : -4.0f) : 0.0f; } },
                { "a 40 Hz burst at +18 dBFS after silence", [pi, sr] (int i, int) { return i < (int) sr / 2 ? 0.0f : (float) (8.0 * std::sin (2.0 * pi * 40.0 * i / sr)); } },
            };
            for (const auto& sig : signals)
            {
                lim.reset();
                lim.resetStats();
                const int n = (int) (2.0 * sr);
                std::vector<float> l ((size_t) n), r ((size_t) n);
                for (int i = 0; i < n; ++i)
                {
                    l[(size_t) i] = sig.f (i, 0);
                    r[(size_t) i] = sig.f (i, 1);
                }
                for (int at = 0; at < n; at += 128)
                    lim.process (l.data() + at, r.data() + at, nullptr, nullptr, juce::jmin (128, n - at));
                double samplePeak = 0.0;
                for (int i = 0; i < n; ++i)
                    samplePeak = std::max (samplePeak, (double) std::max (std::abs (l[(size_t) i]), std::abs (r[(size_t) i])));
                const double tp = std::max (truePeak (l), truePeak (r));
                check (samplePeak <= ceil + 1e-7, juce::String (sig.name) + ": sample peak " + juce::String (dbOf (samplePeak), 3) + " dBFS");
                check (tp <= ceil * std::pow (10.0, 0.01 / 20.0), juce::String (sig.name) + ": true peak " + juce::String (dbOf (tp), 3) + " dBFS (ceiling -6)");
                std::printf ("limiter: %-80s sample peak %7.3f dBFS, true peak %7.3f dBFS, last clip %lld samples, max reduction %.1f dB\n",
                             sig.name, dbOf (samplePeak), dbOf (tp), lim.stats().clipped, lim.stats().maxReductionDb);
            }
            // off: the signal only delayed
            lim.reset();
            lim.setEnabled (false);
            std::vector<float> l (4096), r (4096), inL (4096);
            for (int i = 0; i < 4096; ++i)
                l[(size_t) i] = r[(size_t) i] = inL[(size_t) i] = (float) (3.0 * std::sin (0.01 * i));
            lim.process (l.data(), r.data(), nullptr, nullptr, 4096);
            bool delayed = true;
            for (int i = 72; i < 4096; ++i)
                delayed = delayed && l[(size_t) i] == inL[(size_t) (i - 72)];
            check (delayed, "LIMITER off: the signal passes unchanged, 72 frames late (the latency does not change)");

            // its cost: always at work (noise at +12 dBFS) and at rest (a quiet sine)
            lim.setEnabled (true);
            for (const float level : { 4.0f, 0.05f })
            {
                const int n = (int) (10.0 * sr);
                std::vector<float> a ((size_t) n), b ((size_t) n);
                juce::Random rnd (3);
                for (int i = 0; i < n; ++i)
                    a[(size_t) i] = b[(size_t) i] = level * (float) (level > 1.0f ? 2.0 * rnd.nextDouble() - 1.0 : std::sin (0.02 * i));
                const double t0 = juce::Time::getMillisecondCounterHiRes();
                for (int at = 0; at < n; at += 128)
                    lim.process (a.data() + at, b.data() + at, nullptr, nullptr, 128);
                const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
                std::printf ("limiter cost %s: %.1f ms for 10 s of stereo at 48 kHz (%.2f %% of a core, %.4f ms per block of 128)\n",
                             level > 1.0f ? "at work (noise +12 dBFS)" : "at rest (sine -26 dBFS)", ms, ms / 100.0, ms / (n / 128.0));
            }
        }

        // 2. the whole plugin at its worst: 8 loud modules, SYNTH LEVEL +24 dB, DRY 0 dB on a hot
        // input, a 12-note chord at velocity 127; ceilings -24, -6 and 0 dBFS
        for (const float ceilingDb : { -6.0f, -24.0f, 0.0f })
        {
            Rig rig;
            auto& p = *rig.proc;
            for (int s = 1; s < 8; ++s)
                p.addModule (s < 4 ? rk::engineSfz : (s < 6 ? rk::engineAnalog : rk::engineGm));
            for (int s = 0; s < 4; ++s)
            {
                rig.setSlot (s, rk::pEngine, rk::engineSfz);
                rig.setSlot (s, rk::pSfzBank, 2);                 // Synth Basses: the loudest
                rig.setSlot (s, rk::pVolume, 1.0f);
                rig.setSlot (s, rk::pOctave, (float) (s - 2));
            }
            for (int s = 4; s < 8; ++s)
                rig.setSlot (s, rk::pVolume, 1.0f);
            rig.set (jamrack::params::id::level, 24.0f);
            rig.set (jamrack::params::id::dry, 1.0f);
            rig.set (rk::master::volume, 1.0f);
            rig.set (jamrack::params::id::ceiling, ceilingDb);
            rig.prepare();
            check (p.getLatencySamples() == 72, "the plugin reports the look-ahead as latency (" + juce::String (p.getLatencySamples()) + " frames)");
            std::vector<float> l, r;
            const int blocks = (int) (3.0 * rig.rate / rig.block);
            for (int b = 0; b < blocks; ++b)
            {
                rig.buf.clear();
                for (int i = 0; i < rig.block; ++i)
                {
                    const float v = std::fmod ((b * rig.block + i) * 110.0 / rig.rate, 1.0) < 0.5 ? 1.0f : -1.0f;   // a 0 dBFS square
                    rig.buf.setSample (0, i, v);
                    rig.buf.setSample (1, i, v);
                }
                rig.midi.clear();
                if (b == 10)
                    for (int k = 0; k < 12; ++k)
                        rig.midi.addEvent (juce::MidiMessage::noteOn (2, 36 + 5 * k, (juce::uint8) 127), k);
                if (b == 10 + (int) (2.0 * rig.rate / rig.block))
                    for (int k = 0; k < 12; ++k)
                        rig.midi.addEvent (juce::MidiMessage::noteOff (2, 36 + 5 * k), 0);
                p.processBlock (rig.buf, rig.midi);
                l.insert (l.end(), rig.buf.getReadPointer (0), rig.buf.getReadPointer (0) + rig.block);
                r.insert (r.end(), rig.buf.getReadPointer (1), rig.buf.getReadPointer (1) + rig.block);
            }
            double samplePeak = 0.0;
            for (size_t i = 0; i < l.size(); ++i)
                samplePeak = std::max (samplePeak, (double) std::max (std::abs (l[i]), std::abs (r[i])));
            const double tp = std::max (truePeak (l), truePeak (r));
            const auto& st = p.getLimiter().stats();
            check (dbOf (samplePeak) <= ceilingDb + 1e-4, "worst case, CEILING " + juce::String (ceilingDb, 0) + ": sample peak "
                                                             + juce::String (dbOf (samplePeak), 3) + " dBFS");
            check (dbOf (tp) <= ceilingDb + 0.01, "worst case, CEILING " + juce::String (ceilingDb, 0) + ": true peak (4x) "
                                                     + juce::String (dbOf (tp), 3) + " dBFS");
            std::printf ("limiter worst case, CEILING %5.1f: sample peak %7.3f dBFS, true peak %7.3f dBFS, max reduction %.1f dB, "
                         "last clip %lld samples\n", ceilingDb, dbOf (samplePeak), dbOf (tp), st.maxReductionDb, st.clipped);
        }

        // 3. normal material at the defaults: how much the limiter works (pumping)
        {
            struct Case { const char* name; int engine; int sound; int mode; const char* take; };
            const Case cases[] = {
                { "GM piano, MONO, solo take", rk::engineGm, 0, 0, soloTake },
                { "GM strings, POLY, comp take", rk::engineGm, 48, 1, compTake },
                { "ANALOG Supersaw, MONO, solo take", rk::engineAnalog, 1, 0, soloTake },
                { "SFZ Synth Basses (the loud bank), MONO, comp take", rk::engineSfz, 2, 0, compTake },
            };
            for (const auto& c : cases)
            {
                Rig rig;
                rig.setSlot (0, rk::pEngine, (float) c.engine);
                if (c.engine == rk::engineGm) rig.setSlot (0, rk::pGmSound, (float) c.sound);
                if (c.engine == rk::engineSfz) rig.setSlot (0, rk::pSfzBank, (float) c.sound);
                if (c.engine == rk::engineAnalog) rig.proc->selectPreset (0, c.sound);
                rig.set (midpluck::params::id::mode, (float) c.mode);
                rig.prepare();
                if (c.mode == 1)
                    warmPoly (rig);
                const auto take = loadTake (c.take, rig.rate);
                std::vector<NoteOn> notes;
                std::vector<float> l, r;
                rig.proc->getLimiter();
                const_cast<rk::SafetyLimiter&> (rig.proc->getLimiter()).resetStats();
                runTake (rig, take, 20.0, notes, &l, &r);
                const auto& st = rig.proc->getLimiter().stats();
                const double pct = 100.0 * (double) st.framesReduced / (double) juce::jmax (1LL, st.frames);
                const double meanWhenReduced = st.framesReduced > 0 ? st.sumReductionDb / (double) st.framesReduced : 0.0;
                std::printf ("limiter on %-52s output peak %6.1f dBFS, frames reduced %5.1f %%, max reduction %4.1f dB, mean when reducing %4.1f dB\n",
                             c.name, dbOf (std::max (truePeak (l), truePeak (r))), pct, st.maxReductionDb, meanWhenReduced);
                if (c.engine != rk::engineSfz)
                    check (pct < 5.0, juce::String (c.name) + ": the limiter works on " + juce::String (pct, 1) + " % of the frames (normal material)");
            }
        }
        return 0;
    }

    //==============================================================================
    int testState()
    {
        juce::MemoryBlock saved;
        {
            Rig a;
            a.prepare();
            auto& p = *a.proc;
            p.addModule (rk::engineSfz);
            p.addModule (rk::engineAnalog);
            a.setSlot (0, rk::pGmFont, gm::fontMuseScore);
            a.setSlot (0, rk::pGmSound, 130);
            a.setSlot (0, rk::pVolume, 0.55f);
            a.setSlot (0, rk::pPan, -0.4f);
            a.setSlot (1, rk::pRepeat, 1);
            a.setSlot (1, rk::pRepeatDiv, 5);
            a.setSlot (1, rk::pLowKey, 30);
            p.setSfzFile (1, juce::File ("C:/does/not/exist/bank.sfz"));
            p.selectPreset (2, 6);   // Acid 303
            a.set (rk::master::revDecay, 4.5f);
            a.set (rk::master::tempo, 133.0f);
            a.set (midpluck::params::id::mode, 1.0f);
            p.getStateInformation (saved);

            Rig b;
            b.proc->setStateInformation (saved.getData(), (int) saved.getSize());
            check (b.proc->getModuleCount() == 3, "state: 3 modules back");
            check (b.proc->getSfzFile (1) == juce::File ("C:/does/not/exist/bank.sfz").getFullPathName(), "state: the SFZ file path back");
            int differ = 0;
            const auto& pa = p.getParameters();
            const auto& pb = b.proc->getParameters();
            for (int i = 0; i < pa.size(); ++i)
                if (std::abs (pa[i]->getValue() - pb[i]->getValue()) > 1e-6f)
                {
                    ++differ;
                    std::printf ("  differs: %s\n", pa[i]->getName (64).toRawUTF8());
                }
            check (differ == 0, "state: every parameter back (" + juce::String (pa.size()) + " parameters)");
            std::printf ("state: %d parameters, %d differ, %d bytes\n", pa.size(), differ, (int) saved.getSize());
        }
        {
            // a 0.1.0 prototype state: MidPluck's parameters + sound, preset (Supersaw Lead = 1), level, dry, midiOut
            juce::XmlElement xml ("JAMRACK");
            const auto add = [&xml] (const char* id, double v)
            {
                auto* c = xml.createNewChildElement ("PARAM");
                c->setAttribute ("id", id);
                c->setAttribute ("value", v);
            };
            add ("mode", 0); add ("sound", 1); add ("preset", 1); add ("level", 6.0); add ("dry", 0); add ("midiOut", 1);
            juce::MemoryBlock old;
            juce::AudioProcessor::copyXmlToBinary (xml, old);
            Rig c;
            c.proc->setStateInformation (old.getData(), (int) old.getSize());
            auto& p = *c.proc;
            const auto plain = [&p] (int param) { auto& q = p.slotParam (0, param); return q.convertFrom0to1 (q.getValue()); };
            const auto& sup = jamrack::synth::preset (1);
            check (p.getModuleCount() == 1, "0.1.0 state: one module");
            check ((int) plain (rk::pEngine) == rk::engineAnalog, "0.1.0 state: ANALOG");
            check ((int) plain (rk::pPreset) == 1, "0.1.0 state: its preset (Supersaw Lead)");
            check (std::abs (plain (rk::pAttack) - (float) sup.a) < 1e-3f && std::abs (plain (rk::pRelease) - (float) sup.r) < 1e-3f
                       && std::abs (plain (rk::pCutoff) - (float) sup.filterCut) < 1e-3f,
                   "0.1.0 state: the preset's envelope and filter");
            check (plain (rk::pReverb) == 0.0f && plain (rk::pDelay) == 0.0f, "0.1.0 state: no reverb, no delay (as 0.1.0)");
            auto* level = p.apvts.getParameter (jamrack::params::id::level);
            check (std::abs (level->convertFrom0to1 (level->getValue()) - 6.0f) < 0.05f, "0.1.0 state: SYNTH LEVEL kept");
            // 0.3.0: a state saved before the safety limiter opens with it ON at -6 dBFS, EVEN off
            const auto value = [&p] (const char* id) { auto* q = p.apvts.getParameter (id); return q->convertFrom0to1 (q->getValue()); };
            check (value (jamrack::params::id::limiter) > 0.5f && std::abs (value (jamrack::params::id::ceiling) + 6.0f) < 0.01f
                       && value (jamrack::params::id::even) < 0.5f && std::abs (value (jamrack::params::id::evenVel) - 100.0f) < 0.5f,
                   "an older state: LIMITER on, CEILING -6 dBFS, EVEN off, VELOCITY 100");
        }
        return 0;
    }

    //==============================================================================
    // 0.3.1 / 0.3.2: the window geometry (ui/Layout), pure functions
    int testLayout()
    {
        namespace ly = jamrack::layout;
        const juce::BorderSize<int> frame { 31, 8, 8, 8 };
        const auto inside = [&frame] (const ly::WindowPlacement& wp, juce::Rectangle<int> ua)
        {
            return ua.contains (frame.addedTo (wp.bounds));
        };
        const auto text = [] (juce::Rectangle<int> r) { return r.toString(); };

        // 1. arrange(): the rack (A = 472 at 100 %, B = 156 per module + 84) and the looper
        const int rackA = 472, rackB1 = 240, rackB4 = 708, rackB8 = 1332;
        const int loopA = 832, loopB = 296, loopBCard = 478;
        ly::ArrangeParams at125;                                   // a display at Windows' 125 %
        at125.minScale = ly::minScaleFor (1.25f);
        {
            check (std::abs (ly::minScaleFor (1.0f) - 0.9f) < 1e-4f && std::abs (ly::minScaleFor (1.25f) - 0.72f) < 1e-4f
                       && std::abs (ly::minScaleFor (1.5f) - 0.6f) < 1e-4f && std::abs (ly::minScaleFor (3.0f) - 0.6f) < 1e-4f
                       && std::abs (ly::minScaleFor (0.0f) - 0.9f) < 1e-4f,
                   "the readable minimum: 90 % at 100 %, 72 % at 125 %, 60 % from 150 %");
            // 0.5.1: the owner's laptop (1920 x 1080 at 125 %, maximised: a 1536 x 600 view):
            // 0.3.2 kept one column at 100 %, black bands on both sides, scrolled
            const auto o = ly::arrange (1536, 600, rackA, rackB1, at125);
            check (o.columns == 2 && o.visible >= 1.0f && o.width <= 1536 && o.width >= 1530 && o.scale > 0.79f,
                   "1920 x 1080 at 125 %, maximised: two columns across the width, everything shown (" + juce::String (o.columns)
                       + " col, " + juce::String (o.scale, 3) + ", " + juce::String (o.width) + " wide, shows "
                       + juce::String (o.visible * 100.0f, 0) + " %)");
            const auto o4 = ly::arrange (1536, 600, rackA, rackB4, at125);
            check (o4.visible >= 1.0f, "... with four modules: everything shown (" + juce::String (o4.scale, 3) + ")");
            // the window's size changes the panels (0.3.2: 100 % from 960 wide whatever the height)
            const auto tall = ly::arrange (1200, 700, rackA, rackB1), shorter = ly::arrange (1200, 660, rackA, rackB1);
            check (tall.scale > shorter.scale + 0.05f && tall.visible >= 1.0f && shorter.visible >= 1.0f,
                   "a shorter window: smaller panels, still everything shown (" + juce::String (tall.scale, 3) + " -> "
                       + juce::String (shorter.scale, 3) + ")");
            const auto a = ly::arrange (1083, 387, rackA, rackB1, at125);   // a 1366 x 768 laptop at 125 %, maximised
            check (a.columns == 1 && std::abs (a.scale - 0.72f) < 0.001f && a.width <= 1083 && a.visible > 0.74f,
                   "1366 x 768 at 125 %: one column at the readable minimum, shows more (" + juce::String (a.columns) + " col, "
                       + juce::String (a.scale, 3) + ", shows " + juce::String (a.visible * 100.0f, 0) + " %)");
            const auto b = ly::arrange (1910, 850, rackA, rackB4);   // 1920 x 1080, four modules
            check (b.columns == 2 && b.visible >= 1.0f && b.width <= 1910,
                   "1920, four modules: two columns, everything shown (" + juce::String (b.columns) + " col, shows "
                       + juce::String (b.visible * 100.0f, 0) + " %)");
            const auto c = ly::arrange (1910, 850, rackA, rackB1);   // 1920 x 1080, one module
            check (c.columns == 1 && c.scale > 1.1f && c.visible >= 1.0f,
                   "1920, one module: one column, larger, everything shown (" + juce::String (c.scale, 3) + ")");
            const auto d = ly::arrange (3830, 1900, rackA, rackB1);  // 4K
            check (d.columns == 2 && d.scale > 1.9f, "4K: two columns near 200 % (" + juce::String (d.columns) + " col, " + juce::String (d.scale, 3) + ")");
            const auto e = ly::arrange (700, 500, rackA, rackB8);
            check (e.columns == 1 && std::abs (e.scale - 0.9f) < 0.001f && e.width > 700,
                   "700 wide: one column at 90 %, scrolled sideways (" + juce::String (e.scale, 3) + ", " + juce::String (e.width) + ")");
            const auto f = ly::arrange (1910, 850, loopA, loopBCard);
            check (f.columns == 2, "LOOPER at 1920 with an instrument open: two columns");
            const auto g = ly::arrange (1083, 387, loopA, loopB, at125);
            check (g.columns == 1 && std::abs (g.scale - 0.72f) < 0.001f, "LOOPER on the laptop: one column at the readable minimum");
        }
        {
            // the rules, over a sweep of sizes, contents and displays (100, 125, 150 %)
            int bad = 0, n = 0;
            juce::String first;
            for (const float dpi : { 1.0f, 1.25f, 1.5f })
            {
                ly::ArrangeParams prm;
                prm.minScale = ly::minScaleFor (dpi);
                const float lo = prm.minScale;
                for (int w = 560; w <= 4000; w += 37)
                    for (int h = 200; h <= 2300; h += 53)
                        for (const auto ab : { std::pair<int, int> { rackA, rackB1 }, { rackA, rackB8 }, { loopA, loopB }, { loopA, loopBCard }, { rackA, 0 } })
                        {
                            ++n;
                            const auto a = ly::arrange (w, h, ab.first, ab.second, prm);
                            const auto other = ly::arrangeColumns (a.columns == 1 ? 2 : 1, w, h, ab.first, ab.second, prm);
                            const float slackW = (float) a.designWidth * 0.0011f + 1.0f, slackH = (float) a.designHeight * 0.0011f + 1.0f;
                            juce::String why;
                            if (a.scale < lo - 1e-4f || a.scale > 2.0f + 1e-4f)
                                why = "scale out of the minimum..200 %";
                            else if (a.columns == 2 && (float) w < (float) a.designWidth * lo)
                                why = "two columns that scroll sideways";
                            else if (a.width > w && a.scale > lo + 1e-3f)
                                why = "wider than the view above the minimum";
                            else if (a.height > h && a.scale > lo + 1e-3f)
                                why = "taller than the view above the minimum (it should have fitted)";
                            else if (a.visible >= 1.0f && a.height > h)
                                why = "shown entirely but taller than the view";
                            else if (a.scale > lo + 1e-3f && a.scale < 2.0f - 1e-3f
                                     && (float) a.width < (float) w - slackW && (float) a.height < (float) h - slackH)
                                why = "smaller than the view allows (neither its width nor its height reached)";
                            else if (ab.second > 0 && (float) w >= (float) other.designWidth * lo && other.visible > a.visible + 0.001f)
                                why = "the other column count shows more";
                            if (why.isNotEmpty())
                            {
                                ++bad;
                                if (first.isEmpty())
                                    first = juce::String (w) + "x" + juce::String (h) + " at " + juce::String (dpi, 2) + " A "
                                          + juce::String (ab.first) + " B " + juce::String (ab.second) + ": " + why;
                            }
                        }
            }
            check (bad == 0, "arrange: the rules hold over " + juce::String (n) + " cases (" + juce::String (bad) + " broken"
                                 + (first.isNotEmpty() ? ": " + first : juce::String()) + ")");
            std::printf ("layout: arrange, %d sizes x contents, %d breaking a rule\n", n, bad);
        }

        // 2. placeWindow()
        const juce::Rectangle<int> laptop (0, 0, 1093, 576);            // 1366 x 768 at 125 %, taskbar off
        const juce::Rectangle<int> fullHd (0, 0, 1920, 1040);
        const juce::Rectangle<int> left (-1280, 0, 1280, 984);
        {
            ly::WindowRequest rq;
            rq.displays = { { laptop, true } };
            rq.frame = frame;
            const auto wp = ly::placeWindow (rq);
            check (inside (wp, laptop) && wp.bounds.getWidth() == 1077 && wp.bounds.getHeight() == 537,
                   "first launch on the laptop: the whole user area, title bar included (" + text (wp.bounds) + ")");
            check (wp.minimum == juce::Point<int> (540, 480), "laptop: the minimum stays 540 x 480");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { fullHd, true } };
            rq.frame = frame;
            const auto wp = ly::placeWindow (rq);
            check (inside (wp, fullHd) && wp.bounds == juce::Rectangle<int> (320, 81, 1280, 900),
                   "first launch at 1920 x 1080: 1280 x 900, centred (" + text (wp.bounds) + ")");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { fullHd, true } };
            rq.frame = frame;
            rq.saved = juce::Rectangle<int> (2500, 100, 1200, 800);    // on a monitor unplugged since
            const auto wp = ly::placeWindow (rq);
            check (inside (wp, fullHd) && wp.bounds.getWidth() == 1200 && wp.bounds.getHeight() == 800 && wp.moved,
                   "saved on a display that is gone: back on the main one, same size (" + text (wp.bounds) + ")");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { laptop, true } };
            rq.frame = frame;
            rq.saved = juce::Rectangle<int> (100, 100, 1800, 1000);    // saved on a larger screen
            const auto wp = ly::placeWindow (rq);
            check (inside (wp, laptop) && wp.resized, "saved larger than the screen: shrunk into it (" + text (wp.bounds) + ")");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { fullHd, true } };
            rq.frame = frame;
            rq.saved = juce::Rectangle<int> (100, -20, 1000, 700);     // title bar above the screen
            const auto wp = ly::placeWindow (rq);
            check (inside (wp, fullHd) && wp.bounds.getY() == 31 && wp.bounds.getX() == 100,
                   "title bar off the top: moved down, x kept (" + text (wp.bounds) + ")");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { fullHd, true }, { left, false } };
            rq.frame = frame;
            rq.saved = juce::Rectangle<int> (-1200, 100, 1000, 700);   // on the second display, left of the main one
            const auto wp = ly::placeWindow (rq);
            check (wp.bounds == *rq.saved && wp.display == 1 && ! wp.moved && ! wp.resized,
                   "saved on a second display that is still there: unchanged (" + text (wp.bounds) + ")");
            rq.displays = { { fullHd, true } };                        // ... then unplugged
            const auto gone = ly::placeWindow (rq);
            check (inside (gone, fullHd) && gone.display == 0, "the second display unplugged: back on the main one (" + text (gone.bounds) + ")");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { fullHd, true } };
            rq.frame = frame;
            rq.saved = juce::Rectangle<int> (1500, 100, 1000, 700);    // half off the right edge
            const auto wp = ly::placeWindow (rq);
            check (inside (wp, fullHd) && wp.bounds.getX() == 1920 - 8 - 1000, "half off the right edge: pulled in (" + text (wp.bounds) + ")");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { { 0, 0, 600, 400 }, true } };            // a tiny screen
            rq.frame = frame;
            const auto wp = ly::placeWindow (rq);
            check (inside (wp, { 0, 0, 600, 400 }) && wp.minimum.x <= 584 && wp.minimum.y <= 361,
                   "a screen smaller than the minimum: the window and its limit fit it (" + text (wp.bounds) + ")");
        }
        {
            ly::WindowRequest rq;
            rq.displays = { { fullHd, true } };
            rq.frame = frame;
            rq.saved = juce::Rectangle<int> (200, 150, 1300, 820);
            rq.savedMaximised = true;
            const auto wp = ly::placeWindow (rq);
            check (wp.maximised && wp.bounds == *rq.saved, "maximised last time: maximised again, the restored bounds kept");
            rq.saved = juce::Rectangle<int> (200, 150, 0, 0);
            const auto none = ly::placeWindow (rq);
            check (inside (none, fullHd) && none.bounds.getWidth() == 1280, "a saved size of 0: treated as a first launch");
        }
        {
            // every display arrangement and saved position of a sweep stays inside a user area
            const std::vector<std::vector<ly::Display>> setups {
                { { laptop, true } },
                { { fullHd, true }, { left, false } },
                { { fullHd, true }, { { 1920, -300, 2560, 1400 }, false } },          // a 1440p monitor to the right, higher
                { { { 0, 0, 2560, 1392 }, true }, { { 0, 1440, 1536, 824 }, false } } // one under the other (150 %)
            };
            int bad = 0, n = 0;
            for (const auto& displays : setups)
                for (int x = -3000; x <= 5000; x += 397)
                    for (int y = -1500; y <= 3000; y += 293)
                        for (const auto size : { juce::Point<int> (700, 500), juce::Point<int> (1280, 900), juce::Point<int> (3000, 2000) })
                        {
                            ly::WindowRequest rq;
                            rq.displays = displays;
                            rq.frame = frame;
                            rq.saved = juce::Rectangle<int> (x, y, size.x, size.y);
                            const auto wp = ly::placeWindow (rq);
                            ++n;
                            bool ok = wp.display >= 0 && inside (wp, displays[(size_t) wp.display].userArea);
                            ok = ok && wp.bounds.getWidth() >= wp.minimum.x && wp.bounds.getHeight() >= wp.minimum.y;
                            bad += ok ? 0 : 1;
                        }
            check (bad == 0, "placeWindow: " + juce::String (n) + " saved positions on 4 display setups, every window inside a user area, "
                                 "title bar included (" + juce::String (bad) + " outside)");
            std::printf ("layout: placeWindow, %d saved positions on 4 display setups, %d outside a user area\n", n, bad);
        }
        {
            // the texts that fit
            const juce::Font font (juce::FontOptions (13.0f));
            const juce::StringArray v { "a long text that does not fit in sixty pixels", "short", "x" };
            check (ly::firstThatFits (font, 60.0f, v) == "short" && ly::firstThatFits (font, 2.0f, v) == "x",
                   "firstThatFits: the first that fits, else the last");
        }
        std::printf ("layout: arrange and placeWindow checked\n");
        return 0;
    }
}

namespace
{
    void printBacktraceAndExit (const char* why)
    {
        std::printf ("CRASH (%s)\n%s\n", why, juce::SystemStats::getStackBacktrace().toRawUTF8());
        std::fflush (stdout);
        std::_Exit (3);
    }
}

namespace
{
    //==============================================================================
    // The POLY bank's guitar profile (29 October 2026): the profile store (the web's file
    // format, exact numbers), the raw-input tap of the calibration dialog, a profile reaching
    // the running engine (the bank differs: the notes of a chord come out differently; the
    // generic profile saved as a file gives the generic notes), the id kept in the state.
    int testCalibrate()
    {
        using namespace midpluck::poly;
        const auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("jamrack-test-profiles");
        tmp.deleteRecursively();
        jamrack::GuitarProfileStore::setFolderForTests (tmp);

        // 1. the store: a measured profile round-trips to the bit; an invalid one is refused
        PluckResult open[6] = {}, fret12[6] = {};
        for (int s = 0; s < 6; s++)
        {
            open[s].ok = s != 2;
            open[s].B = 1.1e-4 / (s + 1) + 1e-7;
            open[s].cents = 3.7 * s - 8.1;
            open[s].n = 9 + s;
            for (int i = 0; i < CAL_N_MAX; i++) open[s].amps[i] = 1.0 / std::sqrt (3.0 + i * 1.7 + s);
        }
        fret12[4].ok = true;
        fret12[4].B = open[4].B * 3.3;
        jamrack::GuitarProfile p;
        p.data = makeProfile (open, fret12);
        p.name = "Test guitar \"quoted\" / slash";
        juce::String error;
        check (jamrack::GuitarProfileStore::save (p, error), "save: " + error);
        check (p.id.isNotEmpty(), "save assigns an id");
        jamrack::GuitarProfile q;
        check (jamrack::GuitarProfileStore::load (p.id, q), "load by id");
        check (q.name == p.name && q.created == p.created, "name and date kept");
        int bitDiffs = 0;
        const auto differs = [&bitDiffs] (const char* what, int s, double a, double b)
        {
            if (std::memcmp (&a, &b, sizeof (double)) != 0)
            {
                ++bitDiffs;
                std::printf ("  round trip: %s[%d] %.17g (%a) -> %.17g (%a)\n", what, s, a, a, b, b);
            }
        };
        for (int s = 0; s < 6; s++)
        {
            differs ("B", s, p.data.profile.bLaw[s][0], q.data.profile.bLaw[s][0]);
            differs ("slope", s, p.data.profile.bLaw[s][1], q.data.profile.bLaw[s][1]);
            for (int i = 0; i < PROFILE_PARTIALS; i++) differs ("prof", s * 100 + i, p.data.profile.prof[s][i], q.data.profile.prof[s][i]);
            bitDiffs += q.data.measured[s] != p.data.measured[s] ? 1 : 0;
            if (p.data.measured[s]) differs ("tuning", s, p.data.tuning[s], q.data.tuning[s]);
        }
        check (bitDiffs == 0, "the file round trip keeps every number to the bit (" + juce::String (bitDiffs) + " rows differ)");
        check (! q.data.measured[2] && q.data.measured[4], "measured flags kept");
        check (jamrack::GuitarProfileStore::list().size() == 1, "list: one profile");
        jamrack::GuitarProfile bad = p;
        bad.id = {};
        bad.data.profile.bLaw[1][0] = 0.02;
        check (! jamrack::GuitarProfileStore::save (bad, error) && error.isNotEmpty(), "an out-of-range stiffness is refused");
        // the web's export of the generic bank parses, with no measured / tuning arrays
        {
            juce::String web = "{\"format\":\"jamrack-guitar-profile\",\"version\":1,\"name\":\"web\",\"bLaw\":[";
            const Profile& g = genericProfile();
            for (int s = 0; s < 6; s++) web << (s ? "," : "") << "[" << juce::String (g.bLaw[s][0], 17) << "," << juce::String (g.bLaw[s][1], 17) << "]";
            web << "],\"prof\":[";
            for (int s = 0; s < 6; s++)
            {
                web << (s ? "," : "") << "[";
                for (int i = 0; i < PROFILE_PARTIALS; i++) web << (i ? "," : "") << juce::String (g.prof[s][i], 17);
                web << "]";
            }
            web << "]}";
            jamrack::GuitarProfile w;
            check (jamrack::GuitarProfileStore::fromJson (web, w) && w.name == "web" && w.measuredCount() == 6, "a web export without measured / tuning parses");
            check (! jamrack::GuitarProfileStore::fromJson ("{\"format\":\"other\"}", w), "another format is refused");
        }

        // 2. the tap: the raw input before GAIN, in order, while capturing only
        {
            Rig rig;
            rig.set (midpluck::params::id::gain, 0.25f);
            rig.prepare();
            rig.proc->guitar.startCapture();
            for (int b = 0; b < 4; ++b)
            {
                rig.buf.clear();
                rig.midi.clear();
                for (int i = 0; i < rig.block; ++i)
                    rig.buf.setSample (0, i, (float) (b * rig.block + i) * 1e-4f);
                rig.proc->processBlock (rig.buf, rig.midi);
            }
            std::vector<float> got (1024, 0.0f);
            const int n = rig.proc->guitar.readCapture (got.data(), 1024);
            check (n == 4 * rig.block, "tap: " + juce::String (n) + " samples read (expected " + juce::String (4 * rig.block) + ")");
            int wrong = 0;
            for (int i = 0; i < n; ++i)
                if (got[(size_t) i] != (float) i * 1e-4f) ++wrong;
            check (wrong == 0, "tap: the raw input before GAIN (" + juce::String (wrong) + " samples differ)");
            rig.proc->guitar.stopCapture();
            rig.runFor (0.05);
            check (rig.proc->guitar.readCapture (got.data(), 1024) == 0, "tap: nothing captured once stopped");
            rig.proc->guitar.startCapture();
            rig.run();
            check (rig.proc->guitar.readCapture (got.data(), 1024) == rig.block, "tap: a new capture starts empty");
        }

        // 3. a profile reaches the POLY engine: the generic profile as a file = the generic
        //    notes; a different profile = a different bank (different notes on a chord); the
        //    state keeps the id and puts it back; a missing file falls back to GENERIC
        {
            jamrack::GuitarProfile gen;
            gen.name = "generic as a file";
            gen.data.profile = genericProfile();
            for (int s = 0; s < 6; s++) gen.data.measured[s] = true;
            check (jamrack::GuitarProfileStore::save (gen, error), "save the generic profile: " + error);

            const auto take = loadTake (compTake, 48000.0);
            check (take.getNumSamples() > 0, "the comp take loads");
            if (take.getNumSamples() > 0)
            {
                const auto notesWith = [&] (const juce::String& id, std::vector<NoteOn>& out, bool& applied, juce::String& stateId)
                {
                    Rig rig;
                    rig.set (midpluck::params::id::mode, 1.0f);
                    rig.proc->setGuitarProfile (id);
                    rig.prepare();
                    warmPoly (rig);
                    applied = rig.proc->guitar.profileApplied();
                    runTake (rig, take, 6.0, out);
                    juce::MemoryBlock state;
                    rig.proc->getStateInformation (state);
                    // on the heap like the Rig's: a JamRackProcessor is larger than Windows' 1 MB stack
                    auto other = std::make_unique<JamRackProcessor>();
                    other->setStateInformation (state.getData(), (int) state.getSize());
                    stateId = other->getGuitarProfileId();
                };
                std::vector<NoteOn> plain, same, other;
                bool a1 = false, a2 = false, a3 = false;
                juce::String s1, s2, s3;
                notesWith ({}, plain, a1, s1);
                notesWith (gen.id, same, a2, s2);
                notesWith (p.id, other, a3, s3);
                check (a1 && a2 && a3, "the profile is applied after the warm-up");
                check (! plain.empty(), "POLY notes on the take: " + juce::String (plain.size()));
                const auto equal = [] (const std::vector<NoteOn>& x, const std::vector<NoteOn>& y)
                {
                    if (x.size() != y.size()) return false;
                    for (size_t i = 0; i < x.size(); ++i)
                        if (x[i].note != y[i].note || x[i].velocity != y[i].velocity) return false;
                    return true;
                };
                check (equal (plain, same), "the generic profile saved as a file gives the generic notes (" + juce::String (plain.size()) + " vs " + juce::String (same.size()) + ")");
                check (! equal (plain, other), "another profile changes the bank: the notes differ (" + juce::String (other.size()) + " notes)");
                check (s1.isEmpty() && s2 == gen.id && s3 == p.id, "the state keeps the profile id");
                jamrack::GuitarProfileStore::remove (p.id);
                auto gone = std::make_unique<JamRackProcessor>();
                gone->setGuitarProfile (p.id);
                check (gone->getGuitarProfileId().isEmpty() && gone->getGuitarProfileName().isEmpty(), "a missing profile file falls back to GENERIC");
            }
        }
        jamrack::GuitarProfileStore::setFolderForTests ({});
        tmp.deleteRecursively();
        return 0;
    }
}

int main (int argc, char** argv)
{
    std::set_terminate ([] { printBacktraceAndExit ("std::terminate"); });
    std::signal (SIGABRT, [] (int) { printBacktraceAndExit ("abort"); });
    juce::SystemStats::setApplicationCrashHandler ([] (void*) { printBacktraceAndExit ("crash"); });
    juce::ScopedJuceInitialiser_GUI gui;
    soundFontDir = JamRackProcessor::defaultSoundFontFolder();
    for (int i = 1; i + 1 < argc; ++i)
        if (juce::String (argv[i]) == "--soundfonts")
            soundFontDir = juce::File (juce::String (juce::CharPointer_UTF8 (argv[i + 1])));
    const juce::String group = argc > 1 ? juce::String (argv[1]) : juce::String();
    if (group == "sfz") testSfz();
    else if (group == "routing") testRouting();
    else if (group == "repeat") testRepeat();
    else if (group == "gm") testGm();
    else if (group == "state") testState();
    else if (group == "even") testEven();
    else if (group == "limiter") testLimiter();
    else if (group == "layout") testLayout();
    else if (group == "calibrate") testCalibrate();
    else if (group == "levels") measureLevels();
    else if (group == "fluidmin") testFluidMin (juce::String (argv[2]).getIntValue(), juce::String (argv[3]).getIntValue(), juce::String (argv[4]).getIntValue());
    else
    {
        std::fprintf (stderr, "usage: jamrack_tests sfz|routing|repeat|gm|state|even|limiter|layout [--soundfonts folder]\n");
        return 2;
    }
    std::printf ("%s: %d checks, %d failed\n", group.toRawUTF8(), checks, failures);
    return failures == 0 ? 0 : 1;
}
