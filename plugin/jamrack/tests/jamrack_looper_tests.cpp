// jamrack_looper_tests: the app's (stage B, JAMRACK_WITH_LOOPER=1) tests, one ctest per group:
//
//   jamrack_looper_tests metronome  the click grid: beat lengths, every click on its frame at
//                                   90 / 100 / 120 / 174 BPM (48 kHz) and 100 BPM (44.1 kHz),
//                                   the accent (1.9 kHz on beat 1, 1.3 kHz elsewhere), the
//                                   web's envelope (peaks, silent after 70 ms), inaudible grid
//   jamrack_looper_tests midilearn  MIDI LEARN: CC and PC bindings, momentary / toggle switches,
//                                   notes and other messages untouched, one binding per switch,
//                                   channels, the saved text
//   jamrack_looper_tests recorder   the WAV recorder: what is pushed on the "audio thread" is in
//                                   the file (24-bit), twice in a row, nothing dropped
//   jamrack_looper_tests pckeys     the computer keyboard (ui/PcKeyboard): the 20 note keys at the web's
//                                   positions and offsets, the AZERTY / QWERTY captions, the edges
//                                   (Ctrl ignored, octave, velocity, sustain, the looper keys, focus loss)
//   jamrack_looper_tests limiter    the safety limiter covers the click and the looper; no click in the WAV
//   jamrack_looper_tests app        the app's processor: its parameters, the track instruments'
//                                   factory sounds, the live notes to the armed track's
//                                   instrument (not to the rack), recording an instrument, the
//                                   footswitch CC consumed (notes pass to the MIDI out), the
//                                   metronome on the output only, the state round trip
//
// The LooperCore itself is tested against the web's cases by jamrack_looper_core_test.

#include "JamRackProcessor.h"
#include "looper/Looper.h"
#include "looper/Project.h"
#include "looper/BarCore.h"
#include "ui/ArrangeMath.h"
#include "looper/Metronome.h"
#include "looper/MidiLearn.h"
#include "looper/WavRecorder.h"
#include "ui/PcKeyboard.h"
#include "ui/AppContent.h"
#include "ui/GuitarStrip.h"
#include "ui/PianoRoll.h"
#include "JamRackEditor.h"
#include "../tools/ui_checks.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <memory>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <vector>

#if defined (__linux__)
 #include "linux/LinuxAudio.h"
namespace jamrack::tests { bool fakeKey (int scan, bool down); }   // xtest_keys_linux.cpp
#endif

namespace
{
    namespace rk = jamrack::rack;
    namespace lp = jamrack::looper;
    namespace lpp = jamrack::looper::params;

    int failures = 0, checks = 0;
   #if defined (__linux__)
    void testPcKeysX11 (jamrack::pckeys::PcKeyboard&);
    int testMidiPort();
   #endif

    void check (bool ok, const juce::String& what)
    {
        ++checks;
        static const bool verbose = juce::SystemStats::getEnvironmentVariable ("JAMRACK_TEST_VERBOSE", {}).isNotEmpty();   // every check, as it is made
        if (verbose)
        {
            std::printf ("%s  %s\n", ok ? "ok  " : "FAIL", what.toRawUTF8());
            std::fflush (stdout);
        }
        if (! ok)
        {
            ++failures;
            std::printf ("FAIL  %s\n", what.toRawUTF8());
        }
    }

    double magnitudeAt (const float* x, int n, double rate, double f)
    {
        double re = 0.0, im = 0.0;
        const double w = 2.0 * 3.14159265358979323846 * f / rate;
        for (int i = 0; i < n; ++i)
        {
            const double win = 0.5 - 0.5 * std::cos (2.0 * 3.14159265358979323846 * i / (n - 1));
            re += x[i] * win * std::cos (w * i);
            im -= x[i] * win * std::sin (w * i);
        }
        return std::sqrt (re * re + im * im);
    }

    //==============================================================================
    int testMetronome()
    {
        check (lp::Metronome::beatFrames (100.0, 48000.0) == 28800, "beat at 100 BPM, 48 kHz = 28800 frames");
        check (lp::Metronome::beatFrames (120.0, 48000.0) == 24000, "beat at 120 BPM = 24000 frames");
        check (lp::Metronome::beatFrames (90.0, 48000.0) == 32000, "beat at 90 BPM = 32000 frames");
        check (lp::Metronome::beatFrames (133.0, 48000.0) == 21654, "beat at 133 BPM = 21654 frames (rounded, as the web's SYNC)");
        check (lp::Metronome::beatFrames (100.0, 44100.0) == 26460, "beat at 100 BPM, 44.1 kHz = 26460 frames");

        struct Case { double bpm, rate; };
        for (const auto& c : { Case { 90, 48000 }, Case { 100, 48000 }, Case { 120, 48000 }, Case { 174, 48000 }, Case { 100, 44100 } })
        {
            lp::Metronome m;
            m.prepare (c.rate);
            m.period = lp::Metronome::beatFrames (c.bpm, c.rate);
            m.beatsPerBar = 4;
            const int beats = 9;
            const int total = (int) (m.period * beats + 128);
            std::vector<float> l ((size_t) total + 128, 0.0f), r ((size_t) total + 128, 0.0f);
            int met = 0;
            for (int at = 0; at < total; at += 128)
                met += m.render (l.data() + at, r.data() + at, 128, true, 1.0f);
            check (met >= beats, juce::String (c.bpm) + " BPM: " + juce::String (met) + " beats met");
            // onsets: the first non-zero sample after silence
            std::vector<long long> onsets;
            for (int i = 0; i < total; ++i)
                if (l[(size_t) i] != 0.0f && (i == 0 || l[(size_t) i - 1] == 0.0f))
                {
                    bool quietBefore = true;
                    for (int k = juce::jmax (0, i - 96); k < i; ++k)
                        quietBefore = quietBefore && l[(size_t) k] == 0.0f;
                    if (quietBefore)
                        onsets.push_back (i);
                }
            long long worst = 0;
            for (int k = 0; k < (int) std::min<size_t> (onsets.size(), (size_t) beats); ++k)
                worst = juce::jmax (worst, std::llabs (onsets[(size_t) k] - (k * m.period + 1)));
            check ((int) onsets.size() >= beats, juce::String (c.bpm) + " BPM @ " + juce::String (c.rate) + ": "
                                                     + juce::String ((int) onsets.size()) + " clicks found");
            check (worst == 0, juce::String (c.bpm) + " BPM @ " + juce::String (c.rate) + ": every click on its frame (worst "
                                   + juce::String (worst) + " samples)");
            // accent: 1.9 kHz on beat 1, 1.3 kHz on beat 2; peaks 0.5 and 0.32 (x gain 1)
            const int win = (int) (0.04 * c.rate);
            const float* b1 = l.data() + 1;
            const float* b2 = l.data() + m.period + 1;
            const bool accentOk = magnitudeAt (b1, win, c.rate, 1900.0) > 3.0 * magnitudeAt (b1, win, c.rate, 1300.0)
                               && magnitudeAt (b2, win, c.rate, 1300.0) > 3.0 * magnitudeAt (b2, win, c.rate, 1900.0);
            check (accentOk, juce::String (c.bpm) + " BPM: beat 1 at 1.9 kHz, beat 2 at 1.3 kHz");
            float p1 = 0.0f, p2 = 0.0f;
            for (int i = 0; i < win; ++i)
            {
                p1 = juce::jmax (p1, std::abs (b1[i]));
                p2 = juce::jmax (p2, std::abs (b2[i]));
            }
            check (std::abs (p1 - 0.5f) < 0.08f && std::abs (p2 - 0.32f) < 0.06f,
                   "peaks " + juce::String (p1, 3) + " (0.5) and " + juce::String (p2, 3) + " (0.32)");
            bool silentAfter = true;
            for (long long i = (long long) (0.0705 * c.rate) + 1; i < m.period; ++i)
                silentAfter = silentAfter && l[(size_t) i] == 0.0f;
            check (silentAfter, juce::String (c.bpm) + " BPM: the click ends at 70 ms");
            bool sameLR = true;
            for (int i = 0; i < total; ++i)
                sameLR = sameLR && l[(size_t) i] == r[(size_t) i];
            check (sameLR, "the click is the same on both sides");
            std::printf ("metronome %5.1f BPM @ %5.0f Hz: period %lld, %d clicks, worst onset error %lld samples, peaks %.3f / %.3f\n",
                         c.bpm, c.rate, m.period, (int) onsets.size(), worst, p1, p2);
        }
        {
            lp::Metronome m;
            m.prepare (48000.0);
            m.period = 24000;
            std::vector<float> l (48000, 0.0f), r (48000, 0.0f);
            int met = 0;
            for (int at = 0; at < 48000; at += 128)
                met += m.render (l.data() + at, r.data() + at, juce::jmin (128, 48000 - at), false, 1.0f);
            bool silent = true;
            for (float v : l) silent = silent && v == 0.0f;
            check (silent && met == 2 && m.clock == 48000, "inaudible: no sound, the grid still counts (2 beats in 1 s at 120 BPM)");
        }
        return 0;
    }

    //==============================================================================
    int testMidiLearn()
    {
        using lp::Action;
        using lp::Binding;
        {
            Binding b;
            b.kind = Binding::cc;
            b.channel = 16;
            b.number = 127;
            b.momentary = true;
            check (Binding::unpack (b.pack()) == b, "pack / unpack CC 127 ch 16 momentary");
            b.kind = Binding::pc;
            b.channel = 1;
            b.number = 0;
            b.momentary = false;
            check (Binding::unpack (b.pack()) == b, "pack / unpack PC 0 ch 1");
            check (Binding::unpack (0).kind == Binding::none, "0 = no binding");
        }
        const double sr = 48000.0;
        const auto msg = [] (int status, int d1, int d2) { return std::array<juce::uint8, 3> { (juce::uint8) status, (juce::uint8) d1, (juce::uint8) d2 }; };
        lp::MidiLearn ml;
        bool consumed = false;
        long long t = 0;

        // a momentary switch: 127 when pressed, 0 when released
        ml.learn (Action::recPlay);
        auto m = msg (0xB0, 80, 127);
        check (ml.handle (m.data(), 3, t, sr, consumed) == -1 && consumed, "learning: the first CC is taken, nothing runs");
        check (ml.learningAction() == -1, "learning ends after one message");
        auto b = ml.get (Action::recPlay);
        check (b.kind == Binding::cc && b.number == 80 && b.channel == 1 && ! b.momentary, "REC / PLAY bound to CC 80 ch 1 (toggle so far)");
        t += (long long) (0.2 * sr);
        m = msg (0xB0, 80, 0);
        check (ml.handle (m.data(), 3, t, sr, consumed) == -1 && consumed, "the release just after: consumed, nothing runs");
        check (ml.get (Action::recPlay).momentary, "the release made it a momentary switch");
        t += (long long) sr;
        m = msg (0xB0, 80, 127);
        check (ml.handle (m.data(), 3, t, sr, consumed) == (int) Action::recPlay && consumed, "pressed: REC / PLAY");
        m = msg (0xB0, 80, 0);
        check (ml.handle (m.data(), 3, t + 100, sr, consumed) == -1 && consumed, "released: swallowed");

        // a toggle (latching) switch: 127 and 0 on alternate presses
        ml.learn (Action::stopPlay);
        m = msg (0xB0, 81, 127);
        ml.handle (m.data(), 3, t, sr, consumed);
        t += (long long) (4.0 * sr);                     // the next press, after the 3 s window
        m = msg (0xB0, 81, 0);
        check (ml.handle (m.data(), 3, t, sr, consumed) == (int) Action::stopPlay && consumed, "toggle switch: the 0 press triggers");
        m = msg (0xB0, 81, 127);
        check (ml.handle (m.data(), 3, t + 9000, sr, consumed) == (int) Action::stopPlay, "toggle switch: the 127 press triggers");
        check (! ml.get (Action::stopPlay).momentary, "still a toggle switch");

        // what passes untouched
        m = msg (0x90, 60, 100);
        check (ml.handle (m.data(), 3, t, sr, consumed) == -1 && ! consumed, "a note on the same channel passes");
        m = msg (0xB0, 82, 127);
        check (ml.handle (m.data(), 3, t, sr, consumed) == -1 && ! consumed, "an unbound CC passes");
        m = msg (0xB1, 80, 127);
        check (ml.handle (m.data(), 3, t, sr, consumed) == -1 && ! consumed, "the same CC on channel 2 passes");
        m = msg (0xE0, 0, 64);
        check (ml.handle (m.data(), 3, t, sr, consumed) == -1 && ! consumed, "pitch bend passes");

        // program changes
        ml.learn (Action::undo);
        const juce::uint8 pc5[2] = { 0xC0, 5 }, pc6[2] = { 0xC0, 6 };
        ml.handle (pc5, 2, t, sr, consumed);
        check (ml.get (Action::undo).kind == Binding::pc && ml.get (Action::undo).number == 5, "UNDO bound to PC 6 (number 5)");
        check (ml.handle (pc5, 2, t + 10, sr, consumed) == (int) Action::undo && consumed, "PC 5: UNDO");
        check (ml.handle (pc6, 2, t + 20, sr, consumed) == -1 && ! consumed, "PC 6 passes");

        // one action per switch: learning CC 80 for CLEAR takes it from REC / PLAY
        ml.learn (Action::clear);
        m = msg (0xB0, 80, 127);
        ml.handle (m.data(), 3, t + 30, sr, consumed);
        check (ml.get (Action::clear).number == 80 && ml.get (Action::recPlay).kind == Binding::none, "CC 80 moved from REC / PLAY to CLEAR");

        // the saved text
        ml.setMomentary (Action::clear, true);
        const auto text = ml.save();
        lp::MidiLearn other;
        other.load (text);
        bool same = true;
        for (int a = 0; a < (int) Action::count; ++a)
            same = same && other.get ((Action) a) == ml.get ((Action) a);
        check (same, "save / load round trip (" + juce::String (text) + ")");
        other.load ("garbage;recPlay=xx:1:2;undo=cc:99:1;tap=cc:1:200;stopPlay=pc:2:7");
        check (other.get (Action::stopPlay).kind == Binding::pc && other.get (Action::stopPlay).channel == 2
                   && other.get (Action::undo).kind == Binding::none && other.get (Action::tap).kind == Binding::none,
               "bad entries are ignored, good ones kept");
        std::printf ("midilearn: saved \"%s\"\n", text.c_str());
        return 0;
    }

    //==============================================================================
    int testRecorder()
    {
        const double sr = 48000.0;
        lp::WavRecorder rec;
        rec.prepare (sr);
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("jamrack_looper_tests");
        dir.createDirectory();
        for (int run = 0; run < 2; ++run)
        {
            const auto file = dir.getChildFile ("rec" + juce::String (run) + ".wav");
            juce::String error;
            check (rec.start (file, error), "recording starts (" + error + ")");
            const int total = (int) (2.5 * sr);
            std::vector<float> l ((size_t) total), r ((size_t) total);
            for (int i = 0; i < total; ++i)
            {
                l[(size_t) i] = 0.5f * (float) std::sin (2.0 * 3.14159265358979323846 * 440.0 * i / sr);
                r[(size_t) i] = -0.25f * (float) std::sin (2.0 * 3.14159265358979323846 * (330.0 + 110.0 * run) * i / sr);
            }
            for (int at = 0; at < total; at += 128)
            {
                rec.push (l.data() + at, r.data() + at, juce::jmin (128, total - at));
                if ((at / 128) % 32 == 0)
                    juce::Thread::sleep (1);       // the writer drains as it would in real time
            }
            rec.stop();
            check (rec.droppedFrames() == 0, "nothing dropped");
            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
            check (reader != nullptr, "the WAV opens");
            if (reader == nullptr)
                continue;
            check ((int) reader->lengthInSamples == total && reader->numChannels == 2 && reader->sampleRate == sr
                       && reader->bitsPerSample == 24,
                   "the WAV holds " + juce::String ((int) reader->lengthInSamples) + " frames, 2 channels, 24-bit (" + juce::String (total) + " pushed)");
            juce::AudioBuffer<float> back (2, (int) reader->lengthInSamples);
            reader->read (&back, 0, back.getNumSamples(), 0, true, true);
            double worst = 0.0;
            for (int i = 0; i < juce::jmin (total, back.getNumSamples()); ++i)
                worst = juce::jmax (worst, (double) std::abs (back.getSample (0, i) - l[(size_t) i]),
                                    (double) std::abs (back.getSample (1, i) - r[(size_t) i]));
            check (worst < 2.0 / 8388608.0, "the samples read back (24-bit): worst error " + juce::String (worst * 8388608.0, 2) + " LSB");
            std::printf ("recorder run %d: %d frames written, worst error %.2f LSB (24-bit)\n", run, (int) reader->lengthInSamples,
                         worst * 8388608.0);
        }
        return 0;
    }

    //==============================================================================
    // The app's processor, driven block by block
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
        float get (const juce::String& id) const
        {
            auto* p = proc->apvts.getParameter (id);
            return p != nullptr ? p->convertFrom0to1 (p->getValue()) : -999.0f;
        }
        void prepare()
        {
            proc->setRateAndBufferSizeDetails (rate, block);
            proc->prepareToPlay (rate, block);
            proc->waitForResources (20000);
        }
        /** One block; MIDI events (status, d1, d2, offset); the output MIDI stays in `midi`. */
        double run (std::initializer_list<std::array<int, 4>> events = {}, float input = 0.0f)
        {
            buf.clear();
            if (input != 0.0f)
                for (int i = 0; i < block; ++i)
                    buf.setSample (0, i, input * (float) std::sin (0.05 * i));
            midi.clear();
            for (const auto& e : events)
                midi.addEvent (juce::MidiMessage ((juce::uint8) e[0], (juce::uint8) e[1], (juce::uint8) e[2]), e[3]);
            proc->processBlock (buf, midi);
            proc->looperIdle();
            double peak = 0.0;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < block; ++i)
                    peak = juce::jmax (peak, (double) std::abs (buf.getSample (ch, i)));
            return peak;
        }
        double runV (const std::vector<std::array<int, 4>>& events, float input = 0.0f)
        {
            buf.clear();
            if (input != 0.0f)
                for (int i = 0; i < block; ++i)
                    buf.setSample (0, i, input * (float) std::sin (0.05 * i));
            midi.clear();
            for (const auto& e : events)
                midi.addEvent (juce::MidiMessage ((juce::uint8) e[0], (juce::uint8) e[1], (juce::uint8) e[2]), e[3]);
            proc->processBlock (buf, midi);
            proc->looperIdle();
            return 0.0;
        }
        double runFor (double seconds)
        {
            double peak = 0.0;
            for (int i = 0; i < (int) (seconds * rate / block); ++i)
                peak = juce::jmax (peak, run());
            return peak;
        }
        lp::Looper& looper() { return proc->getLooper(); }
    };

    int testApp()
    {
        Rig rig;
        auto& p = *rig.proc;
        const int params = p.getParameters().size();
        check (params == 218 + 6 * rk::numSlotParams + 7 + 6 * lpp::numTrackParams,
               "the app's parameters: the plugins' 218 + 144 track instruments + 73 looper (" + juce::String (params) + ")");
        check ((int) rig.get (rk::slotParamId (8, rk::pEngine)) == rk::engineSfz && (int) rig.get (rk::slotParamId (8, rk::pSfzBank)) == 2
                   && (int) rig.get (rk::slotParamId (8, rk::pOctave)) == -1,
               "track 1: SFZ Synth Basses, an octave down");
        check ((int) rig.get (rk::slotParamId (9, rk::pEngine)) == rk::engineGm && (int) rig.get (rk::slotParamId (9, rk::pGmSound)) == 48,
               "track 2: GM String ensemble");
        check ((int) rig.get (rk::slotParamId (10, rk::pEngine)) == rk::engineAnalog
                   && (int) rig.get (rk::slotParamId (10, rk::pPreset)) == jamrack::synth::presetIndex ("supersaw"),
               "track 3: ANALOG Supersaw Lead");
        check ((int) rig.get (lpp::trackParamId (5, lpp::tSrc)) == lpp::sourceAudioIn, "track 6: AUDIO IN");
        check ((int) rig.get (lpp::id::bars) == 4 && (int) rig.get (lpp::id::metMode) == lpp::metRecording
                   && (int) rig.get (lpp::id::countIn) == 0 && (int) rig.get (lpp::id::afterRec) == lpp::afterPlay,
               "defaults: LENGTH 4 bars, METRONOME REC ONLY, COUNT-IN OFF, REC > PLAY");

        rig.set (lpp::id::bars, 1.0f);                 // 1 bar of 4 at 100 BPM: 2.4 s
        rig.prepare();
        rig.run();
        const auto* core = rig.looper().getCore();
        check (core != nullptr && core->length == 4 * 28800 && core->bar == 4 * 28800,
               "1 bar of 4 at 100 BPM, 48 kHz: the loop is 115200 frames");
        check (rig.looper().memoryBytes() > 0, "loop memory: " + juce::String ((double) rig.looper().memoryBytes() / 1048576.0, 1) + " MB");
        const auto& rack = p.getRack();

        // the live notes: no track armed -> the rack; track 2 armed -> its instrument only
        rig.run ({ { 0x90, 60, 100, 3 } });
        check (rack.soundingNote (0, 60) == 60 && rack.soundingNote (9, 60) == -1, "no track armed: the rack's module plays");
        rig.run ({ { 0x80, 60, 0, 0 } });
        rig.looper().post (lp::Looper::Cmd::arm, 1);
        rig.run();
        check (rig.looper().getArmed() == 1, "track 2 armed");
        rig.run ({ { 0x90, 62, 100, 0 } });
        check (rack.soundingNote (9, 62) == 62 && rack.soundingNote (0, 62) == -1, "track 2 armed: its instrument plays, the rack does not");
        rig.run ({ { 0x80, 62, 0, 0 } });
        check (rack.soundingNote (9, 62) == -1, "the note-off reaches it");
        rig.run ({ { 0x90, 65, 100, 0 } });
        rig.looper().post (lp::Looper::Cmd::arm, -1);
        rig.run();
        rig.run ({ { 0x80, 65, 0, 0 } });
        check (rack.soundingNote (9, 65) == -1, "a note held while the arm changed still ends");

        // a take on track 4 (GM piano): one bar, then PLAY; its notes stored
        rig.looper().post (lp::Looper::Cmd::rec, 3);
        rig.run();
        check (rig.looper().getArmed() == 3 && core->running && core->track (3).mode == lp::Mode::rec,
               "REC on track 4 with the transport stopped: armed, the transport runs, the take records");
        int notesPlayed = 0;
        for (int b = 0; b < 900 && core->track (3).mode != lp::Mode::play; ++b)
        {
            if (b % 60 == 10 && notesPlayed < 12)
            {
                rig.run ({ { 0x90, 60 + notesPlayed, 100, 5 } });
                ++notesPlayed;
            }
            else if (b % 60 == 40)
                rig.run ({ { 0x80, 60 + notesPlayed - 1, 0, 7 } });
            else
                rig.run();
        }
        check (core->track (3).mode == lp::Mode::play && core->track (3).has, "after one bar the take goes to PLAY by itself");
        double energy = 0.0;
        for (long long i = 0; i < core->length; ++i)
            energy += (double) core->track (3).L[i] * core->track (3).L[i];
        check (energy > 1.0, "the loop holds the piano (energy " + juce::String (energy, 2) + ")");
        const auto& lane = rig.looper().lane (3);
        check (lane.count.load() >= notesPlayed - 1 && lane.count.load() <= notesPlayed,
               "the take's notes are stored with it (" + juce::String (lane.count.load()) + " of " + juce::String (notesPlayed) + " played)");
        check (rack.soundingNote (0, 60) == -1, "the rack's module stayed silent while track 4 recorded");

        // a footswitch: learnt, consumed, notes pass
        rig.looper().learn.learn (lp::Action::nextTrack);
        rig.run ({ { 0xB0, 85, 127, 0 } });
        rig.run ({ { 0xB0, 85, 0, 10 } });
        check (rig.looper().learn.get (lp::Action::nextTrack).number == 85 && rig.looper().learn.get (lp::Action::nextTrack).momentary,
               "NEXT TRACK learnt on CC 85 (momentary)");
        const int before = rig.looper().getArmed();
        rig.run ({ { 0xB0, 85, 127, 0 }, { 0x91, 70, 90, 20 } });
        bool ccOut = false, noteOut = false;
        for (const auto meta : rig.midi)
        {
            ccOut = ccOut || (meta.numBytes == 3 && (meta.data[0] & 0xF0) == 0xB0 && meta.data[1] == 85);
            noteOut = noteOut || (meta.numBytes == 3 && meta.data[0] == 0x91 && meta.data[1] == 70);
        }
        check (rig.looper().getArmed() == (before + 1 > 5 ? -1 : before + 1), "the footswitch armed the next track ("
                                                                                  + juce::String (before) + " -> " + juce::String (rig.looper().getArmed()) + ")");
        check (! ccOut, "the footswitch's CC is not sent to the MIDI output");
        check (noteOut, "a note in the same block reaches the MIDI output");
        rig.run ({ { 0x81, 70, 0, 0 } });

        // the lock: a TEMPO change with a loop recorded is put back, and asked about
        const int asked = rig.looper().lockAsk.serial.load();
        rig.set (rk::master::tempo, 120.0f);
        rig.run();
        rig.run();
        check ((int) rig.get (rk::master::tempo) == 100 && rig.looper().lockAsk.serial.load() == asked + 1
                   && (int) rig.looper().lockAsk.bpm.load() == 120 && core->length == 4 * 28800,
               "locked: TEMPO 120 put back to 100, the change asked about, the loop unchanged");
        rig.set (lpp::id::bars, 2.0f);
        rig.run();
        rig.run();
        check ((int) rig.get (lpp::id::bars) == 1 && rig.looper().lockAsk.serial.load() == asked + 2, "locked: LENGTH put back too");
        rig.looper().post (lp::Looper::Cmd::tap);
        rig.runFor (0.5);
        rig.looper().post (lp::Looper::Cmd::tap);
        rig.run();
        rig.run();
        check ((int) rig.get (rk::master::tempo) == 100, "locked: TAP TEMPO does nothing");

        // the state: track instruments, mixers, metronome, armed track, MIDI LEARN, arrange view
        rig.looper().post (lp::Looper::Cmd::stop);
        rig.run();
        rig.set (rk::slotParamId (9, rk::pGmSound), 52.0f);
        rig.set (lpp::trackParamId (1, lpp::tVol), 0.5f);
        rig.set (lpp::trackParamId (2, lpp::tReverse), 1.0f);
        rig.set (lpp::id::metMode, (float) lpp::metAlways);
        rig.set (lpp::id::afterRec, (float) lpp::afterDub);
        rig.looper().uiScrollMode.store ((int) jamrack::arrange::Scroll::centre);
        rig.looper().uiZoom.store (4.0f);
        rig.looper().post (lp::Looper::Cmd::arm, 4);
        rig.run();
        juce::MemoryBlock saved;
        p.getStateInformation (saved);
        Rig other;
        other.proc->setStateInformation (saved.getData(), (int) saved.getSize());
        other.prepare();
        other.run();
        int differ = 0;
        const auto& pa = p.getParameters();
        const auto& pb = other.proc->getParameters();
        for (int i = 0; i < pa.size(); ++i)
            if (std::abs (pa[i]->getValue() - pb[i]->getValue()) > 1e-6f)
            {
                ++differ;
                std::printf ("  differs: %s\n", pa[i]->getName (64).toRawUTF8());
            }
        check (differ == 0, "state: every parameter back (" + juce::String (pa.size()) + ")");
        check (other.looper().getArmed() == 4, "state: track 5 armed again");
        check (other.looper().learn.get (lp::Action::nextTrack) == rig.looper().learn.get (lp::Action::nextTrack),
               "state: the MIDI LEARN bindings back");
        check (other.looper().uiScrollMode.load() == (int) jamrack::arrange::Scroll::centre && other.looper().uiZoom.load() == 4.0f,
               "state: the arrange view's scroll mode and zoom back");

        // an older app state (no LOOPER, no track parameters) loads with the factory tracks
        {
            Rig old;
            juce::XmlElement xml ("JAMRACK");
            auto* c = xml.createNewChildElement ("PARAM");
            c->setAttribute ("id", "mode");
            c->setAttribute ("value", 1);
            juce::MemoryBlock mb;
            juce::AudioProcessor::copyXmlToBinary (xml, mb);
            old.proc->setStateInformation (mb.getData(), (int) mb.getSize());
            check ((int) old.get (rk::slotParamId (9, rk::pGmSound)) == 48 && (int) old.get (lpp::trackParamId (5, lpp::tSrc)) == 1
                       && (int) old.get (lpp::id::bars) == 4,
                   "an older state: the factory track instruments, LENGTH 4 bars");
        }
        std::printf ("app: %d parameters, state %d bytes, loop memory %.1f MB (%.1f s)\n", params, (int) saved.getSize(),
                     (double) rig.looper().memoryBytes() / 1048576.0, rig.looper().secondsAllocated());
        return 0;
    }

    int testPcKeys()
    {
        namespace pk = jamrack::pckeys;
        // the web's NOTE_CODES: positions, PC scan codes (US positions) and offsets
        struct Expect { pk::Pos pos; int scan; int note; };
        const Expect notes[] = {
            { pk::Pos::KeyA, 0x1E, 0 }, { pk::Pos::KeyW, 0x11, 1 }, { pk::Pos::KeyS, 0x1F, 2 }, { pk::Pos::KeyE, 0x12, 3 },
            { pk::Pos::KeyD, 0x20, 4 }, { pk::Pos::KeyF, 0x21, 5 }, { pk::Pos::KeyT, 0x14, 6 }, { pk::Pos::KeyG, 0x22, 7 },
            { pk::Pos::KeyY, 0x15, 8 }, { pk::Pos::KeyH, 0x23, 9 }, { pk::Pos::KeyU, 0x16, 10 }, { pk::Pos::KeyJ, 0x24, 11 },
            { pk::Pos::KeyK, 0x25, 12 }, { pk::Pos::KeyO, 0x18, 13 }, { pk::Pos::KeyL, 0x26, 14 }, { pk::Pos::KeyP, 0x19, 15 },
            { pk::Pos::Semicolon, 0x27, 16 }, { pk::Pos::Quote, 0x28, 17 }, { pk::Pos::BracketRight, 0x1B, 18 },
            { pk::Pos::Backslash, 0x2B, 19 },
        };
        bool tableOk = true;
        for (const auto& e : notes)
            tableOk = tableOk && pk::info (e.pos).scan == e.scan && pk::info (e.pos).note == e.note && pk::noteForScan (e.scan) == e.note
                   && pk::posForScan (e.scan) == e.pos;
        check (tableOk, "the 20 note keys: positions, scan codes and offsets as the web's NOTE_CODES");
        check (pk::noteForScan (0x2C) == -1 && pk::noteForScan (0x39) == -1 && pk::noteForScan (0x02) == -1,
               "Z, Space and the digits are not note keys");

        // captions: the web's AZERTY_LABELS / QWERTY_LABELS
        const auto row = [] (std::initializer_list<pk::Pos> ps, bool azerty)
        {
            juce::StringArray a;
            for (auto p : ps)
                a.add (pk::tableCaption (p, azerty));
            return a.joinIntoString (" ");
        };
        using P = pk::Pos;
        const std::initializer_list<P> white { P::KeyA, P::KeyS, P::KeyD, P::KeyF, P::KeyG, P::KeyH, P::KeyJ, P::KeyK, P::KeyL,
                                               P::Semicolon, P::Quote, P::Backslash };
        const std::initializer_list<P> black { P::KeyW, P::KeyE, P::KeyT, P::KeyY, P::KeyU, P::KeyO, P::KeyP, P::BracketRight };
        const std::initializer_list<P> others { P::KeyZ, P::KeyX, P::KeyC, P::KeyV, P::KeyQ, P::KeyR, P::KeyI, P::BracketLeft };
        const auto azWhite = row (white, true), azBlack = row (black, true), azOther = row (others, true);
        const auto qwWhite = row (white, false), qwBlack = row (black, false), qwOther = row (others, false);
        check (azWhite == juce::String (juce::CharPointer_UTF8 ("Q S D F G H J K L M \xc3\x99 *")), "AZERTY white keys: " + azWhite);
        check (azBlack == "Z E T Y U O P $", "AZERTY black keys: " + azBlack);
        check (azOther == "W X C V A R I ^", "AZERTY other keys: " + azOther);
        check (qwWhite == "A S D F G H J K L ; ' \\", "QWERTY white keys: " + qwWhite);
        check (qwBlack == "W E T Y U O P ]", "QWERTY black keys: " + qwBlack);
        check (qwOther == "Z X C V Q R I [", "QWERTY other keys: " + qwOther);
        check (row ({ P::Digit1, P::Digit2, P::Digit3, P::Digit4, P::Digit5, P::Digit6 }, true)
                   == juce::String (juce::CharPointer_UTF8 ("& \xc3\x89 \" ' ( -")),
               "AZERTY digit row: & É \" ' ( -");

        // the edge detector
        pk::PcKeyboard kb;
        std::vector<std::pair<int, int>> ons;
        std::vector<int> offs, arms;
        int sustainOn = 0, sustainOff = 0, undos = 0, recs = 0, clears = 0;
        kb.noteOn = [&ons] (int n, int v) { ons.push_back ({ n, v }); };
        kb.noteOff = [&offs] (int n) { offs.push_back (n); };
        kb.sustain = [&] (bool d) { (d ? sustainOn : sustainOff)++; };
        kb.armTrack = [&arms] (int t) { arms.push_back (t); };
        kb.undo = [&undos] { ++undos; };
        kb.recPlay = [&recs] { ++recs; };
        kb.clearTrack = [&clears] { ++clears; };
        bool down[pk::numPos] = {};
        const auto press = [&] (P p, bool d, bool mod = false, bool ctrl = false, bool logicalZ = false)
        {
            down[(int) p] = d;
            kb.updateWith (down, mod, ctrl, logicalZ);
        };
        press (P::KeyA, true);
        kb.updateWith (down, false, false);          // auto-repeat: the same state, nothing new
        press (P::KeyA, false);
        press (P::Backslash, true);
        press (P::Backslash, false);
        check (ons.size() == 2 && ons[0] == std::make_pair (60, 100) && ons[1] == std::make_pair (79, 100) && offs == std::vector<int> ({ 60, 79 }),
               "octave 4: KeyA = C4 (60), Backslash = G5 (79), velocity 100, one note per press");
        press (P::KeyA, true, true);
        press (P::KeyA, false, true);
        check (ons.size() == 2 && offs.size() == 2, "a note key with Ctrl / Alt held plays nothing");
        press (P::KeyZ, true);
        press (P::KeyZ, false);
        press (P::KeyA, true);
        press (P::KeyA, false);
        check (kb.octave == 3 && ons.back().first == 48, "Z: octave 3, KeyA = C3 (48)");
        press (P::KeyX, true); press (P::KeyX, false);
        press (P::KeyX, true); press (P::KeyX, false);
        press (P::KeyC, true); press (P::KeyC, false);
        check (kb.octave == 5 && kb.velocity == 90, "X twice: octave 5; C: velocity 90");
        for (int i = 0; i < 6; ++i)
        {
            press (P::KeyV, true);
            press (P::KeyV, false);
        }
        check (kb.velocity == 127, "V: velocity up to 127 at most");
        press (P::KeyA, true);            // C5 = 72
        press (P::KeyZ, true);            // octave 4 while it is held
        press (P::KeyZ, false);
        press (P::KeyA, false);
        check (ons.back().first == 72 && offs.back() == 72, "a note held across an octave change ends as it started (72)");
        press (P::Space, true);
        press (P::Space, false);
        check (sustainOn == 1 && sustainOff == 1, "Space: sustain down, then up");
        // QWERTY: the key printed Z is the physical Z position
        press (P::KeyZ, true, true, true, true);
        press (P::KeyZ, false, true, true, false);
        check (undos == 1 && kb.octave == 4, "QWERTY, Ctrl + Z: UNDO, the octave stays");
        // AZERTY: the physical Z position is printed W (octave down), the key printed Z is the
        // physical W position (a black key)
        const size_t onsBefore = ons.size();
        press (P::KeyZ, true, true, true, false);
        press (P::KeyZ, false, true, true, false);
        check (undos == 1 && kb.octave == 4, "AZERTY, Ctrl + the key printed W (physical Z, octave down): no UNDO, the octave stays");
        press (P::KeyW, true, true, true, true);
        press (P::KeyW, false, true, true, false);
        check (undos == 2 && kb.octave == 4 && ons.size() == onsBefore, "AZERTY, Ctrl + the key printed Z (physical W): UNDO, no note");
        press (P::KeyW, true, false, false, true);
        press (P::KeyW, false, false, false, false);
        check (undos == 2 && ons.size() == onsBefore + 1 && ons.back().first == 61, "AZERTY, the key printed Z alone: C#4, no UNDO");
        press (P::KeyZ, true);
        press (P::KeyZ, false);
        check (kb.octave == 3 && undos == 2, "AZERTY, the key printed W alone: octave down, no UNDO");
        kb.octave = 4;
        press (P::Digit3, true); press (P::Digit3, false);
        press (P::Enter, true); press (P::Enter, false);
        press (P::Backspace, true); press (P::Backspace, false);
        check (arms == std::vector<int> ({ 2 }) && recs == 1 && clears == 1, "digit 3: arm track 3; Enter: REC / PLAY; Backspace: CLEAR");
        press (P::KeyS, true);
        press (P::Space, true);
        const size_t offsBefore = offs.size();
        kb.releaseAll();
        check (offs.size() == offsBefore + 1 && sustainOff == 2, "losing the focus releases the keys held and the pedal");
        // captions on the keys of the on-screen keyboard
        kb.octave = 4;
        kb.layout = pk::Layout::azerty;
        kb.refreshCaptions();
        const bool az = kb.captionForNote (60) == "Q" && kb.captionForNote (61) == "Z" && kb.captionForNote (79) == "*"
                     && kb.captionForNote (59).isEmpty() && kb.captionForNote (80).isEmpty();
        kb.layout = pk::Layout::qwerty;
        kb.refreshCaptions();
        const bool qw = kb.captionForNote (60) == "A" && kb.captionForNote (61) == "W" && kb.captionForNote (79) == "\\";
        check (az && qw, "on-screen captions: C4 = Q / A, C#4 = Z / W, G5 = * / \\ (AZERTY / QWERTY), nothing outside the row");
        // this PC's layout (AUTO), for the record
        kb.layout = pk::Layout::automatic;
        kb.refreshCaptions();
        juce::StringArray autoRow;
        for (auto p : white)
            autoRow.add (kb.caption (p));
        std::printf ("pckeys: this PC's layout: %s; AUTO captions of the white keys: %s\n", pk::systemLayoutName().toRawUTF8(),
                     autoRow.joinIntoString (" ").toRawUTF8());
        check (kb.layoutLabel().startsWith ("AUTO"), "AUTO label: " + kb.layoutLabel());
        // the key of Ctrl + Z on this PC: the one that types "z" (on AZERTY the physical W position)
        const int zScan = kb.undoScan();
        const auto zPos = pk::posForScan (zScan);
        const auto zCaption = zPos != P::count ? pk::systemCaption (zPos) : juce::String();
        std::printf ("pckeys: Ctrl + Z on this PC: scan code 0x%02X (%s position, types \"%s\")\n", zScan,
                     zPos != P::count ? pk::info (zPos).code : "other", zCaption.toRawUTF8());
       #if defined (__linux__)
        if (pk::systemLayoutName().isEmpty())
            std::printf ("pckeys: no X display, the system layout is not checked (run under xvfb-run)\n");
        else
       #endif
        check (zPos == P::count || zCaption == "Z", "the UNDO key types Z on this PC's layout (" + zCaption + ")");
        if (pk::systemLayoutName() == "AZERTY")
            check (zScan == pk::info (P::KeyW).scan, "AZERTY: Ctrl + Z is the physical W position (the key left of E)");
       #if defined (__linux__)
        testPcKeysX11 (kb);
       #endif
        return 0;
    }

   #if defined (__linux__)
    /** Runs the message loop for `ms` milliseconds (MIDI device lists are updated through it). */
    void pumpMessages (int ms)
    {
        juce::Timer::callAfterDelay (ms, [] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
        juce::MessageManager::getInstance()->runDispatchLoop();
    }

    /** Linux: the virtual MIDI port "JamRack MIDI Out" (linux/LinuxAudio.h) gets the processor's MIDI
     *  output (extraMidiOutput, sent from processBlock), another program sees and reads it (here a
     *  JUCE MIDI input of this process, through the ALSA sequencer), and the app never takes it as
     *  one of its own MIDI inputs (a loop). */
    int testMidiPort()
    {
        namespace la = jamrack::linuxaudio;
        auto port = la::createVirtualMidiOut();
        if (port == nullptr)
        {
            std::printf ("midiport: no ALSA sequencer here, nothing checked\n");
            return 0;
        }
        juce::MidiDeviceInfo found;
        for (int i = 0; i < 20 && found.identifier.isEmpty(); ++i)
        {
            for (const auto& d : juce::MidiInput::getAvailableDevices())
                if (d.name == la::virtualMidiOutName)
                    found = d;
            if (found.identifier.isEmpty())
                pumpMessages (50);
        }
        check (found.identifier.isNotEmpty(), "\"JamRack MIDI Out\" is listed for the other programs (ALSA sequencer)");
        if (found.identifier.isEmpty())
            return 0;

        struct Collector final : juce::MidiInputCallback
        {
            std::atomic<int> ons { 0 }, offs { 0 }, note { -1 };
            void handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& m) override
            {
                if (m.isNoteOn()) { ++ons; note = m.getNoteNumber(); }
                else if (m.isNoteOff()) ++offs;
            }
        } collector;
        auto in = juce::MidiInput::openDevice (found.identifier, &collector);
        check (in != nullptr, "another client opens \"JamRack MIDI Out\"");
        if (in == nullptr)
            return 0;
        in->start();

        Rig rig;
        rig.prepare();
        rig.proc->extraMidiOutput.store (port.get());
        rig.run ({ { 0x90, 64, 100, 10 } });          // a keyboard's note: played and sent out
        for (int i = 0; i < 4; ++i) rig.run();
        rig.run ({ { 0x80, 64, 0, 0 } });
        for (int i = 0; i < 4; ++i) rig.run();
        for (int i = 0; i < 20 && collector.offs.load() == 0; ++i)
            pumpMessages (25);
        rig.proc->extraMidiOutput.store (nullptr);
        rig.run ({ { 0x90, 65, 100, 0 } });          // no port any more: nothing more arrives
        pumpMessages (100);
        check (collector.ons.load() == 1 && collector.note.load() == 64 && collector.offs.load() == 1,
               "the processor's MIDI output reaches \"JamRack MIDI Out\": note 64 on, then off ("
                   + juce::String (collector.ons.load()) + " on, " + juce::String (collector.offs.load()) + " off)");
        in->stop();
        in = nullptr;

        // the settings would list it among the MIDI inputs: JamRack switches it off (a loop)
        juce::AudioDeviceManager dm;
        dm.setMidiInputDeviceEnabled (found.identifier, true);
        const bool wasOn = dm.isMidiInputDeviceEnabled (found.identifier);
        la::disableOwnPortAsInput (dm, port.get());
        check (wasOn && ! dm.isMidiInputDeviceEnabled (found.identifier),
               "enabled as one of JamRack's MIDI inputs, the port is switched off again (no loop)");
        return 0;
    }

    /** Linux: the layout an X server made for the test was given (JAMRACK_TEST_LAYOUT, setxkbmap
     *  fr / de / us), and the physical key state through XTest (JAMRACK_TEST_XTEST=1). */
    void testPcKeysX11 (jamrack::pckeys::PcKeyboard& kb)
    {
        namespace pk = jamrack::pckeys;
        using P = pk::Pos;
        const auto expected = juce::SystemStats::getEnvironmentVariable ("JAMRACK_TEST_LAYOUT", {});
        if (expected.isNotEmpty())
        {
            check (pk::systemLayoutName() == expected, "X11: the layout read through XKB is " + expected + " (" + pk::systemLayoutName() + ")");
            const P zAt = expected == "AZERTY" ? P::KeyW : expected == "QWERTZ" ? P::KeyY : P::KeyZ;
            check (kb.undoScan() == pk::info (zAt).scan, juce::String ("X11 ") + expected + ": Ctrl + Z on the "
                                                           + pk::info (zAt).code + " position (the key printed Z)");
            juce::StringArray row;
            for (auto p : { P::KeyA, P::KeyW, P::KeyY, P::KeyZ, P::Semicolon, P::Quote, P::BracketLeft, P::Digit2 })
                row.add (pk::systemCaption (p));
            const juce::String want = expected == "AZERTY" ? juce::String (juce::CharPointer_UTF8 ("Q Z Y W M \xc3\x99 ^ \xc3\x89"))
                                    : expected == "QWERTZ" ? juce::String (juce::CharPointer_UTF8 ("A W Z Y \xc3\x96 \xc3\x84 \xc3\x9c 2"))
                                                           : juce::String ("A W Y Z ; ' [ 2");
            check (row.joinIntoString (" ") == want, "X11 " + expected + ": captions of KeyA KeyW KeyY KeyZ ; ' [ 2: "
                                                       + row.joinIntoString (" ") + " (want " + want + ")");
        }
        if (juce::SystemStats::getEnvironmentVariable ("JAMRACK_TEST_XTEST", {}) != "1")
            return;
        if (! jamrack::tests::fakeKey (pk::info (P::Space).scan, false))
        {
            check (false, "X11: XTest available on the test's X server");
            return;
        }
        // every position, alone: down through XQueryKeymap at that position only, then up
        bool alone = true;
        juce::String wrong;
        for (int i = 0; i < pk::numPos; ++i)
        {
            const P p = (P) i;
            jamrack::tests::fakeKey (pk::info (p).scan, true);
            pk::snapshotKeys();
            for (int j = 0; j < pk::numPos; ++j)
                if (pk::isDown ((P) j) != (j == i))
                {
                    alone = false;
                    wrong << pk::info (p).code << " ";
                }
            jamrack::tests::fakeKey (pk::info (p).scan, false);
            pk::snapshotKeys();
            if (pk::isDown (p))
            {
                alone = false;
                wrong << pk::info (p).code << "(stuck) ";
            }
        }
        check (alone, "X11: each of the 37 positions is down alone while its key is pressed, up after " + wrong);
        // modifiers: Ctrl (left 0x1D, right 0xE01D = keycode 105), Alt (0x38), the Windows key (0xE05B = keycode 133)
        const auto withKey = [] (int scan, std::function<bool()> test)
        {
            jamrack::tests::fakeKey (scan, true);
            pk::snapshotKeys();
            const bool r = test();
            jamrack::tests::fakeKey (scan, false);
            pk::snapshotKeys();
            return r;
        };
        pk::snapshotKeys();
        const bool none = ! pk::isModifierDown() && ! pk::isCtrlDown();
        const bool ctrlL = withKey (0x1D, [] { return pk::isCtrlDown() && pk::isModifierDown(); });
        const bool ctrlR = withKey (105 - 8, [] { return pk::isCtrlDown() && pk::isModifierDown(); });
        const bool alt = withKey (0x38, [] { return ! pk::isCtrlDown() && pk::isModifierDown(); });
        const bool super = withKey (133 - 8, [] { return ! pk::isCtrlDown() && pk::isModifierDown(); });
        const bool shift = withKey (0x2A, [] { return ! pk::isCtrlDown() && ! pk::isModifierDown(); });
        check (none && ctrlL && ctrlR && alt && super && shift,
               "X11: left / right Ctrl = Ctrl; Alt and the Windows key = modifier; Shift is neither");
        // the whole path: PcKeyboard::update with the real key state
        std::vector<int> ons, offs;
        int undos = 0;
        pk::PcKeyboard live;
        live.noteOn = [&ons] (int n, int) { ons.push_back (n); };
        live.noteOff = [&offs] (int n) { offs.push_back (n); };
        live.undo = [&undos] { ++undos; };
        live.refreshCaptions();
        const auto tap = [&live] (int scan)
        {
            jamrack::tests::fakeKey (scan, true);
            live.update();
            jamrack::tests::fakeKey (scan, false);
            live.update();
        };
        tap (pk::info (P::KeyA).scan);
        tap (pk::info (P::Backslash).scan);
        jamrack::tests::fakeKey (0x1D, true);
        live.update();
        tap (live.undoScan());
        jamrack::tests::fakeKey (0x1D, false);
        live.update();
        check (ons == std::vector<int> ({ 60, 79 }) && offs == std::vector<int> ({ 60, 79 }) && undos == 1,
               "X11, PcKeyboard::update on the real key state: KeyA = C4, Backslash = G5, Ctrl + the key printed Z = UNDO, no note");
    }
   #endif

    //==============================================================================
    /** The app's safety limiter covers the looper and the metronome; the WAV has no click. */
    int testAppLimiter()
    {
        Rig rig;
        rig.set (jamrack::params::id::ceiling, -12.0f);
        rig.set (lpp::id::metMode, (float) lpp::metAlways);   // the practice click, transport stopped
        rig.set (lpp::id::metVol, 1.0f);               // a click of 0.5 (-6 dBFS)
        rig.set (lpp::id::bars, 1.0f);                 // a take of 2.4 s
        rig.prepare();
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("jamrack_looper_tests");
        dir.createDirectory();
        const auto wav = dir.getChildFile ("click-free.wav");
        juce::String error;
        check (rig.looper().recorder.start (wav, error), "recording starts");
        double peak = 0.0;
        for (int b = 0; b < 375; ++b)
            peak = juce::jmax (peak, rig.run());
        rig.looper().recorder.stop();
        check (peak > 0.2 && 20.0 * std::log10 (peak) <= -12.0 + 1e-4, "the click (0.5 = -6 dBFS) comes out under the CEILING of -12 dBFS: peak "
                                                                         + juce::String (20.0 * std::log10 (peak), 2) + " dBFS");
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (wav));
        double wavPeak = -1.0;
        if (reader != nullptr)
        {
            juce::AudioBuffer<float> back (2, (int) reader->lengthInSamples);
            reader->read (&back, 0, back.getNumSamples(), 0, true, true);
            wavPeak = back.getMagnitude (0, back.getNumSamples());
        }
        check (wavPeak == 0.0, "the WAV recorder has none of it (peak " + juce::String (wavPeak) + ")");

        // AUDIO IN: a 0 dBFS square recorded on track 6 (one bar) and played back with the click: limited
        rig.set (lpp::id::metMode, (float) lpp::metNever);
        rig.looper().post (lp::Looper::Cmd::rec, 5);
        double loud = 0.0;
        for (int b = 0; b < 920; ++b)
        {
            rig.buf.clear();
            for (int i = 0; i < rig.block; ++i)
                rig.buf.setSample (0, i, ((b * rig.block + i) / 100) % 2 == 0 ? 1.0f : -1.0f);
            rig.midi.clear();
            rig.proc->processBlock (rig.buf, rig.midi);
            rig.proc->looperIdle();
            loud = juce::jmax (loud, (double) rig.buf.getMagnitude (0, rig.block));
        }
        rig.set (lpp::id::metMode, (float) lpp::metAlways);
        rig.set (lpp::id::monitor, 0.0f);
        for (int b = 0; b < 400; ++b)
            loud = juce::jmax (loud, rig.run());
        check (rig.looper().getCore()->track (5).has && rig.looper().getCore()->track (5).mode == lp::Mode::play,
               "track 6 (AUDIO IN) holds the square, playing");
        check (20.0 * std::log10 (loud) <= -12.0 + 1e-4, "the input monitor, the loop and the click stay under the CEILING: peak "
                                                          + juce::String (20.0 * std::log10 (loud), 2) + " dBFS");
        std::printf ("app limiter: click alone %.2f dBFS, AUDIO IN loop + monitor + click %.2f dBFS (CEILING -12), WAV peak %g\n",
                     20.0 * std::log10 (peak), 20.0 * std::log10 (loud), wavPeak);
        return 0;
    }

    //==============================================================================
    // 0.4.0: the bar timeline (looper/BarCore), driven directly
    struct CoreRig
    {
        double rate = 48000.0;
        std::unique_ptr<lp::Storage> st;
        std::unique_ptr<lp::MidiLane[]> lanes;
        std::unique_ptr<lp::BarCore> core;
        std::vector<float> inL[lp::numTracks], inR[lp::numTracks], outL[lp::numTracks], outR[lp::numTracks];
        /** The input of track k at write position w of the loop (w < 0: before the loop runs). */
        std::function<float (int track, long long w)> input;
        std::vector<lp::BarCore::LiveEvent> events;
        long long frames = 0;

        CoreRig (long long length, long long bar, long long latIn = 0, long long latOut = 0)
        {
            st = std::make_unique<lp::Storage> (length, (long long) (0.5 * rate));
            lanes = std::make_unique<lp::MidiLane[]> ((size_t) lp::numTracks);
            core = std::make_unique<lp::BarCore> (rate, *st, lanes.get());
            core->setLength (length, bar);
            core->setLatency (latIn, latOut);
            for (int k = 0; k < lp::numTracks; ++k)
                for (auto* v : { &inL[k], &inR[k], &outL[k], &outR[k] })
                    v->assign (512, 0.0f);
        }

        /** n frames (<= 512); the events queued for this call are given with it. */
        void run (int n = 128)
        {
            const float* il[lp::numTracks];
            const float* ir[lp::numTracks];
            float* ol[lp::numTracks];
            float* orr[lp::numTracks];
            for (int k = 0; k < lp::numTracks; ++k)
            {
                for (int s = 0; s < n; ++s)
                {
                    const long long w = core->running ? ((core->pos + s - core->writeLat) % core->length + core->length) % core->length : -1;
                    const float v = input ? input (k, w) : 0.0f;
                    inL[k][(size_t) s] = v;
                    inR[k][(size_t) s] = v;
                }
                il[k] = inL[k].data();
                ir[k] = inR[k].data();
                ol[k] = outL[k].data();
                orr[k] = outR[k].data();
            }
            std::stable_sort (events.begin(), events.end(), [] (const auto& a, const auto& b) { return a.offset < b.offset; });
            core->process (il, ir, ol, orr, n, events.data(), (int) events.size());
            events.clear();
            frames += n;
        }

        void runFrames (long long n)
        {
            while (n > 0)
            {
                const int m = (int) juce::jmin (128LL, n);
                run (m);
                n -= m;
            }
        }

        /** Runs until track k's pass is over (or `limit` frames); the frames run. */
        long long runUntilPassEnds (int k, long long limit)
        {
            long long n = 0;
            while (core->track (k).pass != lp::BarCore::Pass::none && n < limit)
            {
                run (1);
                ++n;
            }
            return n;
        }

        void note (int offset, int track, int key, int vel)
        {
            lp::BarCore::LiveEvent e;
            e.offset = offset;
            e.track = track;
            e.kind = lp::MidiLane::note;
            e.key = key;
            e.value = vel;
            events.push_back (e);
        }
    };

    int testBars()
    {
        // the timeline: bars x beats x the beat in whole frames; LENGTH limited to 5 minutes
        {
            const auto t = lp::Looper::timelineFor (100.0, 4, 4, 48000.0);
            check (t.beat == 28800 && t.bar == 115200 && t.length == 460800 && std::abs (t.seconds - 9.6) < 1e-9 && ! t.limited,
                   "4 bars of 4 at 100 BPM, 48 kHz = 460800 frames, 9.6 s");
            const auto u = lp::Looper::timelineFor (133.0, 7, 3, 44100.0);
            check (u.beat == lp::Metronome::beatFrames (133.0, 44100.0) && u.length == 21 * u.beat,
                   "3 bars of 7 at 133 BPM, 44.1 kHz = 21 whole beats (" + juce::String (u.length) + " frames)");
            const auto v = lp::Looper::timelineFor (30.0, 7, 64, 48000.0);
            check (v.limited && v.bars == 21 && v.seconds <= lp::Looper::maxLoopSeconds,
                   "64 bars of 7 at 30 BPM would be 896 s: limited to 21 bars (" + juce::String (v.seconds, 1) + " s)");
        }

        // a take records exactly LENGTH bars from its bar line, at several tempos and meters,
        // with the device's latency compensated: an impulse played on every beat (as heard)
        // lands on every beat of the loop, to the sample
        struct Case { double bpm; int beats, bars; long long latIn, latOut; };
        for (const auto& c : { Case { 90, 4, 4, 192, 320 }, Case { 100, 3, 2, 0, 0 }, Case { 120, 7, 1, 64, 256 },
                               Case { 133, 4, 8, 192, 320 }, Case { 174, 5, 3, 480, 480 } })
        {
            const auto tl = lp::Looper::timelineFor (c.bpm, c.beats, c.bars, 48000.0);
            CoreRig r (tl.length, tl.bar, c.latIn, c.latOut);
            r.input = [&tl] (int k, long long w) { return k == 0 && w >= 0 && w % tl.beat == 0 ? 1.0f : 0.0f; };
            r.core->pressRec (0, false);                       // stopped: starts the transport on bar 1
            const long long n = r.runUntilPassEnds (0, tl.length * 2);
            const auto& t = r.core->track (0);
            int impulses = 0, misplaced = 0;
            for (long long i = 0; i < tl.length; ++i)
                if (t.L[i] != 0.0f)
                {
                    ++impulses;
                    misplaced += (i % tl.beat == 0 && t.L[i] == 1.0f) ? 0 : 1;
                }
            const juce::String what = juce::String (c.bpm) + " BPM, " + juce::String (c.bars) + " bars of " + juce::String (c.beats)
                                    + ", latency " + juce::String (c.latIn + c.latOut) + ": ";
            check (n == tl.length + c.latIn + c.latOut, what + "the take ends after LENGTH bars + the latency ("
                                                             + juce::String (n) + " frames, expected " + juce::String (tl.length + c.latIn + c.latOut) + ")");
            check (impulses == c.bars * c.beats && misplaced == 0,
                   what + juce::String (impulses) + " impulses, " + juce::String (misplaced) + " off their beat (0 sample error)");
            check (t.mode == lp::Mode::play && r.core->published[0].passWritten.load() == tl.length,
                   what + "PLAY, exactly " + juce::String (tl.length) + " frames written");
            std::printf ("bars: %s%lld frames, take of %lld frames, %d beats on their frame\n", what.toRawUTF8(), tl.length, n, impulses);
        }

        // with the transport running: the take waits for the next bar line; pressed just
        // after one (within 1/16 bar) it starts at once; REC during it ends it at the next bar line
        {
            const auto tl = lp::Looper::timelineFor (120.0, 4, 2, 48000.0);      // bar 96000, loop 192000
            CoreRig r (tl.length, tl.bar);
            r.core->setLateTolerance (tl.bar / 16);
            r.input = [] (int k, long long w) { return w >= 0 ? (float) (k + 1) * 0.1f : 0.0f; };
            r.core->start (0);
            r.runFrames (tl.bar + 7000);                       // 7000 frames into bar 2: later than 1/16 bar (6000)
            r.core->pressRec (1, false);
            check (r.core->track (1).pass == lp::BarCore::Pass::waiting && r.core->track (1).passStart == 0,
                   "pressed 7000 frames after a bar line (more than 1/16 bar): waits for the next bar line (bar 1 of the next cycle)");
            r.runFrames (tl.bar - 7000 + 1);
            check (r.core->track (1).pass == lp::BarCore::Pass::writing && r.core->track (1).passStart == 0, "it starts on that bar line");
            r.runFrames (500);
            const long long done = r.core->published[1].passWritten.load();
            r.core->pressRec (1, false);                       // REC again: ends at the next bar line
            const long long n = r.runUntilPassEnds (1, tl.length);
            check (n == tl.bar - done && r.core->published[1].passWritten.load() == tl.bar && r.core->track (1).mode == lp::Mode::play,
                   "REC during the take: it ends on the next bar line (1 bar written)");
            // late by 1000 frames within the tolerance (6000): starts at once, on the bar line passed
            r.runFrames (((r.core->length - r.core->pos) % tl.bar) + 1000);
            r.core->pressRec (2, false);
            check (r.core->track (2).pass == lp::BarCore::Pass::writing, "pressed 1000 frames late (within 1/16 bar): it records at once");
            const long long m = r.runUntilPassEnds (2, 2 * tl.length);
            check (m == tl.length - 1000 && r.core->published[2].passWritten.load() == tl.length - 1000,
                   "...and ends one loop after the bar line it belongs to (" + juce::String (m) + " frames)");
        }

        // REC > DUB: the take goes on as an overdub, a new undo layer and a new note layer per pass
        {
            const auto tl = lp::Looper::timelineFor (120.0, 4, 1, 48000.0);
            CoreRig r (tl.length, tl.bar);
            r.input = [] (int, long long w) { return w >= 0 ? 0.25f : 0.0f; };
            r.core->pressRec (0, true);
            r.runFrames (tl.length + 10);
            check (r.core->track (0).mode == lp::Mode::dub && r.core->track (0).pass == lp::BarCore::Pass::writing
                       && r.core->track (0).layers == 2,
                   "REC > DUB: after LENGTH bars the take goes on as an overdub (layer 2)");
            r.runFrames (tl.length + 200);
            check (r.core->track (0).layers == 3 && std::abs (r.core->track (0).L[100] - 0.75f) < 1e-6f,
                   "the overdub goes on: each cycle a new layer; the overdubs pile up (0.25 x 3)");
            r.core->pressRec (0, true);
            r.runUntilPassEnds (0, tl.length);
            check (r.core->track (0).mode == lp::Mode::play, "REC: the overdub ends at the next bar line, then PLAY");
        }

        // locked and free: setLength refused while a track holds a loop
        {
            CoreRig r (96000, 48000);
            check (r.core->setLength (48000, 24000), "an empty timeline changes");
            r.core->pressRec (0, false);
            r.runFrames (10);
            check (! r.core->setLength (96000, 48000) && r.core->length == 48000, "a take running: the timeline is locked");
            r.core->stop();
            check (! r.core->setLength (96000, 48000), "a track holding a loop: still locked");
            r.core->clearAll();
            check (r.core->setLength (96000, 48000), "cleared: free again");
            check (! r.core->setLength (200000, 50000), "more than the memory: refused (the looper reallocates first)");
        }
        return 0;
    }

    //==============================================================================
    int testMidiCapture()
    {
        const auto tl = lp::Looper::timelineFor (120.0, 4, 1, 48000.0);    // 96000 frames
        const long long lat = 192 + 320;
        CoreRig r (tl.length, tl.bar, 192, 320);
        r.core->setLateTolerance (tl.bar / 16);
        const auto& lane = r.lanes[0];
        // a key held before the take starts writing (the latency): its note starts on the bar line
        r.core->pressRec (0, false);
        r.note (10, 0, 48, 90);
        r.run (128);
        r.runFrames (1000 - 128);
        // notes at known frames: stored where their sound lands (the write head)
        struct N { long long at; int key, vel; long long off; };
        const N ns[] = { { 5000, 60, 100, 20000 }, { 24000, 64, 80, 30000 }, { 48000, 67, 120, 60000 } };
        long long expectStart[3], expectLen[3];
        for (int i = 0; i < 3; ++i)
        {
            r.runFrames (ns[i].at - r.frames);
            expectStart[i] = ((r.core->pos - r.core->writeLat) % tl.length + tl.length) % tl.length;
            r.note (0, 0, ns[i].key, ns[i].vel);
            r.run (1);
            r.runFrames (ns[i].off - r.frames);
            const long long endAt = ((r.core->pos - r.core->writeLat) % tl.length + tl.length) % tl.length;
            expectLen[i] = ((endAt - expectStart[i]) % tl.length + tl.length) % tl.length;
            r.note (0, 0, ns[i].key, 0);
            r.run (1);
        }
        r.runUntilPassEnds (0, 2 * tl.length);
        const int count = lane.count.load();
        check (count == 4, "4 notes stored (one held from before the take): " + juce::String (count));
        if (count == 4)
        {
            const auto w0 = lane.entries[0].word.load();
            check (lp::MidiLane::keyOf (w0) == 48 && lp::MidiLane::startOf (w0) == 0 && lane.entries[0].length.load() == tl.length,
                   "the key held at the take's start: from the bar line, closed at the take's end (a whole loop)");
            bool exact = true;
            for (int i = 0; i < 3; ++i)
            {
                const auto w = lane.entries[i + 1].word.load();
                exact = exact && lp::MidiLane::startOf (w) == expectStart[i] && lp::MidiLane::keyOf (w) == ns[i].key
                     && lp::MidiLane::velocityOf (w) == ns[i].vel && lp::MidiLane::layerOf (w) == 0
                     && lane.entries[i + 1].length.load() == expectLen[i];
            }
            check (exact, "each note at the write head of its note-on (latency " + juce::String (lat) + " compensated), its length to "
                          "its note-off, its velocity, layer 0: to the frame");
        }

        // an overdub: layer 1; UNDO hides it, redo shows it, a new pass after UNDO drops it
        r.note (0, 0, 48, 0);                             // the key held from the start, released
        r.run (1);
        r.core->pressRec (0, false);                      // just after the bar line: at once
        r.runFrames (2000);
        r.note (0, 0, 72, 100);
        r.run (1);
        r.runFrames (3000);
        r.note (0, 0, 72, 0);
        r.run (1);
        r.core->pressRec (0, false);                      // ends at the next bar line
        r.runUntilPassEnds (0, 3 * tl.length);
        r.runFrames (2 * tl.length);                      // the undo layer completes
        check (lane.count.load() == 5 && lp::MidiLane::layerOf (lane.entries[4].word.load()) == 1,
               "an overdub's note: layer 1");
        r.core->undo (0);
        check (lane.hiddenLayer.load() == 1, "UNDO: the overdub's notes hidden (layer 1)");
        r.core->undo (0);
        check (lane.hiddenLayer.load() == -1, "UNDO again (redo): shown again");
        r.core->undo (0);
        r.core->pressRec (0, false);
        for (int i = 0; i < (int) tl.length && r.core->track (0).pass != lp::BarCore::Pass::writing; ++i)
            r.run (1);                                     // its bar line
        r.runFrames (1000);
        r.note (0, 0, 76, 90);
        r.run (1);
        r.core->pressRec (0, false);
        r.runUntilPassEnds (0, 3 * tl.length);
        check (lane.count.load() == 5 && lp::MidiLane::keyOf (lane.entries[4].word.load()) == 76
                   && lp::MidiLane::layerOf (lane.entries[4].word.load()) == 1 && lane.hiddenLayer.load() == -1,
               "a new pass after UNDO: the undone notes dropped for good, the new ones on layer 1 (count " + juce::String (lane.count.load())
                   + ", hidden " + juce::String (lane.hiddenLayer.load()) + ", entry 4 key " + juce::String (lp::MidiLane::keyOf (lane.entries[4].word.load()))
                   + " layer " + juce::String (lp::MidiLane::layerOf (lane.entries[4].word.load())) + ")");

        // the capacity: further notes refused, counted
        {
            CoreRig full (tl.length, tl.bar);
            full.core->pressRec (0, false);
            full.runFrames (16);
            for (int i = 0; i < lp::MidiLane::capacity + 100; ++i)
            {
                full.note (0, 0, 40 + i % 40, 90);
                full.note (0, 0, 40 + i % 40, 0);
                full.run (1);
            }
            check (full.lanes[0].count.load() == lp::MidiLane::capacity && full.lanes[0].dropped.load() == 100,
                   "a full lane (" + juce::String (lp::MidiLane::capacity) + " notes): the next 100 refused and counted, the audio unaffected");
        }
        // the clear
        r.core->clear (0);
        check (lane.count.load() == 0 && lane.hiddenLayer.load() == -1, "CLEAR: the notes go with the audio");
        std::printf ("midi: lane capacity %d notes per track; take notes at their write head to the frame\n", lp::MidiLane::capacity);
        return 0;
    }

    //==============================================================================
    // REC FROM LOOP START (29 October 2026): a track's passes start on the loop's first bar
    // (not the next bar line), REC ends them at the loop's end; the late tolerance applies to
    // the loop's start; the other tracks keep the bar-line behaviour
    int testRecAt()
    {
        const auto tl = lp::Looper::timelineFor (120.0, 4, 3, 48000.0);      // bar 96000, loop 288000
        CoreRig r (tl.length, tl.bar);
        r.core->setLateTolerance (tl.bar / 16);
        r.core->setRecAtLoopStart (1, true);
        r.core->setRecAtLoopStart (2, true);
        r.input = [] (int k, long long w) { return w >= 0 ? (float) (k + 1) * 0.1f : 0.0f; };
        r.core->start (0);
        r.runFrames (tl.bar + 7000);                           // in bar 2
        r.core->pressRec (1, false);
        check (r.core->track (1).pass == lp::BarCore::Pass::waiting && r.core->track (1).passStart == 0,
               "LOOP: pressed in bar 2, the take waits for the loop's start (frame 0), not bar 3");
        r.runFrames (tl.bar);                                  // bar 3 line passed
        check (r.core->track (1).pass == lp::BarCore::Pass::waiting, "LOOP: still waiting after the bar 3 line");
        r.runFrames (tl.bar - 7000 + 1);                       // frame 0 of the next cycle
        check (r.core->track (1).pass == lp::BarCore::Pass::writing && r.core->track (1).passStart == 0, "LOOP: the take starts on frame 0");
        r.runUntilPassEnds (1, tl.length + 10);
        check (r.core->track (1).mode == lp::Mode::play && r.core->published[1].passWritten.load() == tl.length, "the take covers the loop, then PLAY");

        // an overdub pressed mid-loop waits for frame 0; REC during it ends it at the loop's END
        r.runFrames (tl.bar + 5000);
        r.core->pressRec (1, false);
        check (r.core->track (1).pass == lp::BarCore::Pass::waiting && r.core->track (1).passStart == 0 && r.core->track (1).overdub,
               "LOOP: an overdub waits for the loop's start");
        r.runFrames (tl.length - (tl.bar + 5000) + 1);
        check (r.core->track (1).pass == lp::BarCore::Pass::writing, "LOOP: the overdub starts on frame 0");
        r.runFrames (tl.bar + 300);
        const long long done = r.core->published[1].passWritten.load();
        r.core->pressRec (1, false);                           // ends at the loop's end, not at bar 3
        const long long n = r.runUntilPassEnds (1, tl.length + 10);
        check (n == tl.length - done && r.core->published[1].passWritten.load() == tl.length && r.core->track (1).mode == lp::Mode::play,
               "LOOP: REC during the overdub ends it at the loop's end (" + juce::String (n) + " frames more, pass of "
               + juce::String (r.core->published[1].passWritten.load()) + " frames)");

        // the late tolerance applies to the loop's start: pressed 3000 frames after frame 0 (< 6000) starts at once
        r.runFrames (3000);                                    // the loop just wrapped: w = 3000
        r.core->pressRec (2, false);
        check (r.core->track (2).pass == lp::BarCore::Pass::writing && r.core->track (2).passLeft == tl.length - 3000,
               "LOOP: pressed just after frame 0, the take is that cycle's (starts at once, ends at the loop's end)");
        r.runUntilPassEnds (2, tl.length + 10);

        // a track without the option keeps the next bar line
        r.runFrames (7000);                                    // w = 7000 in bar 1
        r.core->pressRec (0, false);
        check (r.core->track (0).pass == lp::BarCore::Pass::waiting && r.core->track (0).passStart == tl.bar,
               "BAR (default): pressed in bar 1, the take waits for bar 2 (" + juce::String (r.core->track (0).passStart) + ")");
        return 0;
    }

    // BAND (29 October 2026): the chords read from a track's notes, the bass and drums written
    // for them, the lane player that plays a track's notes through its instrument
    int testBand()
    {
        using namespace lp::chords;
        const auto tl = lp::Looper::timelineFor (120.0, 4, 4, 48000.0);      // beat 24000, bar 96000, loop 384000
        Grid g;
        g.length = tl.length; g.bar = tl.bar; g.beat = tl.beat; g.beats = 4;
        std::vector<Note> notes;
        const auto add = [&] (int bar, std::initializer_list<int> keys, long long from = 0, long long len = -1, int vel = 90)
        {
            for (int k : keys)
            {
                Note n;
                n.start = (long long) bar * g.bar + from;
                n.length = len < 0 ? g.bar - 1000 : len;
                n.key = k;
                n.velocity = vel;
                notes.push_back (n);
            }
        };
        add (0, { 48, 52, 55 });                       // C E G
        add (1, { 45, 48, 52 });                       // A C E
        add (2, { 43, 47, 50, 53 });                   // G B D F
        add (3, { 41, 45, 48 });                       // F A C
        add (3, { 50 }, g.beat + g.beat / 2, g.beat / 4, 60);   // a passing D, short
        auto per = detect (notes, g);
        check ((int) per.size() == 16, "one chord per beat: " + juce::String ((int) per.size()));
        const auto nameAt = [&per, &g] (int bar, int beat) { return juce::String (chordName (per[(size_t) (bar * g.beats + beat)])); };
        check (nameAt (0, 0) == "C" && nameAt (1, 0) == "Am" && nameAt (2, 0) == "G7" && nameAt (3, 0) == "F",
               "C | Am | G7 | F read from the notes: " + nameAt (0, 0) + " " + nameAt (1, 0) + " " + nameAt (2, 0) + " " + nameAt (3, 0));
        check (nameAt (3, 1) == "F" && nameAt (3, 3) == "F", "a short passing note does not change the bar's chord");
        // a first inversion (E lowest) is still C; two chords in a bar split it; a silent bar keeps the chord
        notes.clear();
        add (0, { 52, 55, 60 });                       // E G C
        add (1, { 48, 52, 55 }, 0, 2 * g.beat - 500); // C for two beats...
        add (1, { 43, 47, 50 }, 2 * g.beat, 2 * g.beat - 500);   // ...then G
        add (3, { 45, 48, 52 });                       // bar 3 silent, bar 4 Am
        per = detect (notes, g);
        check (nameAt (0, 0) == "C", "E G C (first inversion) is C: " + nameAt (0, 0));
        check (nameAt (1, 0) == "C" && nameAt (1, 1) == "C" && nameAt (1, 2) == "G" && nameAt (1, 3) == "G",
               "a bar with C then G splits in two: " + nameAt (1, 0) + " " + nameAt (1, 2));
        check (nameAt (2, 0) == "G" && nameAt (2, 3) == "G", "a silent bar keeps the chord before it: " + nameAt (2, 0));
        check (nameAt (3, 0) == "Am", "bar 4: " + nameAt (3, 0));
        // power chord, sus4, minor 7
        float w[12] = {};
        w[0] = 1.0f; w[7] = 1.0f;
        check (chordName (bestChord (w, 0)) == "C5", "C G alone: a power chord (" + juce::String (chordName (bestChord (w, 0))) + ")");
        float w2[12] = {};
        w2[9] = 1.0f; w2[0] = 0.8f; w2[4] = 0.8f; w2[7] = 0.6f;
        check (chordName (bestChord (w2, 9)) == "Am7", "A C E G with A in the bass: Am7 (" + juce::String (chordName (bestChord (w2, 9))) + ")");
        check (chordName (bestChord (w2, 0)) == "C" || chordName (bestChord (w2, 0)) == "Am7", "A C E G with C in the bass: C or Am7 (" + juce::String (chordName (bestChord (w2, 0))) + ")");

        // the generator: ROCK 2 on C | Am | G7 | F
        notes.clear();
        add (0, { 48, 52, 55 }); add (1, { 45, 48, 52 }); add (2, { 43, 47, 50, 53 }); add (3, { 41, 45, 48 });
        per = detect (notes, g);
        lp::band::Options o;
        o.style = lp::band::Style::rock;
        o.intensity = 2;
        std::vector<lp::band::GenNote> bass, drums;
        lp::band::generate (per, g, o, bass, drums);
        check (! bass.empty() && ! drums.empty(), "ROCK 2: " + juce::String ((int) bass.size()) + " bass notes, " + juce::String ((int) drums.size()) + " drum hits");
        int rootsOk = 0, kicks = 0, snares = 0, outside = 0, unsorted = 0;
        for (int bar = 0; bar < 4; ++bar)
        {
            const long long b0 = (long long) bar * g.bar;
            const int root = per[(size_t) (bar * g.beats)].root;
            for (const auto& n : bass)
                if (n.start == b0 && n.key % 12 == root && n.key >= 40 && n.key < 52) { ++rootsOk; break; }
            for (const auto& d : drums)
            {
                if (d.key == lp::band::drums::kick && d.start == b0) ++kicks;
                if (d.key == lp::band::drums::snare && (d.start == b0 + g.beat || d.start == b0 + 3 * g.beat)) ++snares;
            }
        }
        for (size_t i = 0; i < bass.size(); ++i) { if (bass[i].start < 0 || bass[i].start >= g.length) ++outside; if (i > 0 && bass[i].start < bass[i - 1].start) ++unsorted; }
        for (size_t i = 0; i < drums.size(); ++i) { if (drums[i].start < 0 || drums[i].start >= g.length) ++outside; if (i > 0 && drums[i].start < drums[i - 1].start) ++unsorted; }
        check (rootsOk == 4, "the bass plays the chord's root on beat 1 of every bar, in E2..D#3 (" + juce::String (rootsOk) + "/4)");
        check (kicks == 4 && snares == 8, "kick on every beat 1, snare on 2 and 4 (" + juce::String (kicks) + " kicks, " + juce::String (snares) + " snares)");
        check (outside == 0 && unsorted == 0, "every note inside the loop, sorted by start");
        // every style, meter and intensity writes parts inside the loop
        int combos = 0, bad = 0;
        for (int beats : { 3, 4, 7 })
            for (int style = 0; style < (int) lp::band::Style::count; ++style)
                for (int intensity = 1; intensity <= 3; ++intensity)
                {
                    const auto t2 = lp::Looper::timelineFor (96.0, beats, 2, 48000.0);
                    Grid g2;
                    g2.length = t2.length; g2.bar = t2.bar; g2.beat = t2.beat; g2.beats = beats;
                    std::vector<Note> n2;
                    for (int k : { 45, 48, 52 }) { Note n; n.start = 0; n.length = g2.bar - 100; n.key = k; n.velocity = 90; n2.push_back (n); }
                    for (int k : { 50, 54, 57 }) { Note n; n.start = g2.bar; n.length = g2.bar - 100; n.key = k; n.velocity = 90; n2.push_back (n); }
                    lp::band::Options o2;
                    o2.style = (lp::band::Style) style;
                    o2.intensity = intensity;
                    o2.seed = (unsigned) (combos + 1);
                    std::vector<lp::band::GenNote> b2, d2;
                    lp::band::generate (detect (n2, g2), g2, o2, b2, d2);
                    ++combos;
                    if (b2.empty() || d2.empty()) ++bad;
                    for (const auto& n : b2) if (n.start < 0 || n.start >= g2.length || n.length <= 0 || n.velocity < 1 || n.velocity > 127) ++bad;
                    for (const auto& n : d2) if (n.start < 0 || n.start >= g2.length || n.length <= 0 || n.velocity < 1 || n.velocity > 127) ++bad;
                }
        check (bad == 0, juce::String (combos) + " style x meter x intensity combinations: every part inside the loop (" + juce::String (bad) + " bad)");

        // the lane player: a track's notes play through its instrument, on their frame
        {
            Rig rig;
            rig.set (lpp::id::bars, 1.0f);             // 1 bar of 4 at 100 BPM: 115200 frames
            rig.prepare();
            rig.run();
            auto& lo = rig.looper();
            const auto* core = lo.getCore();
            check (core != nullptr && core->length == 115200, "the loop exists");
            std::vector<lp::band::GenNote> gen;
            gen.push_back ({ 2048, 24000, 45, 100 });
            gen.push_back ({ 60032, 12000, 47, 90 });
            check (lo.setGeneratedNotes (0, gen), "generated notes placed on track 1 (empty)");
            check (lo.isGenerated (0) && lo.playsNotes (0), "track 1 is a BAND track now");
            rig.run();                                   // the audio thread adopts the staged notes at its next block
            check (lo.lane (0).count.load() == 2, "its lane holds the two notes");
            const auto& rack = rig.proc->getRack();
            lo.post (lp::Looper::Cmd::play);
            rig.run();
            check (core->running && core->pos == 128, "PLAY: the transport runs");
            // 2048 = block 16's first frame: the note starts there
            for (int b = 1; b < 16; ++b) rig.run();
            check (rack.soundingNote (rk::maxModules + 0, 45) == -1, "before frame 2048: silent");
            rig.run();
            check (rack.soundingNote (rk::maxModules + 0, 45) >= 0, "frame 2048: the bass note plays on track 1's instrument");
            while (core->pos < 2048 + 24000 + 256) rig.run();
            check (rack.soundingNote (rk::maxModules + 0, 45) == -1, "24000 frames later: released");
            while (core->pos < 60032 + 128) rig.run();
            check (rack.soundingNote (rk::maxModules + 0, 47) >= 0, "the second note at frame 60032");
            // the loop wraps: the first note again
            while (core->pos >= 2048) rig.run();
            while (core->pos < 2048 + 128) rig.run();
            check (rack.soundingNote (rk::maxModules + 0, 45) >= 0, "after the wrap, the first note plays again");
            lo.clearGeneratedNotes (0);
            rig.run();
            check (! lo.isGenerated (0) && rack.soundingNote (rk::maxModules + 0, 45) == -1, "CLEAR BAND: no more part, the note released");
            // REC on a BAND track drops its part
            check (lo.setGeneratedNotes (0, gen) && lo.isGenerated (0), "placed again");
            lo.post (lp::Looper::Cmd::rec, 0);
            rig.run();
            check (lo.isGenerated (0) && lo.lane (0).count.load() == 2 && core->track (0).mode == lp::Mode::rec,
                   "REC on the BAND track (0.6.0): its notes stay, the take's notes will join them");
            // a track that holds audio refuses a part: track 4 after a take
            lo.post (lp::Looper::Cmd::stop);
            rig.run();
        }

        // AUTO (7 December 2026): the band starts by itself when the chord take ends
        const auto waitFor = [] (const std::function<bool()>& done, int ms)
        {
            for (int i = 0; i < ms && ! done(); ++i)
                juce::Thread::sleep (1);          // the worker's turn (it looks every 4 ms)
            return done();
        };
        {
            // the take runs its LENGTH (1 bar of 4 at 100 BPM = 115200 frames), C major held
            Rig rig;
            rig.set (lpp::id::bars, 1.0f);
            rig.prepare();
            rig.run();
            auto& lo = rig.looper();
            const auto& rack = rig.proc->getRack();
            lo.bandSettings.autoStart.store (true);
            lo.post (lp::Looper::Cmd::arm, 3);          // track 4, the GM piano
            rig.run();
            lo.post (lp::Looper::Cmd::rec, 3);
            rig.run ({ { 0x90, 48, 100, 0 }, { 0x90, 52, 100, 0 }, { 0x90, 55, 100, 0 } });
            const auto* core = lo.getCore();
            int guard = 0;
            while (core->track (3).mode != lp::Mode::rec && ++guard < 100) rig.run();
            check (core->track (3).mode == lp::Mode::rec, "AUTO: the chord take records on track 4");
            check (! lo.isGenerated (0) && ! lo.isGenerated (4), "AUTO: no band while the take records");
            guard = 0;
            while (core->track (3).mode == lp::Mode::rec && ++guard < 3000) rig.run();
            check (core->track (3).mode == lp::Mode::play && core->track (3).has, "AUTO: the take ended after its bar, the loop plays");
            const long long posAtEnd = core->pos;
            const bool started = waitFor ([&lo] { return lo.isGenerated (0) && lo.isGenerated (4); }, 500);
            check (started, "AUTO: the bass (track 1) and the drums (track 5) start without GENERATE");
            const auto rep = lo.bandReport();
            check (rep.status.startsWith ("AUTO: ") && rep.chords == "C" && ! rep.warning,
                   "AUTO: the report (\"" + rep.status + "\", chords \"" + rep.chords + "\")");
            // the head is already a few milliseconds past the loop's start: the downbeat is caught up
            rig.run();
            check (posAtEnd < 3840 && rack.soundingNote (rk::maxModules + 4, lp::band::drums::kick) >= 0
                       && rack.soundingNote (rk::maxModules + 0, 48) >= 0,
                   "AUTO: beat 1 of the first cycle sounds (kick and the bass's C), " + juce::String (posAtEnd)
                       + " frames (" + juce::String (posAtEnd / 48.0, 1) + " ms) after the loop's start");
            rig.run ({ { 0x80, 48, 0, 0 }, { 0x80, 52, 0, 0 }, { 0x80, 55, 0, 0 } });      // the keys released
            // another first take (a lead on track 3) leaves the band alone
            const int seedBefore = lo.bandSettings.seed.load();
            lo.post (lp::Looper::Cmd::arm, 2);
            rig.run();
            lo.post (lp::Looper::Cmd::rec, 2);
            rig.run ({ { 0x90, 72, 100, 0 } });
            guard = 0;
            while (core->track (2).mode != lp::Mode::rec && ++guard < 3000) rig.run();
            guard = 0;
            while (core->track (2).mode == lp::Mode::rec && ++guard < 3000) rig.run();
            juce::Thread::sleep (30);
            rig.run();
            check (core->track (2).has && lo.bandSettings.seed.load() == seedBefore, "AUTO: a later take does not write another band");
        }
        {
            // AUTO off: nothing; then REC pressed again ends the take at the next bar line: the band starts there
            Rig rig;
            rig.set (lpp::id::bars, 2.0f);              // 2 bars: 230400 frames
            rig.prepare();
            rig.run();
            auto& lo = rig.looper();
            const auto* core = lo.getCore();
            lo.post (lp::Looper::Cmd::arm, 3);
            rig.run();
            lo.post (lp::Looper::Cmd::rec, 3);
            rig.run ({ { 0x90, 45, 100, 0 }, { 0x90, 48, 100, 0 }, { 0x90, 52, 100, 0 } });
            int guard = 0;
            while (core->track (3).mode != lp::Mode::rec && ++guard < 100) rig.run();
            guard = 0;
            while (core->track (3).mode == lp::Mode::rec && ++guard < 5000) rig.run();
            juce::Thread::sleep (30);
            rig.run ({ { 0x80, 45, 0, 0 }, { 0x80, 48, 0, 0 }, { 0x80, 52, 0, 0 } });
            check (core->track (3).has && ! lo.isGenerated (0) && ! lo.isGenerated (4), "AUTO off: the take ends, no band");
            lo.bandSettings.autoStart.store (true);
            lo.bandSettings.chordTrack.store (1);       // the chords are track 2's
            lo.post (lp::Looper::Cmd::arm, 1);
            rig.run();
            lo.post (lp::Looper::Cmd::rec, 1);
            rig.run ({ { 0x90, 43, 100, 0 }, { 0x90, 47, 100, 0 }, { 0x90, 50, 100, 0 } });
            guard = 0;
            while (core->track (1).mode != lp::Mode::rec && ++guard < 5000) rig.run();
            for (int i = 0; i < 200; ++i) rig.run();    // 25600 frames into the take
            lo.post (lp::Looper::Cmd::rec, 1);          // REC again: the take ends at the next bar line
            guard = 0;
            while (core->track (1).mode == lp::Mode::rec && ++guard < 5000) rig.run();
            const long long posAtEnd = core->pos;
            check (core->track (1).mode == lp::Mode::play && posAtEnd >= 115200 && posAtEnd < 115200 + 3840,
                   "REC pressed again: the take ends at the bar line (head at " + juce::String (posAtEnd) + ")");
            const bool started = waitFor ([&lo] { return lo.isGenerated (0) && lo.isGenerated (4); }, 500);
            const auto rep = lo.bandReport();
            check (started && rep.chords.startsWith ("G"), "AUTO: the band starts there, on track 2's chords (\"" + rep.chords + "\")");
            rig.run ({ { 0x80, 43, 0, 0 }, { 0x80, 47, 0, 0 }, { 0x80, 50, 0, 0 } });
            // the setting is kept with the state
            juce::MemoryBlock saved;
            rig.proc->getStateInformation (saved);
            Rig other;
            other.proc->setStateInformation (saved.getData(), (int) saved.getSize());
            check (other.looper().bandSettings.autoStart.load() && other.looper().bandSettings.chordTrack.load() == 1,
                   "state: AUTO and the chord track back");
            // the track's own CLEAR on a BAND track: no longer a BAND track (AUTO may run again)
            lo.post (lp::Looper::Cmd::clear, 0);
            rig.run();
            check (! lo.isGenerated (0) && lo.isGenerated (4) && lo.lane (0).count.load() == 0, "the track's CLEAR drops its BAND part");
            lo.clearBand();
            rig.run();
            check (! lo.isGenerated (0) && ! lo.isGenerated (4) && lo.bandReport().chords.isEmpty(), "CLEAR: the parts go");
            // a part that arrives while the loop runs: the notes begun in the last 80 ms (3840 frames)
            // and still sounding start at once, the older ones wait for the next cycle
            const auto& rack = rig.proc->getRack();
            while (core->pos < 8000 || core->pos > 100000) rig.run();
            const long long at = core->pos;
            std::vector<lp::band::GenNote> late;
            late.push_back ({ at - 5000, 24000, 47, 90 });
            late.push_back ({ at - 1000, 24000, 45, 100 });
            check (lo.setGeneratedNotes (0, late), "a part placed while the loop runs");
            rig.run();
            check (rack.soundingNote (rk::maxModules + 0, 45) >= 0 && rack.soundingNote (rk::maxModules + 0, 47) == -1,
                   "the note begun 1000 frames ago starts now, the one begun 5000 frames ago does not");
            while (core->pos < at - 1000 + 24000 + 256) rig.run();
            check (rack.soundingNote (rk::maxModules + 0, 45) == -1, "the caught-up note ends where it was written to end");
            lo.clearBand();
            rig.run();
        }
        return 0;
    }

    //==============================================================================
    // 0.6.0: NOTES tracks (looper/NoteEdit.h, Looper::setTrackNotes ...): the quantize, the
    // piano roll's edits, REC QUANTIZE, a take merged into a NOTES track, UNDO
    int testNotes()
    {
        namespace ne = lp::noteedit;
        using N = ne::Note;
        const long long L = 115200, beat = 28800;       // 1 bar of 4 at 100 BPM, 48 kHz
        // ---- the pure functions
        {
            check (ne::gridFrames (ne::gridOff, beat) == 0.0 && ne::gridFrames (ne::grid4, beat) == 28800.0
                       && ne::gridFrames (ne::grid16, beat) == 7200.0 && ne::gridFrames (ne::grid8T, beat) == 9600.0
                       && ne::gridFrames (ne::grid32, beat) == 3600.0,
                   "the grids: 1/4 = the beat, 1/16 = a quarter of it, 1/8T = a third, 1/32 = an eighth");
            check (juce::String (ne::gridName (ne::grid16T)) == "1/16T" && juce::String (ne::gridName (0)) == "OFF", "their names");
            std::vector<N> v { { 29500, 5000, 60, 100 }, { 56700, 4000, 64, 90 }, { 114900, 3000, 67, 80 }, { 3500, 2000, 62, 70 } };
            ne::quantize (v, 7200.0, L);
            check (v[0].start == 28800 && v[1].start == 57600 && v[2].start == 0 && v[3].start == 0 && v[0].length == 5000,
                   "quantize 1/16: late and early notes on the line, one pulled past the loop's end wraps to 0, lengths kept ("
                       + juce::String (v[0].start) + " " + juce::String (v[1].start) + " " + juce::String (v[2].start) + " " + juce::String (v[3].start) + ")");
            std::vector<N> h { { 29800, 5000, 60, 100 } };
            ne::quantize (h, 7200.0, L, 0.5f);
            check (h[0].start == 29300, "strength 50 %: half the way (" + juce::String (h[0].start) + ")");
            std::vector<N> t { { 9000, 100, 60, 100 }, { 20000, 100, 62, 100 } };
            ne::quantize (t, ne::gridFrames (ne::grid8T, beat), L);
            check (t[0].start == 9600 && t[1].start == 19200, "triplets: 9600 and 19200");
            std::vector<N> f { { 100, 100, 60, 100 }, { 7300, 100, 62, 100 } };
            ne::quantize (f, 7200.0, L, 1.0f, 1);
            check (f[0].start == 100 && f[1].start == 7200, "quantize from an index: the older notes are left alone");
            std::vector<N> q { { 100, 100, 60, 100 }, { 7300, 100, 62, 100 } };
            ne::quantizeSelected (q, { 1, 0 }, 7200.0, L);
            check (q[0].start == 0 && q[1].start == 7300, "quantize the selection only");
            // the pedal: a key released while it is down lasts until it comes up
            std::vector<N> s { { 1000, 2000, 60, 100 }, { 20000, 1000, 62, 100 }, { 50000, 1000, 64, 100 } };
            ne::bakeSustain (s, { { 2000, true }, { 9000, false }, { 49000, true } }, L);
            check (s[0].length == 8000 && s[1].length == 1000 && s[2].length == L,
                   "sustain: note 1 until the pedal comes up, note 2 untouched, note 3 (pedal never released) one loop ("
                       + juce::String (s[0].length) + " " + juce::String (s[1].length) + " " + juce::String (s[2].length) + ")");
            // clean: inside the loop, the same key never twice at once, sorted
            std::vector<N> c { { 50000, 4000, 60, 90 }, { -100, 300000, 62, 200 }, { 50000, 2000, 60, 110 }, { 52000, 4000, 60, 80 },
                               { 115000, 5000, 72, 100 }, { 3000, 100, 72, 100 }, { 40000, 5, 65, 0 } };
            ne::clean (c, L);
            bool sorted = true, inside = true;
            for (size_t i = 0; i < c.size(); ++i)
            {
                if (i > 0 && (c[i].start < c[i - 1].start || (c[i].start == c[i - 1].start && c[i].key < c[i - 1].key))) sorted = false;
                if (c[i].start < 0 || c[i].start >= L || c[i].length < 1 || c[i].length > L || c[i].velocity < 1 || c[i].velocity > 127) inside = false;
            }
            const auto find = [&c] (long long start, int key) -> const N*
            {
                for (const auto& n : c) if (n.start == start && n.key == key) return &n;
                return nullptr;
            };
            check (sorted && inside && c.size() == 6, "clean: sorted by start then key, inside the loop, a doubled note once (" + juce::String ((int) c.size()) + " notes)");
            check (find (50000, 60) != nullptr && find (50000, 60)->length == 2000 && find (50000, 60)->velocity == 110,
                   "clean: the same key at the same start: one note, the louder; cut where the key starts again");
            check (find (115100, 62) != nullptr && find (115100, 62)->length == L && find (115100, 62)->velocity == 127,
                   "clean: a start before 0 wraps, a length over the loop is one loop, the velocity 1..127");
            check (find (115000, 72) != nullptr && find (115000, 72)->length == 3200,
                   "clean: a note across the loop's end is cut where its key starts again (" + juce::String (find (115000, 72) != nullptr ? find (115000, 72)->length : -1) + ")");
            check (find (40000, 65) != nullptr && find (40000, 65)->length == 64 && find (40000, 65)->velocity == 1, "clean: the shortest note 64 frames, velocity at least 1");
        }

        // ---- the looper
        const auto waitFor = [] (const std::function<bool()>& done, int ms)
        {
            for (int i = 0; i < ms && ! done(); ++i)
                juce::Thread::sleep (1);
            return done();
        };
        struct Ev { long long at; int key; int vel; };       // a key down (vel > 0) or up at a loop frame
        // a take on track k: REC, the events at their loop frames while it writes, until it ends
        const auto take = [] (Rig& rig, int k, const std::vector<Ev>& evs, float input = 0.0f)
        {
            auto& lo = rig.looper();
            const auto* core = lo.getCore();
            lo.post (lp::Looper::Cmd::arm, k);
            rig.run();
            lo.post (lp::Looper::Cmd::rec, k);
            bool wrote = false;
            for (int guard = 0; guard < 4000; ++guard)
            {
                const bool writing = core->track (k).pass == lp::BarCore::Pass::writing;
                wrote = wrote || writing;
                if (wrote && ! writing)
                    break;
                std::vector<std::array<int, 4>> block;
                if (writing)
                    for (const auto& e : evs)
                        if (e.at >= core->pos && e.at < core->pos + 128)
                            block.push_back ({ e.vel > 0 ? 0x90 : 0x80, e.key, e.vel, (int) (e.at - core->pos) });
                rig.runV (block, input);
            }
            return wrote;
        };
        const auto starts = [] (const std::vector<N>& v)
        {
            juce::String s;
            for (const auto& n : v) s << (s.isEmpty() ? "" : " ") << n.start << ":" << n.key;
            return s;
        };
        {
            Rig rig;
            rig.set (lpp::id::bars, 1.0f);
            rig.prepare();
            rig.run();
            auto& lo = rig.looper();
            const auto* core = lo.getCore();
            const auto& rack = rig.proc->getRack();
            const auto& m = lo.meters;

            // 1. an ordinary take (REC QUANTIZE off) records sound, its notes beside; the piano
            //    roll's first edit makes it a NOTES track
            check (take (rig, 3, { { 10000, 60, 100 }, { 18000, 60, 0 }, { 40000, 62, 90 }, { 48000, 62, 0 } }), "a take on track 4");
            rig.run();
            check (core->track (3).has && m.tracks[3].audio.load() && ! m.tracks[3].notes.load() && ! lo.playsNotes (3),
                   "REC QUANTIZE off: the take is recorded sound");
            auto v = lo.notesOf (3);
            check (v.size() == 2 && v[0].start == 10000 && v[0].length == 8000 && v[1].start == 40000 && v[1].key == 62,
                   "its notes are kept beside the sound (" + starts (v) + ")");
            v[1].start = 50000;                               // moved
            v.push_back ({ 70000, 6000, 65, 80 });            // added
            v.push_back ({ 5120, 3000, 67, 70 });             // added before the others
            check (lo.setTrackNotes (3, v) && lo.playsNotes (3), "the edit is staged: the track will play its notes");
            rig.run();
            check (! core->track (3).has && m.tracks[3].notes.load() && ! m.tracks[3].audio.load() && m.tracks[3].has.load()
                       && m.tracks[3].mode.load() == (int) lp::Mode::play,
                   "adopted at the next block: the recorded sound is dropped, the track is a NOTES track (shown as PLAY)");
            v = lo.notesOf (3);
            check (v.size() == 4 && v[0].start == 5120 && v[1].start == 10000 && v[2].start == 50000 && v[3].start == 70000,
                   "its lane holds the edited notes, sorted (" + starts (v) + ")");
            check (m.locked.load(), "a NOTES track locks TEMPO, BEATS and LENGTH like a recorded loop");
            // they play through the track's instrument at their frames
            while (core->pos > 4000) rig.run();
            while (core->pos < 5120) rig.run();
            check (rack.soundingNote (rk::maxModules + 3, 67) == -1, "before frame 5120: the added note does not sound yet");
            while (core->pos < 5120 + 128) rig.run();
            check (rack.soundingNote (rk::maxModules + 3, 67) >= 0, "frame 5120: it plays on the track's instrument");
            while (core->pos < 50000 + 128) rig.run();
            check (rack.soundingNote (rk::maxModules + 3, 62) >= 0 && rack.soundingNote (rk::maxModules + 3, 67) == -1,
                   "frame 50000: the moved note plays, the first one has ended");
            // an edit while a note sounds: the note goes on (not cut, not struck again); a removed one ends
            while (core->pos < 70000 + 2000) rig.run();
            check (rack.soundingNote (rk::maxModules + 3, 65) >= 0, "the note at 70000 sounds");
            auto w = lo.notesOf (3);
            w[0].key = 69;                                    // another note changes
            check (lo.setTrackNotes (3, w), "an edit while it sounds");
            rig.run();
            check (rack.soundingNote (rk::maxModules + 3, 65) >= 0, "the sounding note goes on through the edit");
            while (core->pos < 70000 + 6000 + 256) rig.run();
            check (rack.soundingNote (rk::maxModules + 3, 65) == -1, "...and ends where it is written to end");
            while (core->pos < 70000 || core->pos > 71000) rig.run();
            while (core->pos < 70000 + 1000) rig.run();
            w = lo.notesOf (3);
            w.pop_back();                                     // the note at 70000 removed while it sounds
            check (lo.setTrackNotes (3, w), "the sounding note removed");
            rig.run();
            check (rack.soundingNote (rk::maxModules + 3, 65) == -1, "a removed note ends at once");
            // UNDO (the footswitch, the track's UNDO): the notes before the last change; again: redo
            check (lo.hasNotesUndo (3), "the notes before the change are kept");
            lo.post (lp::Looper::Cmd::undo, 3);
            rig.run();                                        // the command, then the message thread stages
            rig.run();                                        // adopted
            check (lo.notesOf (3).size() == 4, "UNDO on a NOTES track: its notes before the last change (" + starts (lo.notesOf (3)) + ")");
            lo.post (lp::Looper::Cmd::undo, 3);
            rig.run();
            rig.run();
            check (lo.notesOf (3).size() == 3, "UNDO again: redo");

            // 2. REC QUANTIZE 1/16: a take on an empty instrument track becomes its notes, quantized
            lo.noteSettings.recQuantize.store (ne::grid16);
            int stagedBefore = lo.notesStaged();
            check (take (rig, 2, { { beat + 700, 60, 100 }, { beat + 6000, 60, 0 },            // late
                                   { 2 * beat - 900, 64, 90 }, { 2 * beat + 3000, 64, 0 },      // early
                                   { L - 300, 67, 80 }, { L - 40, 67, 0 } }),                   // just before the loop's end
                   "a take on track 3 with REC QUANTIZE 1/16");
            check (! core->track (2).has, "its sound is gone when the take ends (never heard)");
            check (waitFor ([&lo, stagedBefore] { return lo.notesStaged() > stagedBefore; }, 500) && lo.playsNotes (2), "the worker stages its notes");
            rig.run();
            v = lo.notesOf (2);
            check (v.size() == 3 && v[0].start == 0 && v[0].key == 67 && v[1].start == beat && v[1].key == 60 && v[2].start == 2 * beat && v[2].key == 64,
                   "the take is three notes on the 1/16 lines, the last one wrapped to the loop's start (" + starts (v) + ")");
            check (v[1].length == 5300 && m.tracks[2].notes.load() && ! m.tracks[2].audio.load(), "their lengths kept; a NOTES track");
            while (core->pos > beat - 1000) rig.run();
            while (core->pos < beat) rig.run();
            check (rack.soundingNote (rk::maxModules + 2, 60) == -1, "before the beat: silent");
            while (core->pos < beat + 128) rig.run();
            check (rack.soundingNote (rk::maxModules + 2, 60) >= 0, "the late note now plays on the beat");

            // 3. REC on a NOTES track: its notes keep playing, the take's notes join them
            stagedBefore = lo.notesStaged();
            lo.post (lp::Looper::Cmd::rec, 2);
            int guard = 0;
            while (core->track (2).pass != lp::BarCore::Pass::writing && ++guard < 3000) rig.run();
            check (core->track (2).pass == lp::BarCore::Pass::writing && lo.playsNotes (2), "REC on the NOTES track: a take, the notes still there");
            bool oldHeard = false, newPlayed = false;
            for (guard = 0; guard < 3000 && core->track (2).pass == lp::BarCore::Pass::writing; ++guard)
            {
                std::vector<std::array<int, 4>> block;
                const long long a = 3 * beat + 100, b = 3 * beat + 4000;
                if (a >= core->pos && a < core->pos + 128) { block.push_back ({ 0x90, 72, 110, (int) (a - core->pos) }); newPlayed = true; }
                if (b >= core->pos && b < core->pos + 128) block.push_back ({ 0x80, 72, 0, (int) (b - core->pos) });
                rig.runV (block);
                if (core->pos > beat + 256 && core->pos < beat + 5000)
                    oldHeard = oldHeard || rack.soundingNote (rk::maxModules + 2, 60) >= 0;
            }
            check (oldHeard && newPlayed, "during the take the track's notes keep playing");
            check (! core->track (2).has, "the take's sound goes at its end");
            check (waitFor ([&lo, stagedBefore] { return lo.notesStaged() > stagedBefore; }, 500), "the worker merges");
            rig.run();
            v = lo.notesOf (2);
            check (v.size() == 4 && v[3].start == 3 * beat && v[3].key == 72 && v[3].length == 3900 && v[1].start == beat,
                   "four notes: the three before and the new one, quantized (" + starts (v) + ")");
            lo.post (lp::Looper::Cmd::undo, 2);
            rig.run();
            rig.run();
            check (lo.notesOf (2).size() == 3, "UNDO: the track before that take");

            // 4. the track's CLEAR: an empty track again
            lo.post (lp::Looper::Cmd::clear, 2);
            rig.run();
            check (! lo.playsNotes (2) && ! m.tracks[2].notes.load() && ! m.tracks[2].has.load() && lo.lane (2).count.load() == 0, "CLEAR: no notes, an empty track");
            // a recording track refuses an edit
            lo.noteSettings.recQuantize.store (ne::gridOff);
            lo.post (lp::Looper::Cmd::rec, 2);
            guard = 0;
            while (core->track (2).pass == lp::BarCore::Pass::none && ++guard < 3000) rig.run();
            check (! lo.setTrackNotes (2, { { 0, 1000, 60, 100 } }), "a track that records refuses an edit");
            lo.post (lp::Looper::Cmd::stop);
            rig.run();

            // 5. the setting is kept with the state
            lo.noteSettings.recQuantize.store (ne::grid8T);
            juce::MemoryBlock saved;
            rig.proc->getStateInformation (saved);
            Rig other;
            other.proc->setStateInformation (saved.getData(), (int) saved.getSize());
            check (other.looper().noteSettings.recQuantize.load() == ne::grid8T, "state: REC QUANTIZE back");
        }
        {
            // 6. an AUDIO IN track: its notes are edited beside its sound (BAND reads them), the sound stays
            Rig rig;
            rig.set (lpp::id::bars, 1.0f);
            rig.prepare();
            rig.run();
            auto& lo = rig.looper();
            const auto* core = lo.getCore();
            check (take (rig, 5, { { 20000, 48, 100 }, { 30000, 48, 0 } }, 0.3f), "a take on the AUDIO IN track");
            rig.run();
            auto v = lo.notesOf (5);
            // (the test signal is itself heard as a guitar note: the lane holds it and the keyboard's)
            const size_t before = v.size();
            bool hadNotes = false;
            for (const auto& n : v) hadNotes = hadNotes || (n.start == 20000 && n.key == 48 && n.length == 10000);
            v.push_back ({ 60000, 5000, 52, 90 });
            const bool staged5 = lo.setTrackNotes (5, v);
            check (hadNotes && staged5 && ! lo.playsNotes (5), "its notes edited (" + starts (v) + (staged5 ? ", staged" : ", refused") + (lo.playsNotes (5) ? ", plays" : "") + ")");
            rig.run();
            check (core->track (5).has && lo.meters.tracks[5].audio.load() && ! lo.meters.tracks[5].notes.load() && lo.notesOf (5).size() == before + 1,
                   "AUDIO IN: the sound stays, the notes beside it changed (" + juce::String ((int) lo.notesOf (5).size()) + ")");
            // a NOTES-only session keeps the timeline: LENGTH asked while locked is put back
            Rig only;
            only.set (lpp::id::bars, 1.0f);
            only.prepare();
            only.run();
            only.looper().noteSettings.recQuantize.store (ne::grid16);
            check (take (only, 2, { { 30000, 60, 100 }, { 36000, 60, 0 } }), "a NOTES take alone");
            waitFor ([&only] { return only.looper().notesStaged() > 0; }, 500);
            only.run();
            only.set (lpp::id::bars, 2.0f);
            only.run();
            only.run();
            check (only.looper().meters.locked.load() && (int) only.get (lpp::id::bars) == 1 && only.looper().getCore()->length == L,
                   "only NOTES tracks: the loop stays locked (LENGTH put back)");
        }
        return 0;
    }

    //==============================================================================
    // 0.6.0: the piano roll (ui/PianoRoll), offscreen: its edits by function, by the mouse and
    // by the keys, against the looper's lane
    struct TakeEv { long long at; int key; int vel; };
    bool takeOn (Rig& rig, int k, const std::vector<TakeEv>& evs)
    {
        auto& lo = rig.looper();
        const auto* core = lo.getCore();
        lo.post (lp::Looper::Cmd::arm, k);
        rig.run();
        lo.post (lp::Looper::Cmd::rec, k);
        bool wrote = false;
        for (int guard = 0; guard < 4000; ++guard)
        {
            const bool writing = core->track (k).pass == lp::BarCore::Pass::writing;
            wrote = wrote || writing;
            if (wrote && ! writing)
                break;
            std::vector<std::array<int, 4>> block;
            if (writing)
                for (const auto& e : evs)
                    if (e.at >= core->pos && e.at < core->pos + 128)
                        block.push_back ({ e.vel > 0 ? 0x90 : 0x80, e.key, e.vel, (int) (e.at - core->pos) });
            rig.runV (block);
        }
        return wrote;
    }

    int testRoll()
    {
        namespace ne = lp::noteedit;
        using Roll = jamrack::ui::PianoRoll;
        const long long L = 115200, beat = 28800, step = 7200;     // 1 bar of 4 at 100 BPM; 1/16
        Rig rig;
        rig.set (lpp::id::bars, 1.0f);
        rig.prepare();
        rig.run();
        auto& lo = rig.looper();
        const auto* core = lo.getCore();
        lo.noteSettings.recQuantize.store (ne::grid16);
        check (takeOn (rig, 2, { { beat + 300, 60, 100 }, { beat + 5000, 60, 0 }, { 2 * beat - 200, 64, 90 }, { 2 * beat + 4000, 64, 0 } }),
               "a quantized take on track 3");
        for (int i = 0; i < 500 && lo.notesStaged() == 0; ++i)
            juce::Thread::sleep (1);
        rig.run();
        check (lo.notesOf (2).size() == 2 && lo.meters.tracks[2].notes.load(), "track 3 is a NOTES track with two notes");

        Roll roll (*rig.proc);
        roll.setSize (1200, 420);
        roll.setAskBeforeConverting (false);
        roll.setTrack (2);
        roll.refreshNow();
        // after an edit: the audio thread adopts, the roll reads the lane again; both must agree
        const auto settle = [&]
        {
            rig.run();
            const auto mine = roll.model();
            roll.refreshNow();
            const auto lane = lo.notesOf (2 + 0 * 0);
            const auto& now = roll.model();
            bool same = now.size() == lane.size() && now.size() == mine.size();
            for (size_t i = 0; same && i < now.size(); ++i)
                same = now[i].start == lane[i].start && now[i].length == lane[i].length && now[i].key == lane[i].key && now[i].velocity == lane[i].velocity
                    && mine[i].start == now[i].start && mine[i].key == now[i].key && mine[i].selected == now[i].selected;
            return same;
        };
        const auto find = [&roll] (long long start, int key) -> int
        {
            const auto& v = roll.model();
            for (int i = 0; i < (int) v.size(); ++i)
                if (v[(size_t) i].start == start && v[(size_t) i].key == key) return i;
            return -1;
        };
        check (roll.model().size() == 2 && find (beat, 60) >= 0 && find (2 * beat, 64) >= 0 && roll.snap() == ne::grid16, "the roll shows the track's notes; SNAP 1/16");

        // ---- by function
        check (roll.addNote (3 * beat, 67) && settle() && roll.model().size() == 3 && find (3 * beat, 67) >= 0
                   && roll.model()[(size_t) find (3 * beat, 67)].length == step && roll.selectedCount() == 1,
               "a note added: one SNAP step long, selected, in the lane");
        check (roll.moveSelected (-step, 2) && settle() && find (3 * beat - step, 69) >= 0 && find (3 * beat, 67) < 0, "moved a step earlier and two keys up");
        check (roll.resizeSelected (step) && settle() && roll.model()[(size_t) find (3 * beat - step, 69)].length == 2 * step, "stretched by a step");
        check (roll.setVelocitySelected (40) && settle() && roll.model()[(size_t) find (3 * beat - step, 69)].velocity == 40, "its velocity set");
        check (roll.addNote (0, 72) && settle() && roll.model()[(size_t) find (0, 72)].length == 2 * step, "a new note takes the last length used");
        check (! roll.quantize(), "QUANTIZE with every note on the grid: nothing to do");
        roll.select (find (beat, 60), false);
        check (roll.moveSelected (500, 0) && settle() && find (beat + 500, 60) >= 0, "a note moved off the grid");
        roll.clearSelection();
        check (roll.quantize() && settle() && find (beat, 60) >= 0 && find (beat + 500, 60) < 0, "QUANTIZE (nothing selected: all the notes): back on the line");
        check (roll.undo() && settle() && find (beat + 500, 60) >= 0, "UNDO: off the grid again");
        check (roll.redo() && settle() && find (beat, 60) >= 0 && ! roll.canRedo(), "REDO");
        roll.select (find (0, 72), false);
        check (roll.deleteSelected() && settle() && roll.model().size() == 3 && find (0, 72) < 0, "the selected note deleted");
        check (roll.undo() && settle() && roll.model().size() == 4 && find (0, 72) >= 0, "UNDO: it is back");

        // ---- by the mouse (synthesised events, the roll offscreen)
        juce::Point<float> downAt;
        const juce::Time downTime = juce::Time::getCurrentTime();
        const auto ev = [&] (juce::Point<float> p, int clicks, bool dragged, juce::ModifierKeys mods = {})
        {
            return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), p, mods, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                     &roll, &roll, juce::Time::getCurrentTime(), downAt, downTime, clicks, dragged);
        };
        const auto dragFromTo = [&] (juce::Point<float> a, juce::Point<float> b)
        {
            downAt = a;
            roll.mouseDown (ev (a, 1, false));
            roll.mouseDrag (ev (a + (b - a) * 0.5f, 1, true));
            roll.mouseDrag (ev (b, 1, true));
            roll.mouseUp (ev (b, 1, true));
        };
        const auto doubleClick = [&] (juce::Point<float> p)
        {
            downAt = p;
            roll.mouseDown (ev (p, 1, false));
            roll.mouseUp (ev (p, 1, false));
            roll.mouseDown (ev (p, 2, false));
            roll.mouseDoubleClick (ev (p, 2, false));
            roll.mouseUp (ev (p, 2, false));
        };
        const float pxPerStep = (float) roll.gridArea().getWidth() * (float) step / (float) L;
        const float rowPx = roll.noteBounds (0).getHeight();
        roll.clearSelection();
        {
            const int i = find (2 * beat, 64);
            const auto c = roll.noteBounds (i).getCentre();
            dragFromTo (c, c + juce::Point<float> (pxPerStep * 1.1f, -3.0f * rowPx));
            check (settle() && find (2 * beat + step, 67) >= 0 && find (2 * beat, 64) < 0 && roll.selectedCount() == 1,
                   "mouse: a note dragged a step later (snapped) and three keys up");
        }
        {
            const int i = find (2 * beat + step, 67);
            const auto r = roll.noteBounds (i);
            const long long before = roll.model()[(size_t) i].length;
            dragFromTo ({ r.getRight() - 1.5f, r.getCentreY() }, { r.getRight() - 1.5f + pxPerStep, r.getCentreY() });
            check (settle() && roll.model()[(size_t) find (2 * beat + step, 67)].length == ((before + step + step / 2) / step) * step,
                   "mouse: its right edge dragged: a step longer, the end on the grid (" + juce::String (before) + " -> "
                       + juce::String (roll.model()[(size_t) find (2 * beat + step, 67)].length) + ")");
        }
        doubleClick (roll.pointFor (2 * step + 1000, 76));
        check (settle() && find (2 * step, 76) >= 0 && roll.model().size() == 5, "mouse: a double-click on the background adds a note on the SNAP line before it");
        doubleClick (roll.noteBounds (find (2 * step, 76)).getCentre());
        check (settle() && find (2 * step, 76) < 0 && roll.model().size() == 4, "mouse: a double-click on a note deletes it");
        {
            const auto g = roll.gridArea().toFloat();
            dragFromTo ({ g.getX() + 2.0f, g.getY() + 2.0f }, { g.getRight() - 2.0f, g.getBottom() - 2.0f });
            int shown = 0;
            for (int i = 0; i < (int) roll.model().size(); ++i)
                shown += g.intersects (roll.noteBounds (i)) ? 1 : 0;
            check (shown > 0 && roll.selectedCount() == shown, "mouse: a box over the grid selects the notes in it (" + juce::String (roll.selectedCount()) + ")");
            downAt = { g.getX() + 3.0f, g.getY() + 3.0f };
            roll.mouseDown (ev (downAt, 1, false));
            roll.mouseUp (ev (downAt, 1, false));
            check (roll.selectedCount() == 0, "mouse: a click on the background clears the selection");
        }
        {
            const int i = find (beat, 60);
            const auto v = roll.velocityArea().toFloat();
            const float x = roll.noteBounds (i).getX() + 1.0f;
            dragFromTo ({ x, v.getBottom() - 4.0f }, { x, v.getY() + 2.0f });
            const int vel = roll.model()[(size_t) find (beat, 60)].velocity;
            check (settle() && vel >= 120, "mouse: the velocity stem dragged to the top (" + juce::String (vel) + ")");
        }
        // ---- the keys
        roll.select (find (beat, 60), false);
        check (roll.keyPressed (juce::KeyPress (juce::KeyPress::upKey)) && settle() && find (beat, 61) >= 0, "keys: up = a semitone");
        check (roll.keyPressed (juce::KeyPress (juce::KeyPress::rightKey)) && settle() && find (beat + step, 61) >= 0, "keys: right = a SNAP step");
        check (roll.keyPressed (juce::KeyPress (juce::KeyPress::deleteKey)) && settle() && find (beat + step, 61) < 0, "keys: Delete");
        check (roll.keyPressed (juce::KeyPress ('z', juce::ModifierKeys::commandModifier, 0)) && settle() && find (beat + step, 61) >= 0, "keys: Ctrl+Z");
        check (roll.keyPressed (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0)) && roll.selectedCount() == (int) roll.model().size(), "keys: Ctrl+A");
        check (! roll.keyPressed (juce::KeyPress ('q')), "keys: a letter is left to the computer keyboard (it plays notes)");
        bool closed = false;
        roll.onClose = [&closed] { closed = true; };
        check (roll.keyPressed (juce::KeyPress (juce::KeyPress::escapeKey)) && closed, "keys: Escape = back to the arrange view");

        // ---- a track that holds a recorded sound: the first edit makes it a NOTES track
        lo.noteSettings.recQuantize.store (ne::gridOff);
        check (takeOn (rig, 3, { { 10000, 60, 100 }, { 18000, 60, 0 } }), "an ordinary take on track 4");
        rig.run();
        roll.setTrack (3);
        roll.refreshNow();
        check (roll.model().size() == 1 && lo.meters.tracks[3].audio.load() && roll.statusText().contains ("recorded sound"),
               "the roll shows its notes and says it holds a recorded sound (\"" + roll.statusText() + "\")");
        roll.select (0, false);
        check (roll.quantize(), "QUANTIZE on it");
        rig.run();
        roll.refreshNow();
        check (! core->track (3).has && lo.meters.tracks[3].notes.load() && roll.model().size() == 1 && roll.model()[0].start == 7200,
               "the track now plays its notes (the sound dropped), the note on the grid");
        // a track that records refuses edits
        lo.post (lp::Looper::Cmd::rec, 3);
        int guard = 0;
        while (core->track (3).pass == lp::BarCore::Pass::none && ++guard < 3000) rig.run();
        roll.refreshNow();
        check (! roll.addNote (0, 60) && roll.statusText().contains ("record"), "while the track records the roll refuses edits");
        lo.post (lp::Looper::Cmd::stop);
        rig.run();
        return 0;
    }

    int testLocate()
    {
        const auto tl = lp::Looper::timelineFor (120.0, 4, 2, 48000.0);    // 192000 frames
        CoreRig r (tl.length, tl.bar, 192, 320);
        const double period = 997.0;
        const auto f0 = [period] (long long w) { return (float) std::sin (2.0 * juce::MathConstants<double>::pi * (double) w / period); };
        const auto f1 = [] (long long w) { return (float) (0.5 * std::cos ((double) w * 0.0031)); };
        r.input = [&] (int k, long long w) { return w < 0 ? 0.0f : (k == 0 ? f0 (w) : (k == 1 ? f1 (w) : 0.0f)); };
        r.core->pressRec (0, false);
        r.core->beginPassAt (1, 0, false);
        r.runUntilPassEnds (0, 2 * tl.length);
        r.runUntilPassEnds (1, 2 * tl.length);
        check (r.core->track (0).mode == lp::Mode::play && r.core->track (1).mode == lp::Mode::play, "two tracks recorded");
        r.runFrames (5120);
        // a jump while playing: bar 2, beat 3
        const long long to = tl.bar + 2 * tl.beat;
        const long long from = r.core->pos;
        const float before0 = r.outL[0][127];
        check (r.core->locate (to), "the play head jumps to bar 2 beat 3");
        r.run (512);
        const int xf = (int) std::lround (lp::BarCore::crossfadeSeconds * 48000.0);
        bool aligned = true;
        for (int s = xf; s < 512; ++s)
            aligned = aligned && r.outL[0][(size_t) s] == f0 ((to + s) % tl.length) && r.outL[1][(size_t) s] == f1 ((to + s) % tl.length);
        check (aligned, "after the " + juce::String (xf) + "-frame crossfade, both tracks play the new position, to the sample");
        float worst = std::abs (r.outL[0][0] - before0);
        for (int s = 1; s < xf + 2; ++s)
            worst = juce::jmax (worst, std::abs (r.outL[0][(size_t) s] - r.outL[0][(size_t) s - 1]));
        const float natural = (float) (2.0 * juce::MathConstants<double>::pi / period);
        const float jump = std::abs (f0 (to) - f0 ((from + 128) % tl.length));
        check (worst <= natural + 2.0f / (float) xf + 1e-4f,
               "the crossfade: no step larger than " + juce::String (natural + 2.0f / (float) xf, 4) + " (worst " + juce::String (worst, 4)
                   + "; the jump without it: " + juce::String (jump, 3) + ")");
        std::printf ("locate: jump of %lld frames, crossfade %d frames, worst step %.4f (signal %.4f), hard jump %.3f\n",
                     to - from, xf, worst, natural, jump);
        // refused while a pass waits or writes
        r.core->pressRec (2, false);
        check (! r.core->locate (0) && r.core->track (2).pass != lp::BarCore::Pass::none, "a track waiting to record: the play head stays");
        r.core->pressRec (2, false);           // cancelled
        check (r.core->locate (0), "nothing recording: it moves again");
        // stopped: it just moves (no crossfade needed)
        r.core->stop();
        check (r.core->locate (tl.bar) && r.core->pos == tl.bar, "stopped: the play head moves to bar 2");
        return 0;
    }

    //==============================================================================
    /** The metronome's modes through the app's processor: the click on the output or not. */
    int testMetModes()
    {
        Rig rig;
        rig.set (lpp::id::bars, 2.0f);
        rig.set (lpp::id::metVol, 1.0f);
        for (int k = 0; k < 6; ++k)
            rig.set (lpp::trackParamId (k, lpp::tSrc), (float) lpp::sourceInstrument);   // no AUDIO IN monitoring
        rig.prepare();
        rig.runFor (0.3);
        const char* modeNames[4] = { "NEVER", "REC ONLY", "REC + PLAY", "ALWAYS" };
        // expected: stopped / playing / recording
        const bool expect[4][3] = { { false, false, false }, { false, false, true }, { false, true, true }, { true, true, true } };
        int wrong = 0;
        for (int mode = 0; mode < 4; ++mode)
        {
            rig.set (lpp::id::metMode, (float) mode);
            rig.looper().post (lp::Looper::Cmd::clearAll);
            rig.looper().post (lp::Looper::Cmd::stop);
            rig.runFor (0.1);
            rig.looper().post (lp::Looper::Cmd::stop);        // stopped, at bar 1
            rig.runFor (0.2);
            const double stopped = rig.runFor (1.3);
            rig.looper().post (lp::Looper::Cmd::play);
            rig.runFor (0.05);
            const double playing = rig.runFor (1.3);
            rig.looper().post (lp::Looper::Cmd::stop);
            rig.runFor (0.2);
            rig.looper().post (lp::Looper::Cmd::rec, 3);      // track 4, nothing played into it
            rig.runFor (0.05);
            const double recording = rig.runFor (1.3);
            const bool got[3] = { stopped > 0.1, playing > 0.1, recording > 0.1 };
            for (int s = 0; s < 3; ++s)
                wrong += got[s] == expect[mode][s] ? 0 : 1;
            check (got[0] == expect[mode][0] && got[1] == expect[mode][1] && got[2] == expect[mode][2],
                   juce::String (modeNames[mode]) + ": click stopped " + (got[0] ? "yes" : "no") + ", playing " + (got[1] ? "yes" : "no")
                       + ", recording " + (got[2] ? "yes" : "no") + " (peaks " + juce::String (stopped, 3) + " / " + juce::String (playing, 3)
                       + " / " + juce::String (recording, 3) + ")");
            std::printf ("metmodes: %-10s stopped %.3f, playing %.3f, recording %.3f\n", modeNames[mode], stopped, playing, recording);
        }
        // ALWAYS: its own START / STOP while the transport is stopped
        rig.looper().post (lp::Looper::Cmd::stop);
        rig.looper().post (lp::Looper::Cmd::clearAll);
        rig.set (lpp::id::metMode, (float) lpp::metAlways);
        rig.runFor (0.2);
        rig.looper().post (lp::Looper::Cmd::metStartStop);
        rig.runFor (0.2);
        const double practiceOff = rig.runFor (1.3);
        rig.looper().post (lp::Looper::Cmd::metStartStop);
        rig.runFor (0.1);
        const double practiceOn = rig.runFor (1.3);
        check (practiceOff < 1e-4 && practiceOn > 0.1, "ALWAYS, stopped: STOP silences the practice click, START brings it back");
        // the count-in is heard even with NEVER
        rig.set (lpp::id::metMode, (float) lpp::metNever);
        rig.set (lpp::id::countIn, 1.0f);
        rig.looper().post (lp::Looper::Cmd::stop);
        rig.looper().post (lp::Looper::Cmd::stop);
        rig.runFor (0.2);
        rig.looper().post (lp::Looper::Cmd::rec, 2);
        rig.runFor (0.05);
        const double countInPeak = rig.runFor (1.5);
        const auto* core = rig.looper().getCore();
        check (countInPeak > 0.1 && ! core->running, "NEVER with COUNT-IN 1 BAR: the count-in clicks, the transport waits");
        rig.runFor (1.2);
        check (core->running && core->track (2).mode == lp::Mode::rec, "after the bar of count-in: the take starts on bar 1");
        check (wrong == 0, "every mode as documented");
        return 0;
    }

    //==============================================================================
    int testArrange()
    {
        namespace ar = jamrack::arrange;
        const double L = 192000.0, span = 48000.0;
        check (ar::followStart (ar::Scroll::page, 10000.0, 0.0, span, L) == 0.0, "PAGE: the play head on the page: the view stays");
        check (ar::followStart (ar::Scroll::page, 50000.0, 0.0, span, L) == 48000.0, "PAGE: past the page's edge: the next page");
        check (ar::followStart (ar::Scroll::page, 5000.0, 144000.0, span, L) == 0.0, "PAGE: the loop wraps: back to the first page");
        check (ar::followStart (ar::Scroll::page, 191000.0, 0.0, 50000.0, L) == L - 50000.0, "PAGE: the last page ends with the loop");
        check (ar::followStart (ar::Scroll::centre, 100000.0, 0.0, span, L) == 76000.0, "CENTER: the play head in the middle");
        check (ar::followStart (ar::Scroll::centre, 1000.0, 0.0, span, L) == 0.0
                   && ar::followStart (ar::Scroll::centre, 191000.0, 0.0, span, L) == L - span,
               "CENTER: clamped at the loop's ends");
        check (ar::followStart (ar::Scroll::manual, 150000.0, 20000.0, span, L) == 20000.0, "MANUAL: the view does not follow");
        check (ar::followStart (ar::Scroll::page, 150000.0, 0.0, L, L) == 0.0, "the whole loop in view: nothing to follow");
        // zoom
        check (ar::clampZoom (1000.0, L, 24000.0) == L / 12000.0 && ar::clampZoom (0.2, L, 24000.0) == 1.0,
               "zoom: from the whole loop to half a beat");
        const double ns = ar::spanFor (4.0, L, 24000.0);
        const double st = ar::zoomAround (0.0, L, ns, 96000.0, L);
        check (ns == 48000.0 && std::abs ((96000.0 - st) / ns - 0.5) < 1e-9, "zooming in around a frame keeps it under the mouse");
        // reverse and half speed, as heard
        double out[4][2];
        int n = ar::playbackSpans (1000.0, 2000.0, 10000.0, true, false, 0, out);
        check (n == 1 && out[0][0] == 8000.0 && out[0][1] == 9000.0, "REVERSE: [1000, 2000) is heard at [8000, 9000)");
        n = ar::playbackSpans (1000.0, 2000.0, 10000.0, false, true, 0, out);
        check (n == 1 && out[0][0] == 2000.0 && out[0][1] == 4000.0, "HALF SPEED, first cycle: twice as long, twice as late");
        n = ar::playbackSpans (1000.0, 2000.0, 10000.0, false, true, 1, out);
        check (n == 0, "HALF SPEED, second cycle: the first half of the loop is not heard");
        n = ar::playbackSpans (6000.0, 7000.0, 10000.0, false, true, 1, out);
        check (n == 1 && out[0][0] == 2000.0 && out[0][1] == 4000.0, "HALF SPEED, second cycle: the second half");
        n = ar::playbackSpans (9500.0, 10500.0, 10000.0, false, false, 0, out);
        check (n == 2 && out[0][0] == 9500.0 && out[0][1] == 10000.0 && out[1][0] == 0.0 && out[1][1] == 500.0,
               "a note across the loop's end: two pieces");
        check (ar::bufferFrameAt (3000.0, 10000.0, false, true, 1) == 6500.0 && ar::bufferFrameAt (3000.0, 10000.0, true, false, 0) == 7000.0,
               "the inverse (waveforms): half speed and reverse");
        check (ar::halfCycle (2500.0, 5000.0, 10000.0, false) == 0 && ar::halfCycle (7500.0, 5000.0, 10000.0, false) == 1,
               "half speed: the half played follows the read head");
        check (ar::snapToBeat (36000.0, 24000, 192000) == 48000 && ar::snapToBeat (191000.0, 24000, 192000) == 0,
               "the play head snaps to the nearest beat (the loop's end is its start)");
        return 0;
    }

    //==============================================================================
    // 0.3.2: the app's window content (ui/AppContent) at a few sizes, offscreen
    int testAppUi()
    {
        Rig rig;
        rig.prepare();
        for (int i = 0; i < 4; ++i)
            rig.run();
        juce::PropertySet props;
        {
            jamrack::ui::AppContent content (*rig.proc, &props, {});
            content.setDeviceInfo ({ "ASIO: Focusrite USB ASIO  |  48000 Hz, buffer 128  |  guitar in: Analogue 1  |  MIDI out: none",
                                     "48000 Hz, 128  |  in: Analogue 1", "48000 Hz, 128" });
            auto* e = content.getEditor();
            auto* kb = content.getKeyboard();
            check (e != nullptr && kb != nullptr, "the content holds the editor and the keyboard");
            if (e == nullptr || kb == nullptr)
                return 0;
            check (e->isEmbedded(), "the editor is embedded (no corner resizer, the window has the borders)");
            e->setDisplayScaleOverride (1.0f);      // a 100 % display, whatever the PC's own (the readable minimum follows it)
            struct Size { int w, h; };
            for (const bool looper : { false, true })
            {
                e->showLooper (looper);
                for (const auto sz : { Size { 540, 480 }, Size { 1093, 552 }, Size { 1366, 728 }, Size { 1920, 1009 }, Size { 3840, 2089 } })
                {
                    content.setSize (sz.w, sz.h);
                    e->refresh (true);
                    const int lo = 12 * (content.getPcKeys().octave + 1);
                    const auto rep = jamrack::uicheck::check (content, kb, lo, lo + 19);
                    const juce::String where = juce::String (looper ? "LOOPER " : "RACK ") + juce::String (sz.w) + " x " + juce::String (sz.h);
                    check (rep.ok(), where + ": " + juce::String (rep.components) + " components, " + juce::String (rep.problems.size())
                                         + " problem(s)" + (rep.ok() ? juce::String() : ": " + rep.problems[0]));
                    check (kb->getBottom() == content.getHeight() && kb->getWidth() == content.getWidth(),
                           where + ": the keyboard along the bottom of the window");
                    const auto& a = e->getArrangement();
                    check (a.scale >= 0.9f - 1e-4f && a.scale <= 2.0f + 1e-4f, where + ": the view at " + juce::String (a.scale * 100.0f, 0) + " %");
                }
            }
            // 0.5.2: the GUITAR strip of the LOOPER tab reads the guitar's meters and drives the GUITAR face's parameters
            {
                jamrack::ui::GuitarStrip strip (*rig.proc);
                strip.setSize (960, jamrack::ui::GuitarStrip::height);
                auto& m = rig.proc->guitar.meters;
                const auto shows = [&strip] { strip.refresh(); return strip.noteText(); };
                rig.set (midpluck::params::id::mode, 0.0f);
                m.notesHeld.store (0);
                m.midiF.store (40.2f);
                check (shows() == "E2", "GUITAR strip, MONO: the note heard (" + shows() + ")");
                m.notesHeld.store (1);
                m.noteOut.store (52);
                check (shows() == "E3", "GUITAR strip, MONO: the note held, after the shift (" + shows() + ")");
                rig.set (midpluck::params::id::mode, 1.0f);
                m.polyReady.store (false);
                check (shows().startsWith ("loading"), "GUITAR strip, POLY not ready: loading");
                m.polyReady.store (true);
                rig.proc->guitarNotes[0].store ((juce::uint64) 1 << 40 | (juce::uint64) 1 << 47 | (juce::uint64) 1 << 52 | (juce::uint64) 1 << 56);
                rig.proc->guitarNotes[1].store (0);
                check (shows() == "E2 B2 E3 +1", "GUITAR strip, POLY: the notes sounding (" + shows() + ")");
                rig.proc->guitarNotes[0].store (0);
                check (shows() == "-", "GUITAR strip, POLY: no note");
                rig.set (midpluck::params::id::bypass, 1.0f);
                check (shows() == "BYPASSED", "GUITAR strip: BYPASSED");
                rig.set (midpluck::params::id::bypass, 0.0f);
                rig.set (midpluck::params::id::mode, 0.0f);
                m.notesHeld.store (0);
                m.midiF.store (std::numeric_limits<float>::quiet_NaN());
            }
            // the number of octaves follows the width
            content.setSize (900, 600);
            const int narrow = kb->visibleWhiteKeys();
            content.setSize (1800, 600);
            const int wide = kb->visibleWhiteKeys();
            check (narrow >= 14 && wide > narrow, "the keyboard shows more keys when wider (" + juce::String (narrow) + " -> " + juce::String (wide) + " white keys)");
            std::printf ("appui: keyboard at 900 / 1800 pixels: %d / %d white keys\n", narrow, wide);
            // OCT - / OCT + (and the keys W / X): the keys' octave stays on screen, and is kept
            content.setSize (1000, 600);
            auto& pc = content.getPcKeys();
            bool follows = true;
            for (int oct : { 1, 6, 2 })
            {
                pc.octave = oct;
                pc.changed();
                follows = follows && kb->showsNotes (12 * (oct + 1), juce::jmin (108, 12 * (oct + 1) + 19));
            }
            check (follows, "octaves 1, 6, 2: the computer keys' notes stay on the on-screen keyboard");
            check (props.getIntValue ("kbOctave") == 2, "the octave is kept in the settings");
        }
        {
            jamrack::ui::AppContent again (*rig.proc, &props, {});
            check (again.getPcKeys().octave == 2, "a new window opens at the kept octave");
        }
        std::printf ("appui: the app's content checked at 5 sizes x 2 tabs\n");
        return 0;
    }

    //==============================================================================
    // 0.7.0: PROJECTS (looper/Project): the looper's tracks saved in a file and opened again
    bool sameSet (const lp::Looper::LoopSet& a, const lp::Looper::LoopSet& b, juce::String& why)
    {
        if (a.length != b.length || a.bar != b.bar || a.beat != b.beat || a.beats != b.beats || a.bars != b.bars
            || a.bpm != b.bpm || a.sampleRate != b.sampleRate)
        {
            why = "timeline";
            return false;
        }
        for (int k = 0; k < lp::numTracks; ++k)
        {
            const auto& x = a.tracks[k];
            const auto& y = b.tracks[k];
            if (x.audio != y.audio || x.playsNotes != y.playsNotes || x.bandPart != y.bandPart)
            {
                why = "flags of track " + juce::String (k + 1);
                return false;
            }
            if (x.l != y.l || x.r != y.r)
            {
                why = "sound of track " + juce::String (k + 1);
                return false;
            }
            if (x.notes.size() != y.notes.size())
            {
                why = "note count of track " + juce::String (k + 1) + " (" + juce::String ((int) x.notes.size()) + " / " + juce::String ((int) y.notes.size()) + ")";
                return false;
            }
            for (size_t i = 0; i < x.notes.size(); ++i)
                if (x.notes[i].start != y.notes[i].start || x.notes[i].length != y.notes[i].length || x.notes[i].key != y.notes[i].key
                    || x.notes[i].velocity != y.notes[i].velocity)
                {
                    why = "notes of track " + juce::String (k + 1);
                    return false;
                }
        }
        return true;
    }

    double rmsOf (const std::vector<float>& v)
    {
        double s = 0.0;
        for (const float x : v)
            s += (double) x * (double) x;
        return v.empty() ? 0.0 : std::sqrt (s / (double) v.size());
    }

    int testProject()
    {
        namespace ne = lp::noteedit;
        namespace pj = lp::project;
        using Set = lp::Looper::LoopSet;
        const long long L = 115200, beat = 28800;                 // 1 bar of 4 at 100 BPM, 48 kHz
        const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                .getChildFile ("jamrack-project-test-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt()));
        folder.createDirectory();
        const auto file = folder.getChildFile ("my song.jamrack");

        // ---- the resampler alone: a sine that fits the loop a whole number of times
        {
            const double pi = 3.14159265358979323846;
            const auto sine = [pi] (long long frames, int cycles)
            {
                std::vector<float> v ((size_t) frames);
                for (long long i = 0; i < frames; ++i)
                    v[(size_t) i] = (float) (0.5 * std::sin (2.0 * pi * (double) cycles * (double) i / (double) frames));
                return v;
            };
            const auto worst = [] (const std::vector<float>& a, const std::vector<float>& b)
            {
                double e = a.size() == b.size() ? 0.0 : 1.0e9;
                for (size_t i = 0; i < a.size() && i < b.size(); ++i)
                    e = std::max (e, (double) std::abs (a[i] - b[i]));
                return e;
            };
            const double down = worst (pj::resampleLoop (sine (48000, 440), 44100), sine (44100, 440));
            const double up = worst (pj::resampleLoop (sine (44100, 440), 48000), sine (48000, 440));
            const double high = worst (pj::resampleLoop (sine (48000, 15000), 44100), sine (44100, 15000));
            check (down < 1.0e-3 && up < 1.0e-3, "resampling a loop: a 440 Hz sine 48 -> 44.1 kHz and back lands on the exact sine (worst error "
                                                     + juce::String (down, 6) + " / " + juce::String (up, 6) + ")");
            check (high < 0.02, "a 15 kHz sine 48 -> 44.1 kHz: worst error " + juce::String (high, 4));
            const auto same = pj::resampleLoop (sine (1000, 3), 1000);
            check (same == sine (1000, 3), "the same length: the samples as they are");
            // above the new rate's band: gone, not folded back
            const auto gone = pj::resampleLoop (sine (48000, 23000), 44100);
            check (rmsOf (gone) < 0.01, "a 23 kHz sine brought to 44.1 kHz is removed (RMS " + juce::String (rmsOf (gone), 5) + ")");
        }

        Rig rig;
        rig.set (lpp::id::bars, 1.0f);
        rig.prepare();
        rig.run();
        auto& lo = rig.looper();
        const auto* core = lo.getCore();

        // ---- three kinds of track: recorded sound with its notes (track 3), NOTES (track 4), AUDIO IN (track 6)
        check (takeOn (rig, 2, { { beat + 300, 60, 100 }, { beat + 9000, 60, 0 }, { 2 * beat + 100, 64, 90 }, { 2 * beat + 8000, 64, 0 } }),
               "a take on track 3 (recorded sound, its notes beside it)");
        lo.noteSettings.recQuantize.store (ne::grid16);
        int stagedBefore = lo.notesStaged();
        check (takeOn (rig, 3, { { 14600, 48, 100 }, { 22000, 48, 0 }, { 3 * beat - 100, 55, 80 }, { 3 * beat + 6000, 55, 0 } }),
               "a REC QUANTIZE take on track 4 (a NOTES track)");
        for (int i = 0; i < 2000 && lo.notesStaged() == stagedBefore; ++i)
        {
            juce::Thread::sleep (1);
            rig.run();
        }
        rig.run();
        lo.noteSettings.recQuantize.store (ne::gridOff);
        {
            lo.post (lp::Looper::Cmd::arm, 5);
            rig.run();
            lo.post (lp::Looper::Cmd::rec, 5);
            bool wrote = false;
            for (int guard = 0; guard < 4000; ++guard)
            {
                const bool writing = core->track (5).pass == lp::BarCore::Pass::writing;
                wrote = wrote || writing;
                if (wrote && ! writing)
                    break;
                rig.run ({}, 0.3f);
            }
            check (wrote && core->track (5).has, "a take of the audio input on track 6");
        }
        lo.post (lp::Looper::Cmd::arm, -1);
        lo.post (lp::Looper::Cmd::stop);
        for (int i = 0; i < 2000 && lo.notesStaged() == stagedBefore; ++i)
            juce::Thread::sleep (1);
        rig.runFor (0.2);
        rig.set (lpp::trackParamId (2, lpp::tVol), 0.37f);
        rig.set (lpp::trackParamId (3, lpp::tMute), 1.0f);
        rig.run();

        Set ref;
        juce::String error;
        check (lo.captureLoops (ref, error), "the six tracks are read for the project" + (error.isEmpty() ? juce::String() : " (" + error + ")"));
        check (ref.length == L && ref.bar == L && ref.beat == beat && ref.beats == 4 && ref.bars == 1 && ref.bpm == 100.0 && ref.sampleRate == 48000.0,
               "the loop: 1 bar of 4 beats at 100 BPM, " + juce::String (ref.length) + " frames");
        check (ref.tracks[2].audio && ! ref.tracks[2].playsNotes && ref.tracks[2].notes.size() == 2 && rmsOf (ref.tracks[2].l) > 1.0e-4,
               "track 3: sound + 2 notes beside it (RMS " + juce::String (rmsOf (ref.tracks[2].l), 5) + ")");
        check (! ref.tracks[3].audio && ref.tracks[3].playsNotes && ref.tracks[3].notes.size() == 2 && ref.tracks[3].notes[0].start % 7200 == 0,
               "track 4: a NOTES track, 2 notes on the 1/16 grid, no sound (" + juce::String ((int) ref.tracks[3].notes.size()) + " notes, first at "
                   + juce::String (ref.tracks[3].notes.empty() ? -1 : ref.tracks[3].notes[0].start) + ", sound " + juce::String ((int) ref.tracks[3].audio) + ", plays " + juce::String ((int) ref.tracks[3].playsNotes) + ")");
        check (ref.tracks[5].audio && rmsOf (ref.tracks[5].l) > 0.05, "track 6: the audio input's sound (RMS " + juce::String (rmsOf (ref.tracks[5].l), 4) + ")");
        check (! ref.tracks[0].audio && ref.tracks[0].notes.empty() && ! ref.tracks[1].audio && ! ref.tracks[4].audio, "tracks 1, 2 and 5: empty");

        // ---- SAVE
        const bool savedFirst = pj::save (*rig.proc, lo, file, error) && file.existsAsFile();
        check (savedFirst, "SAVE writes " + file.getFileName() + " (" + juce::String (file.getSize() / 1024) + " kB)" + (error.isEmpty() ? juce::String() : ": " + error));
        {
            juce::ZipFile zip (file);
            juce::StringArray names;
            for (int i = 0; i < zip.getNumEntries(); ++i)
                names.add (zip.getEntry (i)->filename);
            check (names.contains ("project.xml") && names.contains ("state.bin") && names.contains ("track3.wav") && names.contains ("track6.wav")
                       && ! names.contains ("track4.wav") && names.size() == 4,
                   "the file is a ZIP: project.xml, state.bin, track3.wav, track6.wav (" + names.joinIntoString (", ") + ")");
            std::unique_ptr<juce::InputStream> in (zip.createStreamForEntry (zip.getIndexOfFileName ("track6.wav")));
            juce::MemoryBlock wavData;
            if (in != nullptr)
                in->readIntoMemoryBlock (wavData);
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (new juce::MemoryInputStream (wavData, false), true));
            check (reader != nullptr && reader->lengthInSamples == L && reader->numChannels == 2 && reader->sampleRate == 48000.0
                       && reader->usesFloatingPointData && reader->bitsPerSample == 32,
                   "track6.wav: stereo, 32-bit float, 48 kHz, exactly one loop (a file a DAW imports as it is)");
        }
        check (folder.getNumberOfChildFiles (juce::File::findFiles) == 1, "nothing else is left beside the project (no temporary file)");

        // ---- everything changes, then OPEN
        lo.clearAndApply (120.0, 3, 2);
        rig.set (lpp::trackParamId (2, lpp::tVol), 0.9f);
        rig.set (lpp::trackParamId (3, lpp::tMute), 0.0f);
        rig.runFor (0.3);
        bool anyLeft = false;
        for (const auto& t : lo.meters.tracks)
            anyLeft = anyLeft || t.has.load();
        check (! anyLeft && lo.meters.loopBpm.load() == 120.0 && lo.meters.length.load() != L, "CLEAR, 120 BPM, 3 beats, 2 bars, other mixer values: nothing of the project is left");

        juce::String note;
        check (pj::open (*rig.proc, lo, file, error, note) && note.isEmpty(), "OPEN" + (error.isEmpty() ? juce::String() : ": " + error));
        rig.proc->waitForResources (20000);
        rig.run();
        check (lo.meters.length.load() == L && lo.meters.loopBpm.load() == 100.0 && lo.meters.loopBeats.load() == 4 && lo.meters.loopBars.load() == 1
                   && (int) rig.get (lpp::id::bars) == 1 && (int) rig.get (rk::master::tempo) == 100 && (int) rig.get (lpp::id::metBeats) == 4,
               "the loop is back: 1 bar of 4 at 100 BPM (" + juce::String (lo.meters.length.load()) + " frames), TEMPO / BEATS / LENGTH too");
        check (std::abs (rig.get (lpp::trackParamId (2, lpp::tVol)) - 0.37f) < 1.0e-4f && rig.get (lpp::trackParamId (3, lpp::tMute)) > 0.5f,
               "the mixer is back (track 3 VOL 37, track 4 muted)");
        check (lo.meters.locked.load() && ! lo.meters.running.load() && lo.meters.pos.load() == 0, "the loop is locked, the transport stopped at bar 1");
        check (lo.meters.tracks[2].has.load() && lo.meters.tracks[2].audio.load() && ! lo.meters.tracks[2].notes.load()
                   && lo.meters.tracks[3].has.load() && lo.meters.tracks[3].notes.load() && ! lo.meters.tracks[3].audio.load()
                   && lo.meters.tracks[5].audio.load() && ! lo.meters.tracks[0].has.load(),
               "the tracks show as before: 3 sound, 4 NOTES, 6 sound, the others empty");
        Set now;
        juce::String why;
        check (lo.captureLoops (now, error) && sameSet (ref, now, why), "every track is IDENTICAL to what was saved: sound to the bit, notes, kinds" + (why.isEmpty() ? juce::String() : " (differs: " + why + ")"));

        // ---- it plays, and goes on like a session that was never closed
        rig.set (lpp::trackParamId (3, lpp::tMute), 0.0f);
        lo.post (lp::Looper::Cmd::play);
        const double peak = rig.runFor (2.5);
        check (lo.meters.running.load() && peak > 0.01, "PLAY: the opened loops sound (peak " + juce::String (peak, 3) + ")");
        {
            // an overdub on the opened track 3, then UNDO: the opened sound and notes again
            lo.post (lp::Looper::Cmd::arm, 2);
            rig.run();
            lo.post (lp::Looper::Cmd::rec, 2);
            bool wrote = false;
            for (int guard = 0; guard < 3000 && ! wrote; ++guard)
            {
                rig.run();
                wrote = core->track (2).pass == lp::BarCore::Pass::writing;
            }
            rig.runV ({ { 0x90, 72, 110, 0 } });
            rig.runFor (0.15);
            rig.runV ({ { 0x80, 72, 0, 0 } });
            lo.post (lp::Looper::Cmd::rec, 2);
            for (int guard = 0; guard < 3000 && core->track (2).pass != lp::BarCore::Pass::none; ++guard)
                rig.run();
            lo.post (lp::Looper::Cmd::arm, -1);
            lo.post (lp::Looper::Cmd::stop);
            rig.runFor (0.1);
            Set dubbed;
            const bool read1 = lo.captureLoops (dubbed, error);
            check (wrote && read1 && dubbed.tracks[2].l != ref.tracks[2].l && dubbed.tracks[2].notes.size() == 3,
                   "an overdub on the opened track 3: its sound changes, a third note (" + juce::String ((int) dubbed.tracks[2].notes.size()) + ")");
            lo.post (lp::Looper::Cmd::undo, 2);
            rig.runFor (0.1);
            Set undone;
            const bool read2 = lo.captureLoops (undone, error);
            check (read2 && undone.tracks[2].l == ref.tracks[2].l && undone.tracks[2].r == ref.tracks[2].r && undone.tracks[2].notes.size() == 2,
                   "UNDO: the opened sound to the bit and its 2 notes again");
        }
        {
            // the NOTES track still edits: one note more, then the notes' UNDO
            auto edited = lo.notesOf (3);
            edited.push_back ({ beat, 6000, 60, 100 });
            const int before = lo.notesStaged();
            const bool set = lo.setTrackNotes (3, edited);
            rig.run();
            check (set && lo.notesStaged() > before && lo.notesOf (3).size() == 3 && lo.playsNotes (3), "the opened NOTES track takes an edit (3 notes)");
        }

        // ---- refusals: nothing is lost
        Set before;
        lo.captureLoops (before, error);
        const auto junk = folder.getChildFile ("junk.jamrack");
        junk.replaceWithText ("this is not a project");
        error.clear();
        const bool openedJunk = pj::open (*rig.proc, lo, junk, error, note);
        rig.run();
        Set after;
        lo.captureLoops (after, why);
        why.clear();
        check (! openedJunk && error.isNotEmpty() && sameSet (before, after, why), "a file that is not a project: refused (\"" + error + "\"), the loops untouched");
        error.clear();
        const bool openedNowhere = pj::open (*rig.proc, lo, folder.getChildFile ("nowhere.jamrack"), error, note);
        check (! openedNowhere && error.isNotEmpty(), "a missing file: refused (\"" + error + "\")");
        {
            lo.post (lp::Looper::Cmd::arm, 0);
            rig.run();
            lo.post (lp::Looper::Cmd::rec, 0);
            for (int guard = 0; guard < 3000 && core->track (0).pass != lp::BarCore::Pass::writing; ++guard)
                rig.run();
            error.clear();
            const auto busy = folder.getChildFile ("busy.jamrack");
            const bool refused = core->track (0).pass == lp::BarCore::Pass::writing && ! pj::save (*rig.proc, lo, busy, error) && ! busy.existsAsFile();
            check (refused && error.isNotEmpty(), "SAVE while a track records: refused (\"" + error + "\"), no file");
            lo.post (lp::Looper::Cmd::stop);
            lo.post (lp::Looper::Cmd::clear, 0);
            lo.post (lp::Looper::Cmd::arm, -1);
            rig.runFor (0.2);
        }

        // ---- the same project on a looper at 44.1 kHz
        {
            Rig other;
            other.rate = 44100.0;
            other.set (lpp::id::bars, 4.0f);
            other.prepare();
            other.run();
            auto& lo2 = other.looper();
            error.clear();
            note.clear();
            const bool opened = pj::open (*other.proc, lo2, file, error, note);
            other.proc->waitForResources (20000);
            other.run();
            const auto tl = lp::Looper::timelineFor (100.0, 4, 1, 44100.0);
            check (opened && note.isNotEmpty() && lo2.meters.length.load() == tl.length && tl.length == 105840,
                   "opened at 44.1 kHz: the loop is " + juce::String (lo2.meters.length.load()) + " frames, said so (\"" + note + "\")" + (error.isEmpty() ? juce::String() : ": " + error));
            Set at44;
            const bool read = lo2.captureLoops (at44, error);
            const double r48 = rmsOf (ref.tracks[5].l), r44 = read && at44.tracks[5].audio ? rmsOf (at44.tracks[5].l) : 0.0;
            check (read && at44.tracks[5].audio && (long long) at44.tracks[5].l.size() == tl.length && std::abs (r44 - r48) < 0.01 * r48,
                   "track 6's sound resampled: same level (RMS " + juce::String (r48, 5) + " -> " + juce::String (r44, 5) + ")");
            const bool notesMoved = read && at44.tracks[3].notes.size() == 2 && at44.tracks[3].playsNotes
                                 && at44.tracks[3].notes[0].start == (long long) std::llround ((double) ref.tracks[3].notes[0].start * (double) tl.length / (double) L)
                                 && at44.tracks[3].notes[1].start == (long long) std::llround ((double) ref.tracks[3].notes[1].start * (double) tl.length / (double) L);
            check (notesMoved, "track 4's notes moved in proportion (still a NOTES track)");
            lo2.post (lp::Looper::Cmd::play);
            check (other.runFor (2.5) > 0.01, "it plays at 44.1 kHz");
        }

        // ---- the window: the PROJECT button, the "not saved" star, the recent projects
        {
            juce::PropertySet props;
            jamrack::ui::AppContent content (*rig.proc, &props, {});
            content.setSize (1200, 700);
            rig.runFor (0.1);
            check (content.projectTitle() == "untitled *" && content.hasUnsavedLoops() && content.getProjectButton().getButtonText() == "PROJECT: untitled *",
                   "loops never saved: \"" + content.getProjectButton().getButtonText() + "\"");
            const auto second = folder.getChildFile ("second take");
            error.clear();
            check (content.saveProjectTo (second, error) && folder.getChildFile ("second take.jamrack").existsAsFile(),
                   "SAVE AS \"second take\": the extension .jamrack is added" + (error.isEmpty() ? juce::String() : ": " + error));
            rig.run();
            check (content.projectTitle() == "second take" && ! content.hasUnsavedLoops() && content.getProjectButton().getButtonText() == "PROJECT: second take",
                   "saved: no star (\"" + content.getProjectButton().getButtonText() + "\")");
            lo.post (lp::Looper::Cmd::clear, 5);
            rig.runFor (0.2);
            check (content.projectTitle() == "second take *" && content.hasUnsavedLoops(), "a track cleared: the star is back");
            error.clear();
            check (content.openProjectFrom (file, error), "OPEN \"my song\" from the window" + (error.isEmpty() ? juce::String() : ": " + error));
            rig.proc->waitForResources (20000);
            rig.runFor (0.1);
            check (content.projectTitle() == "my song" && ! content.hasUnsavedLoops() && lo.meters.tracks[5].has.load(), "opened: \"my song\", no star, track 6 back");
            const auto recent = content.recentProjects();
            check (recent.size() == 2 && juce::File (recent[0]) == file && juce::File (recent[1]).getFileName() == "second take.jamrack",
                   "the recent projects: my song, second take");
            content.setSize (540, 480);
            check (content.getProjectButton().getButtonText() == "PROJECT" && content.getProjectButton().getRight() < content.getWidth(),
                   "a narrow window: the button says PROJECT");
            content.newProject();
            rig.runFor (0.3);
            bool any = false;
            for (const auto& t : lo.meters.tracks)
                any = any || t.has.load();
            check (! any && content.projectTitle() == "untitled" && ! content.hasUnsavedLoops(), "NEW: no loop, \"untitled\"");
        }
        // ---- a project made on another machine (Windows, Linux, macOS): with JAMRACK_TEST_PROJECT_FILE
        //      set, the project of this test is copied there when the file is missing, and the file is
        //      opened and compared with what it holds when it is there
        if (const auto path = juce::SystemStats::getEnvironmentVariable ("JAMRACK_TEST_PROJECT_FILE", {}); path.isNotEmpty())
        {
            const juce::File shared (path);
            if (! shared.existsAsFile())
            {
                const bool copied = file.copyFileTo (shared);
                std::printf ("project: %s %s\n", copied ? "wrote" : "COULD NOT WRITE", shared.getFullPathName().toRawUTF8());
            }
            else
            {
                Set inFile;
                juce::MemoryBlock stateInFile;
                error.clear();
                note.clear();
                const bool readOk = pj::read (shared, inFile, stateInFile, error);
                Rig third;
                third.set (lpp::id::bars, 2.0f);
                third.prepare();
                third.run();
                const bool opened = readOk && pj::open (*third.proc, third.looper(), shared, error, note);
                third.proc->waitForResources (20000);
                third.run();
                Set got;
                const bool captured = opened && third.looper().captureLoops (got, error);
                why.clear();
                const bool same = captured && sameSet (inFile, got, why);
                int notes = 0, sounds = 0;
                for (const auto& t : inFile.tracks)
                {
                    notes += (int) t.notes.size();
                    sounds += t.audio ? 1 : 0;
                }
                check (same && sounds > 0 && notes > 0,
                       "a project made on another machine (" + shared.getFileName() + ": " + juce::String (sounds) + " sounds, " + juce::String (notes)
                           + " notes, " + juce::String (inFile.length) + " frames) opens identical to its file"
                           + (error.isEmpty() ? juce::String() : ": " + error) + (why.isEmpty() ? juce::String() : " (differs: " + why + ")"));
                third.looper().post (lp::Looper::Cmd::play);
                const double peakThird = third.runFor (2.5);
                check (peakThird > 0.01 && std::abs (third.get (lpp::trackParamId (2, lpp::tVol)) - 0.37f) < 1.0e-4f,
                       "it plays, with its mixer (peak " + juce::String (peakThird, 3) + ")");
                std::printf ("project: opened %s\n", shared.getFullPathName().toRawUTF8());
            }
        }
        folder.deleteRecursively();
        return 0;
    }

    void printBacktraceAndExit (const char* why)
    {
        std::printf ("CRASH (%s)\n%s\n", why, juce::SystemStats::getStackBacktrace().toRawUTF8());
        std::fflush (stdout);
        std::_Exit (3);
    }
}

int main (int argc, char** argv)
{
    std::set_terminate ([] { printBacktraceAndExit ("std::terminate"); });
    std::signal (SIGABRT, [] (int) { printBacktraceAndExit ("abort"); });
    juce::SystemStats::setApplicationCrashHandler ([] (void*) { printBacktraceAndExit ("crash"); });
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::String group = argc > 1 ? juce::String (argv[1]) : juce::String();
    if (group == "metronome") testMetronome();
    else if (group == "midilearn") testMidiLearn();
    else if (group == "recorder") testRecorder();
    else if (group == "app") testApp();
    else if (group == "pckeys") testPcKeys();
    else if (group == "limiter") testAppLimiter();
    else if (group == "appui") testAppUi();
    else if (group == "bars") testBars();
    else if (group == "midi") testMidiCapture();
    else if (group == "locate") testLocate();
    else if (group == "recat") testRecAt();
    else if (group == "band") testBand();
    else if (group == "notes") testNotes();
    else if (group == "roll") testRoll();
    else if (group == "project") testProject();
    else if (group == "metmodes") testMetModes();
    else if (group == "arrange") testArrange();
   #if defined (__linux__)
    else if (group == "midiport") testMidiPort();
   #endif
    else
    {
        std::fprintf (stderr, "usage: jamrack_looper_tests metronome|midilearn|recorder|app|pckeys|limiter|appui|bars|midi|locate|metmodes|arrange\n");
        return 2;
    }
    std::printf ("%s: %d checks, %d failed\n", group.toRawUTF8(), checks, failures);
    return failures == 0 ? 0 : 1;
}
