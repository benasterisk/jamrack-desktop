// jamrack_check: the JamRack processor and editor (jamrack/src, compiled into this
// tool in their instrument flavour) checked without a DAW.
//
// A rack is described by SPEC, comma-separated modules, each ENGINE:SOUND[:FONT][@LO-HI]:
//   analog:<preset name or 1..13>   gm:<program 0..127>   gmkit:<kit 0..8>   sfz:<bank 0..2>
//   FONT for gm / gmkit: gu (GeneralUser GS, default) or ms (MuseScore General);
//   @LO-HI: the key range in MIDI notes (a split). Example: "gm:0@21-59,sfz:2@60-108"
// Default rack: "gm:0" (one GM piano module, GeneralUser GS).
//
//   jamrack_check rt --wav take.wav [--mode mono|poly] [--block 128] [--rate 48000] [--rack SPEC]
//                    [--notes N] [--out report.json]
//       Runs the WAV (resampled to --rate) through processBlock as a host would (stereo in /
//       out), with N extra MIDI notes struck as a chord every 2 s (held 1.5 s) on top of the
//       guitar. Counts the heap allocations made inside processBlock: operator new (this tool
//       replaces it) and FluidSynth's malloc / realloc / calloc / strdup (its counting hook,
//       src/gm/fluid_alloc_hook.c, watching this thread only); checks that the host's MIDI
//       buffer never grew; times every block (mean, p99, max) against its budget.
//   jamrack_check state --rack SPEC [--mode mono|poly] [--level dB] [--param ID=PLAIN]... [--format probe] --out state.bin
//       Writes the plugin state of that rack (getStateInformation); with --format probe, in
//       the form a JUCE host stores a VST3's state (<VST3PluginState><IComponent>), which
//       vst3_probe --load-state gives to JamRack FX / Inst.
//   jamrack_check memory [--soundfonts folder]
//       Process memory (private bytes, working set) before and after loading GeneralUser GS,
//       then MuseScore General as well, in two GM modules of one instance.
//   jamrack_check snapshot <folder>
//       Renders the editor to PNG (one module, a four-module rack in POLY, SOUND off, BYPASS)
//       at 100 % and 150 %.
//   jamrack_check layout <folder> [--one-scale]
//       0.3.1: the plugin editor (four modules, POLY) at 15 sizes, from the minimum to 4K, each
//       checked (ui_checks.h: nothing clipped outside a scrolling viewport, no overlapping
//       controls, every label's text fits, ...) and rendered at 100 / 125 / 150 / 200 %;
//       then the editor's size kept in the state. layout-report.json in the folder.
//
// jamrack_app_check (the same source compiled with the app's processor, JAMRACK_WITH_LOOPER=1)
// adds:
//   jamrack_app_check looper [--comp take.wav] [--solo take.wav] [--out folder] [--report r.json]
//                            [--rate 48000] [--block 128] [--demo-name file.wav]
//       The scripted looper session, as the app's audio callback would run it (device latency
//       192 in / 320 out): loop lengths at 90 / 100 / 120 BPM with SYNC BEAT and BAR, the
//       count-in, the click's timing (free and locked on the loop); then at 100 BPM, 4 bars,
//       count-in, metronome on: track 1 SFZ bass (MONO, the comp take), track 2 GM strings
//       (POLY), an overdub, UNDO and redo (bit-exact), track 3 ANALOG lead (MONO, the solo
//       take), the three loops alone (the demo WAV: the WAV recorder, no click); REVERSE and
//       HALF SPEED against the loop buffer; MUTE / SOLO on the output; tracks 4-6 (GM piano,
//       SFZ 808, AUDIO IN) and the cost of a block with 6 tracks + GM strings live + POLY;
//       allocations in processBlock (C++ and FluidSynth); the same session with the
//       metronome off: the loops must be bit-identical; the loop memory at 1 and 5 min.
//   jamrack_app_check layout <folder> [--one-scale] [--demo <folder>]
//       0.3.2: the app's window content (ui/AppContent, no window and no audio device), RACK
//       and LOOPER tabs, at the same sizes and scales, with the on-screen keyboard checked
//       (visible, inside, two octaves or more, the computer keys' octave on screen);
//       --demo: three pictures (laptop, 1920 x 1080, 4K, maximised).
//   jamrack_app_check displays
//       0.5.2: the displays as the app sees them (user area in logical pixels, scale factor) and
//       the panels' readable minimum that follows (layout::minScaleFor). No window is opened.
//   jamrack_app_check looper-snapshot <folder>
//       The LOOPER view to PNG after a short session (two loops, a third recording, track 2's
//       instrument open, three footswitches learnt).
//   jamrack_app_check live [--type JACK|ALSA] [--device NAME] [--buffer N] [--rate 48000]
//                          [--seconds 600] --wav take.wav [--mode mono|poly] [--rack SPEC]
//                          [--notes N] [--volume dB|off] [--no-process] [--out report.json]   (Linux)
//       The app's processor on the REAL sound card, as the app runs it: JACK (PipeWire's; the
//       buffer asked for as the app does, linuxaudio::JackBuffer) or ALSA (--buffer, the hardware's),
//       the audio thread made real-time as in the app (linux/LinuxAudio.h). The WAV (looped)
//       replaces the device's input, N extra notes are struck every 2 s as in rt; the output
//       goes to the card at --volume (default off: silence, the same work). Counts the xruns
//       the device reports, the callbacks that came late (more than 1.5 periods after the
//       previous one), times processBlock in every callback, the device manager's CPU load,
//       the allocations in processBlock; a line every 10 s. --no-process: the card alone (silence,
//       no processBlock), to tell the card's dropouts from the processing's.
//
// Limits: allocations made with malloc by JUCE itself are not counted; the MIDI buffer
// check covers the one JUCE container processBlock writes.

#include "JamRackEditor.h"
#include "JamRackProcessor.h"
#include "ui_checks.h"
#if JAMRACK_WITH_LOOPER
 #include "ui/AppContent.h"
#endif
#define JAMRACK_FLUID_ALLOC_HOOK_IMPL 1   // the declarations only, not the malloc macros
#include "gm/fluid_alloc_hook.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

#if JUCE_WINDOWS
 #include <windows.h>
 #include <psapi.h>
 #pragma comment (lib, "psapi.lib")
#endif
#if JUCE_LINUX && JAMRACK_WITH_LOOPER
 #include "linux/LinuxAudio.h"
#endif
#if JUCE_MAC
 #include <mach/mach.h>
#endif

//==============================================================================
// Allocation counter: every operator new of the process goes through here; the ones
// made by the thread that runs processBlock, while it is inside it, are counted (the
// plugin's resource and builder threads allocate on purpose, at the same time).
namespace
{
    thread_local bool counting = false;
    std::atomic<long long> countedNews { 0 };
    thread_local bool inTrace = false;
    std::atomic<int> traced { 0 };
    const bool traceAllocs = juce::SystemStats::getEnvironmentVariable ("JAMRACK_TRACE_ALLOCS", {}).isNotEmpty();   // print where the first 4 come from

    void* allocate (std::size_t size)
    {
        if (counting)
        {
            countedNews.fetch_add (1, std::memory_order_relaxed);
            if (traceAllocs && ! inTrace && traced.fetch_add (1) < 4)
            {
                inTrace = true;
                counting = false;
                std::printf ("allocation of %d bytes in processBlock:\n%s\n", (int) size,
                             juce::SystemStats::getStackBacktrace().toRawUTF8());
                counting = true;
                inTrace = false;
            }
        }
        if (void* p = std::malloc (size == 0 ? 1 : size))
            return p;
        throw std::bad_alloc();
    }
}

void* operator new (std::size_t size) { return allocate (size); }
void* operator new[] (std::size_t size) { return allocate (size); }
void* operator new (std::size_t size, const std::nothrow_t&) noexcept
{
    try { return allocate (size); } catch (...) { return nullptr; }
}
void* operator new[] (std::size_t size, const std::nothrow_t&) noexcept
{
    try { return allocate (size); } catch (...) { return nullptr; }
}
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
    namespace mid = midpluck::params::id;
    namespace jid = jamrack::params::id;
    namespace rk = jamrack::rack;

    void setParam (JamRackProcessor& p, const juce::String& paramId, float plainValue)
    {
        auto* param = p.apvts.getParameter (paramId);
        jassert (param != nullptr);
        param->setValueNotifyingHost (param->convertTo0to1 (plainValue));
    }

    juce::String arg (int argc, char** argv, const char* name, const juce::String& fallback = {})
    {
        for (int i = 1; i + 1 < argc; ++i)
            if (juce::String (argv[i]) == name)
                return juce::String (juce::CharPointer_UTF8 (argv[i + 1]));
        return fallback;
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

    juce::StringArray args (int argc, char** argv, const char* name)
    {
        juce::StringArray all;
        for (int i = 1; i + 1 < argc; ++i)
            if (juce::String (argv[i]) == name)
                all.add (juce::String (juce::CharPointer_UTF8 (argv[i + 1])));
        return all;
    }

    /** Builds the rack of SPEC into p (slot 0 exists already); false on a bad spec. */
    bool applyRack (JamRackProcessor& p, const juce::String& spec, juce::String& description)
    {
        juce::StringArray modules;
        modules.addTokens (spec, ",", "");
        modules.trim();
        modules.removeEmptyStrings();
        if (modules.isEmpty() || modules.size() > rk::maxModules)
            return false;
        for (int s = 0; s < modules.size(); ++s)
        {
            juce::String m = modules[s];
            int lo = 21, hi = 108;
            if (m.contains ("@"))
            {
                const auto range = m.fromFirstOccurrenceOf ("@", false, false);
                lo = range.upToFirstOccurrenceOf ("-", false, false).getIntValue();
                hi = range.fromFirstOccurrenceOf ("-", false, false).getIntValue();
                m = m.upToFirstOccurrenceOf ("@", false, false);
            }
            juce::StringArray f;
            f.addTokens (m, ":", "");
            const auto kind = f[0].toLowerCase();
            const int engine = kind == "analog" ? rk::engineAnalog : (kind == "sfz" ? rk::engineSfz : rk::engineGm);
            if (s > 0)
                p.addModule (engine);
            setParam (p, rk::slotParamId (s, rk::pEngine), (float) engine);
            if (kind == "analog")
                p.selectPreset (s, jamrack::params::presetFromHostText (f[1]));
            else if (kind == "gm")
                setParam (p, rk::slotParamId (s, rk::pGmSound), (float) juce::jlimit (0, 127, f[1].getIntValue()));
            else if (kind == "gmkit")
                setParam (p, rk::slotParamId (s, rk::pGmSound), (float) (jamrack::gm::firstKitIndex() + juce::jlimit (0, 8, f[1].getIntValue())));
            else if (kind == "sfz")
                setParam (p, rk::slotParamId (s, rk::pSfzBank), (float) juce::jlimit (0, 2, f[1].getIntValue()));
            else
                return false;
            if (kind.startsWith ("gm"))
                setParam (p, rk::slotParamId (s, rk::pGmFont), f[2].equalsIgnoreCase ("ms") ? 1.0f : 0.0f);
            setParam (p, rk::slotParamId (s, rk::pLowKey), (float) juce::jlimit (21, 108, lo));
            setParam (p, rk::slotParamId (s, rk::pHighKey), (float) juce::jlimit (21, 108, hi));
            auto& sound = p.slotParam (s, engine == rk::engineAnalog ? rk::pPreset : engine == rk::engineSfz ? rk::pSfzBank : rk::pGmSound);
            description << (s > 0 ? " + " : "") << rk::engineChoices()[engine] << " " << sound.getCurrentValueAsText()
                        << (kind.startsWith ("gm") ? (f[2].equalsIgnoreCase ("ms") ? " (MuseScore)" : " (GeneralUser)") : "")
                        << " " << rk::noteName (lo) << "-" << rk::noteName (hi);
        }
        return true;
    }

   #if JUCE_LINUX
    /** A "VmRSS:" / "RssAnon:"... line of /proc/self/status, in bytes. */
    long long procStatusBytes (const char* key)
    {
        juce::StringArray lines;
        lines.addLines (juce::File ("/proc/self/status").loadFileAsString());
        for (const auto& l : lines)
            if (l.startsWith (key))
                return l.fromFirstOccurrenceOf (":", false, false).trim().getLargeIntValue() * 1024;
        return 0;
    }
   #endif

    long long privateBytes()
    {
       #if JUCE_WINDOWS
        PROCESS_MEMORY_COUNTERS_EX pmc {};
        GetProcessMemoryInfo (GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*) &pmc, sizeof (pmc));
        return (long long) pmc.PrivateUsage;
       #elif JUCE_LINUX
        return procStatusBytes ("RssAnon:");     // the process's own memory in use (not files)
       #elif JUCE_MAC
        task_vm_info_data_t info {};               // the footprint Activity Monitor shows as "Memory"
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS)
            return 0;
        return (long long) info.phys_footprint;
       #else
        return 0;
       #endif
    }

    long long workingSet()
    {
       #if JUCE_WINDOWS
        PROCESS_MEMORY_COUNTERS pmc {};
        GetProcessMemoryInfo (GetCurrentProcess(), &pmc, sizeof (pmc));
        return (long long) pmc.WorkingSetSize;
       #elif JUCE_LINUX
        return procStatusBytes ("VmRSS:");
       #elif JUCE_MAC
        mach_task_basic_info_data_t info {};
        mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
        if (task_info (mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t) &info, &count) != KERN_SUCCESS)
            return 0;
        return (long long) info.resident_size;
       #else
        return 0;
       #endif
    }

    //==============================================================================
    double budgetOf (int block, double rate) { return 1000.0 * block / rate; }

    int runRt (int argc, char** argv)
    {
        const auto wavPath = arg (argc, argv, "--wav");
        const bool poly = arg (argc, argv, "--mode", "mono").equalsIgnoreCase ("poly");
        const int block = arg (argc, argv, "--block", "128").getIntValue();
        const double rate = arg (argc, argv, "--rate", "48000").getDoubleValue();
        const auto spec = arg (argc, argv, "--rack", "gm:0");
        const int extraNotes = juce::jlimit (0, 24, arg (argc, argv, "--notes", "16").getIntValue());
        const auto outPath = arg (argc, argv, "--out");
        if (wavPath.isEmpty() || block <= 0 || rate <= 0)
        {
            std::fprintf (stderr, "usage: jamrack_check rt --wav take.wav [--mode mono|poly] [--block 128] [--rate 48000] "
                                  "[--rack SPEC] [--notes N] [--out report.json]\n");
            return 2;
        }

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (wavPath)));
        if (reader == nullptr) { std::fprintf (stderr, "cannot read %s\n", wavPath.toRawUTF8()); return 1; }
        const int fileLen = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> file (1, fileLen);
        reader->read (&file, 0, fileLen, 0, true, false);
        // the take at the rate of the run (Lagrange interpolation)
        const double ratio = reader->sampleRate / rate;
        const int total = (int) std::floor (fileLen / ratio);
        juce::AudioBuffer<float> wav (1, total);
        {
            juce::LagrangeInterpolator interp;
            interp.process (ratio, file.getReadPointer (0), wav.getWritePointer (0), total, fileLen, 0);
        }

        auto proc = std::make_unique<JamRackProcessor>();
        auto layout = proc->getBusesLayout();
        layout.inputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        layout.outputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        proc->setBusesLayout (layout);
        juce::String rackText;
        if (! applyRack (*proc, spec, rackText))
        {
            std::fprintf (stderr, "bad --rack %s\n", spec.toRawUTF8());
            return 2;
        }
        setParam (*proc, mid::mode, poly ? 1.0f : 0.0f);
        proc->setRateAndBufferSizeDetails (rate, block);
        proc->prepareToPlay (rate, block);
        const bool loaded = proc->waitForResources (60000);

        juce::AudioBuffer<float> buf (2, block);
        juce::MidiBuffer midi;
        midi.ensureSize (8192);
        const auto* midiStorage = midi.data.getRawDataPointer();   // a growth would move it

        // warm-up: the POLY state is built on a background thread and swapped in by the
        // first processBlock (as the probe's --warmup-ms)
        juce::Thread::sleep (2000);

        std::vector<double> blockMs;
        blockMs.reserve ((size_t) (total / block + 2000));
        long long news = 0, fluidAllocs = 0, midiGrowth = 0, blocks = 0, noteOnsOut = 0;
        double sumSq = 0.0;
        int maxVoices = 0;
        const int period = (int) (2.0 * rate), hold = (int) (1.5 * rate);
        const int tail = (int) (2.5 * rate);

        for (int start = 0; start < total + tail; start += block)
        {
            const int n = juce::jmin (block, total + tail - start);
            buf.setSize (2, n, false, false, true);
            for (int ch = 0; ch < 2; ++ch)
                for (int s = 0; s < n; ++s)
                    buf.setSample (ch, s, start + s < total ? wav.getSample (0, start + s) : 0.0f);
            midi.clear();
            if (extraNotes > 0)
                for (int s = 0; s < n; ++s)
                {
                    const int t = start + s;
                    if (t % period == (int) (0.25 * rate))
                        for (int k = 0; k < extraNotes; ++k)
                            midi.addEvent (juce::MidiMessage::noteOn (2, 40 + 3 * k, (juce::uint8) 100), s);
                    if (t % period == (int) (0.25 * rate) + hold)
                        for (int k = 0; k < extraNotes; ++k)
                            midi.addEvent (juce::MidiMessage::noteOff (2, 40 + 3 * k), s);
                }

            countedNews.store (0);
            const long fluidBefore = jamrack_fluid_alloc_count();
            counting = true;
            jamrack_fluid_watch_this_thread (1);
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            proc->processBlock (buf, midi);
            const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
            jamrack_fluid_watch_this_thread (0);
            counting = false;
            news += countedNews.load();
            fluidAllocs += jamrack_fluid_alloc_count() - fluidBefore;
            if (midi.data.getRawDataPointer() != midiStorage)
                ++midiGrowth;
            blockMs.push_back (ms);
            ++blocks;
            for (const auto meta : midi)
                if (meta.numBytes == 3 && (meta.data[0] & 0xF0) == 0x90 && meta.data[2] > 0 && (meta.data[0] & 0x0F) == 0)
                    ++noteOnsOut;
            for (int ch = 0; ch < 2; ++ch)
                for (int s = 0; s < n; ++s)
                    sumSq += (double) buf.getSample (ch, s) * buf.getSample (ch, s);
            maxVoices = juce::jmax (maxVoices, proc->synthMeters.voices.load());
        }
        proc->releaseResources();

        std::vector<double> sorted = blockMs;
        std::sort (sorted.begin(), sorted.end());
        double sum = 0.0;
        for (double v : blockMs) sum += v;
        const double mean = sum / (double) blocks;
        const double p99 = sorted[(size_t) std::floor (0.99 * (double) (sorted.size() - 1))];
        const double maxMs = sorted.back();
        const double budget = 1000.0 * block / rate;
        const double rms = std::sqrt (sumSq / (2.0 * (double) (total + tail)));
        // the five slowest blocks and where they fall (a first block, a load, the OS?)
        std::vector<size_t> order (blockMs.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::partial_sort (order.begin(), order.begin() + (long) std::min<size_t> (5, order.size()), order.end(),
                           [&blockMs] (size_t x, size_t y) { return blockMs[x] > blockMs[y]; });
        juce::String slowest;
        for (size_t k = 0; k < std::min<size_t> (5, order.size()); ++k)
            slowest << (k ? ", " : "") << "{ \"block\": " << (int) order[k] << ", \"ms\": " << blockMs[order[k]] << " }";
        int over = 0;
        for (double v : blockMs) over += v > budgetOf (block, rate) ? 1 : 0;

        juce::String report;
        report << "{\n \"wav\": \"" << wavPath.replace ("\\", "/") << "\",\n \"mode\": \"" << (poly ? "poly" : "mono")
               << "\",\n \"rack\": \"" << rackText.replace ("\"", "'") << "\",\n \"resourcesLoaded\": " << (loaded ? "true" : "false")
               << ",\n \"block\": " << block << ",\n \"sampleRate\": " << rate << ",\n \"extraNotesPerChord\": " << extraNotes
               << ",\n \"blocks\": " << (int) blocks << ",\n \"allocationsInProcessBlock\": " << (int) news
               << ",\n \"fluidSynthAllocationsInProcessBlock\": " << (int) fluidAllocs
               << ",\n \"midiBufferGrowths\": " << (int) midiGrowth << ",\n \"guitarNoteOnsOut\": " << (int) noteOnsOut
               << ",\n \"maxVoices\": " << maxVoices << ",\n \"meanBlockMs\": " << mean << ",\n \"p99BlockMs\": " << p99
               << ",\n \"maxBlockMs\": " << maxMs << ",\n \"blocksOverBudget\": " << over
               << ",\n \"slowestBlocks\": [ " << slowest << " ]" << ",\n \"budgetMs\": " << budget
               << ",\n \"meanPercentOfBudget\": " << 100.0 * mean / budget << ",\n \"p99PercentOfBudget\": " << 100.0 * p99 / budget
               << ",\n \"outputRms\": " << rms << "\n}\n";
        std::printf ("%s", report.toRawUTF8());
        if (outPath.isNotEmpty())
            juce::File (outPath).replaceWithText (report);
        return news == 0 && fluidAllocs == 0 && midiGrowth == 0 && loaded ? 0 : 1;
    }

    //==============================================================================
    int runState (int argc, char** argv)
    {
        const auto outPath = arg (argc, argv, "--out");
        if (outPath.isEmpty())
        {
            std::fprintf (stderr, "usage: jamrack_check state --rack SPEC [--mode mono|poly] [--level dB] [--param ID=PLAIN]... --out state.bin\n");
            return 2;
        }
        auto proc = std::make_unique<JamRackProcessor>();
        juce::String rackText;
        if (! applyRack (*proc, arg (argc, argv, "--rack", "gm:0"), rackText))
            return 2;
        setParam (*proc, mid::mode, arg (argc, argv, "--mode", "mono").equalsIgnoreCase ("poly") ? 1.0f : 0.0f);
        if (const auto level = arg (argc, argv, "--level"); level.isNotEmpty())
            setParam (*proc, jid::level, (float) level.getDoubleValue());
        for (const auto& kv : args (argc, argv, "--param"))
        {
            const auto id = kv.upToFirstOccurrenceOf ("=", false, false);
            if (proc->apvts.getParameter (id) == nullptr)
            {
                std::fprintf (stderr, "no parameter id %s\n", id.toRawUTF8());
                return 2;
            }
            setParam (*proc, id, (float) kv.fromFirstOccurrenceOf ("=", false, false).getDoubleValue());
        }
        juce::MemoryBlock state;
        proc->getStateInformation (state);
        if (args (argc, argv, "--format").contains ("probe") || juce::String (argv[argc - 1]) == "--probe")
        {
            // what a JUCE host (vst3_probe --load-state) stores for a VST3: the component's
            // state in base64 inside <VST3PluginState><IComponent>
            juce::XmlElement host ("VST3PluginState");
            host.createNewChildElement ("IComponent")->addTextElement (state.toBase64Encoding());
            juce::MemoryBlock wrapped;
            juce::AudioProcessor::copyXmlToBinary (host, wrapped);
            state = wrapped;
        }
        const juce::File out (outPath);
        out.deleteFile();
        if (! out.replaceWithData (state.getData(), state.getSize()))
            return 1;
        std::printf ("rack %s: %d modules, state %d bytes -> %s\n", rackText.toRawUTF8(), proc->getModuleCount(),
                     (int) state.getSize(), out.getFullPathName().toRawUTF8());
        return 0;
    }

    //==============================================================================
    int runMemory (int argc, char** argv)
    {
        const juce::File folder (arg (argc, argv, "--soundfonts", JamRackProcessor::defaultSoundFontFolder().getFullPathName()));
        const auto mb = [] (long long b) { return (double) b / (1024.0 * 1024.0); };
        const long long p0 = privateBytes(), w0 = workingSet();
        auto proc = std::make_unique<JamRackProcessor>();
        proc->setSoundFontFolder (folder, false);
        setParam (*proc, rk::slotParamId (0, rk::pEngine), rk::engineAnalog);
        proc->prepareToPlay (48000.0, 128);
        proc->waitForResources (60000);
        juce::Thread::sleep (300);
        const long long p1 = privateBytes(), w1 = workingSet();

        setParam (*proc, rk::slotParamId (0, rk::pEngine), rk::engineGm);
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        proc->waitForResources (60000);
        const auto t1 = juce::Time::getMillisecondCounterHiRes();
        juce::Thread::sleep (300);
        const long long p2 = privateBytes(), w2 = workingSet();
        const auto gu = proc->getGmHost().loadedFontBytes();

        proc->addModule (rk::engineGm);
        setParam (*proc, rk::slotParamId (1, rk::pGmFont), 1.0f);    // MuseScore General
        const auto t2 = juce::Time::getMillisecondCounterHiRes();
        proc->waitForResources (120000);
        const auto t3 = juce::Time::getMillisecondCounterHiRes();
        juce::Thread::sleep (300);
        // the previous synth (GeneralUser only) is retired once the audio thread adopts the new one
        {
            juce::AudioBuffer<float> b (2, 128);
            juce::MidiBuffer m;
            for (int i = 0; i < 20; ++i) { b.clear(); proc->processBlock (b, m); juce::Thread::sleep (20); }
        }
        juce::Thread::sleep (500);
        const long long p3 = privateBytes(), w3 = workingSet();
        const auto both = proc->getGmHost().loadedFontBytes();

        // two GM modules on the same fonts, a second plugin instance: the samples are shared
        auto second = std::make_unique<JamRackProcessor>();
        second->setSoundFontFolder (folder, false);
        setParam (*second, rk::slotParamId (0, rk::pGmFont), 1.0f);
        second->prepareToPlay (48000.0, 128);
        second->waitForResources (120000);
        juce::Thread::sleep (500);
        const long long p4 = privateBytes(), w4 = workingSet();

        std::printf ("{\n \"folder\": \"%s\",\n", folder.getFullPathName().replace ("\\", "/").toRawUTF8());
        std::printf (" \"baselineMB\": { \"private\": %.1f, \"workingSet\": %.1f },\n", mb (p0), mb (w0));
        std::printf (" \"oneInstanceNoGmMB\": { \"private\": %.1f, \"workingSet\": %.1f },\n", mb (p1), mb (w1));
        std::printf (" \"generalUserLoaded\": { \"private\": %.1f, \"workingSet\": %.1f, \"fileMB\": %.1f, \"loadMs\": %.0f },\n",
                     mb (p2), mb (w2), mb (gu), t1 - t0);
        std::printf (" \"bothLoaded\": { \"private\": %.1f, \"workingSet\": %.1f, \"filesMB\": %.1f, \"loadMs\": %.0f },\n",
                     mb (p3), mb (w3), mb (both), t3 - t2);
        std::printf (" \"secondInstanceSameFonts\": { \"private\": %.1f, \"workingSet\": %.1f, \"addedPrivateMB\": %.1f }\n}\n",
                     mb (p4), mb (w4), mb (p4 - p3));
        return 0;
    }

    //==============================================================================
    bool savePng (const juce::Image& image, const juce::File& file)
    {
        file.deleteFile();
        juce::FileOutputStream out (file);
        juce::PNGImageFormat png;
        return out.openedOk() && png.writeImageToStream (image, out);
    }

    int runSnapshot (const juce::File& dir)
    {
        if (! dir.createDirectory())
            return 1;
        int failures = 0;
        struct State { const char* name; const char* rack; float mode, sound, bypass; };
        for (const auto& st : { State { "one-module", "gm:0", 0, 1, 0 },
                                State { "rack-poly", "analog:supersaw@21-59,gm:48,sfz:2@60-108,gmkit:0", 1, 1, 0 },
                                State { "sound-off", "analog:init", 0, 0, 0 },
                                State { "bypass", "gm:0,sfz:0", 0, 1, 1 } })
        {
            auto proc = std::make_unique<JamRackProcessor>();
            juce::String text;
            applyRack (*proc, st.rack, text);
            proc->prepareToPlay (48000.0, 128);
            proc->waitForResources (30000);
            {
                juce::AudioBuffer<float> buf (2, 128);
                juce::MidiBuffer midi;
                for (int i = 0; i < 8; ++i) { buf.clear(); midi.clear(); proc->processBlock (buf, midi); }
            }
            setParam (*proc, mid::mode, st.mode);
            setParam (*proc, jid::sound, st.sound);
            setParam (*proc, mid::bypass, st.bypass);
            auto& m = proc->guitar.meters;
            m.db.store (-14.0f);
            m.midiF.store (st.mode > 0.5f ? std::numeric_limits<float>::quiet_NaN() : 64.12f);
            m.latMs.store (11.0f);
            m.notesSent.store (42);
            m.voices.store (3);
            m.hopMs.store (0.24f);
            proc->synthMeters.voices.store (st.sound > 0.5f ? 4 : 0);
            proc->synthMeters.peakDb.store (st.sound > 0.5f ? -9.0f : -200.0f);
            std::unique_ptr<juce::AudioProcessorEditor> editor (proc->createEditorAndMakeActive());
            auto* e = dynamic_cast<JamRackEditor*> (editor.get());
            if (e != nullptr)
            {
                e->setSize (JamRackEditor::baseWidth + JamRackEditor::scrollbarWidth, e->contentHeight() + 2);
                e->refresh (true);
            }
            for (const float scale : { 1.0f, 1.5f })
            {
                const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, scale);
                const auto file = dir.getChildFile (juce::String (st.name) + "@" + juce::String (scale, 1) + "x.png");
                const bool ok = savePng (image, file);
                failures += ok ? 0 : 1;
                std::printf ("%s %s  %d x %d  (%s)\n", ok ? "wrote" : "FAILED", file.getFullPathName().toRawUTF8(),
                             image.getWidth(), image.getHeight(), text.toRawUTF8());
            }
            proc->editorBeingDeleted (editor.get());
            editor = nullptr;
        }
        return failures == 0 ? 0 : 1;
    }

    //==============================================================================
    // 0.3.1 / 0.3.2: the windows at many sizes and scale factors (jamrack_check layout:
    // the plugin editor; jamrack_app_check layout: the app's content, RACK and LOOPER tabs)
    struct LayoutCase { juce::String name; int w, h; float dpi = 1.0f; };   // dpi: the display's scale (Windows at 125 % = 1.25)

    std::vector<LayoutCase> layoutCases (int minW, int minH)
    {
        return {
            { "minimum", minW, minH },
            { "1093x614", 1093, 614, 1.25f },   // a 1366 x 768 laptop at 125 %: the whole screen
            { "laptop-max", 1093, 552, 1.25f }, // the same, maximised (taskbar and title bar off)
            { "1280x720", 1280, 720 },
            { "1366x768", 1366, 768 },
            { "1536x864", 1536, 864, 1.25f },   // a 1920 x 1080 laptop at 125 %: the whole screen
            { "1536-max", 1536, 786, 1.25f },   // the same, maximised (the owner's PC, 0.5.1)
            { "1920x1080", 1920, 1080 },
            { "1920-max", 1920, 1009 },         // 1920 x 1080 at 100 %, maximised
            { "2560x1440", 2560, 1440 },
            { "3840x2160", 3840, 2160 },
            { "4k-max", 3840, 2089 },           // 3840 x 2160 at 100 %, maximised
            { "1100x900", 1100, 900 },
            { "1900x650", 1900, 650 },
            { "1000x620", 1000, 620 },
            { "700x1000", 700, 1000 },
        };
    }

    const float layoutScales[] = { 1.0f, 1.25f, 1.5f, 2.0f };

    struct LayoutLog
    {
        juce::StringArray json;
        int checked = 0, failed = 0, pngs = 0, pngFailed = 0;

        void add (const juce::String& view, const LayoutCase& c, const JamRackEditor& e, const jamrack::uicheck::Report& rep,
                  const juce::String& extra = {})
        {
            ++checked;
            failed += rep.ok() ? 0 : 1;
            const auto& a = e.getArrangement();
            juce::String problems;
            for (const auto& p : rep.problems)
                problems << (problems.isEmpty() ? "" : ", ") << juce::JSON::toString (p);
            json.add ("  { \"view\": \"" + view + "\", \"size\": \"" + c.name + "\", \"w\": " + juce::String (c.w) + ", \"h\": "
                      + juce::String (c.h) + ", \"columns\": " + juce::String (a.columns) + ", \"scale\": " + juce::String (a.scale, 3)
                      + ", \"visible\": " + juce::String (a.visible, 3) + ", \"components\": " + juce::String (rep.components)
                      + ", \"interactive\": " + juce::String (rep.interactive) + ", \"texts\": " + juce::String (rep.texts)
                      + extra + ", \"problems\": [" + problems + "] }");
            std::printf ("%-7s %-11s %4d x %-4d  %d col  %3.0f %%  shows %3.0f %%  %4d components, %3d interactive, %3d texts: %s\n",
                         view.toRawUTF8(), c.name.toRawUTF8(), c.w, c.h, a.columns, a.scale * 100.0f, a.visible * 100.0f,
                         rep.components, rep.interactive, rep.texts, rep.ok() ? "OK" : (juce::String (rep.problems.size()) + " PROBLEM(S)").toRawUTF8());
            for (int i = 0; i < juce::jmin (12, rep.problems.size()); ++i)
                std::printf ("        %s\n", rep.problems[i].toRawUTF8());
        }

        void png (juce::Component& c, const juce::File& dir, const juce::String& name, bool all)
        {
            for (const float scale : layoutScales)
            {
                if (! all && scale != 1.0f)
                    continue;
                const auto image = c.createComponentSnapshot (c.getLocalBounds(), true, scale);
                const auto file = dir.getChildFile (name + "@" + juce::String (scale, 2) + "x.png");
                const bool ok = image.isValid() && savePng (image, file);
                ++pngs;
                pngFailed += ok ? 0 : 1;
            }
        }

        int finish (const juce::File& dir)
        {
            dir.getChildFile ("layout-report.json").replaceWithText ("[\n" + json.joinIntoString (",\n") + "\n]\n");
            std::printf ("layout: %d views checked, %d with problems; %d PNGs written (%d failed) in %s\n", checked, failed, pngs,
                         pngFailed, dir.getFullPathName().toRawUTF8());
            return failed == 0 && pngFailed == 0 ? 0 : 1;
        }
    };

    /** The plugin editor (JamRack FX / Inst: the same editor) with four modules in POLY. */
    int runPluginLayout (const juce::File& dir, bool allScales)
    {
        if (! dir.createDirectory())
            return 1;
        auto proc = std::make_unique<JamRackProcessor>();
        juce::String text;
        applyRack (*proc, "analog:supersaw@21-59,gm:48,sfz:2@60-108,gmkit:0", text);
        proc->prepareToPlay (48000.0, 128);
        proc->waitForResources (30000);
        {
            juce::AudioBuffer<float> buf (2, 128);
            juce::MidiBuffer midi;
            for (int i = 0; i < 8; ++i) { buf.clear(); midi.clear(); proc->processBlock (buf, midi); }
        }
        setParam (*proc, mid::mode, 1.0f);
        auto& m = proc->guitar.meters;
        m.db.store (-14.0f);
        m.latMs.store (11.0f);
        m.notesSent.store (42);
        m.voices.store (3);
        proc->synthMeters.voices.store (4);
        proc->synthMeters.peakDb.store (-9.0f);
        std::unique_ptr<juce::AudioProcessorEditor> editor (proc->createEditorAndMakeActive());
        auto* e = dynamic_cast<JamRackEditor*> (editor.get());
        if (e == nullptr)
            return 1;
        LayoutLog log;
        for (const auto& c : layoutCases (JamRackEditor::minWidth, JamRackEditor::minHeight))
        {
            e->setDisplayScaleOverride (c.dpi);
            e->setSize (c.w, c.h);
            for (int i = 0; i < 3; ++i)
                e->refresh (true);
            log.add ("plugin", c, *e, jamrack::uicheck::check (*e));
            log.png (*e, dir, "plugin-" + c.name, allScales);
        }
        // the size is kept in the state: a new instance opens at the last size
        e->setSize (1234, 777);
        juce::MemoryBlock state;
        proc->getStateInformation (state);
        proc->editorBeingDeleted (editor.get());
        editor = nullptr;
        auto other = std::make_unique<JamRackProcessor>();
        other->setStateInformation (state.getData(), (int) state.getSize());
        std::unique_ptr<juce::AudioProcessorEditor> again (other->createEditorAndMakeActive());
        const bool kept = again != nullptr && again->getWidth() == 1234 && again->getHeight() == 777;
        std::printf ("plugin: size kept in the state: %s (%d x %d)\n", kept ? "OK" : "FAILED", again != nullptr ? again->getWidth() : 0,
                     again != nullptr ? again->getHeight() : 0);
        if (again != nullptr)
            other->editorBeingDeleted (again.get());
        again = nullptr;
        const int r = log.finish (dir);
        return kept ? r : 1;
    }
}

#if JAMRACK_WITH_LOOPER
//==============================================================================
// The app's looper, checked without a window or an audio device (jamrack_app_check only)
namespace
{
    namespace lp = jamrack::looper;
    namespace lpp = jamrack::looper::params;
    using Cmd = lp::Looper::Cmd;

    /** A take, mono, at `rate` (Lagrange), or an empty buffer. */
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

    /** The app's processor driven block by block, as the app's audio callback would. */
    struct Session
    {
        std::unique_ptr<JamRackProcessor> proc = std::make_unique<JamRackProcessor>();
        double rate = 48000.0;
        int block = 128;
        juce::AudioBuffer<float> buf;
        juce::MidiBuffer midi;
        const juce::AudioBuffer<float>* take = nullptr;     // the guitar (null: silence)
        long long takePos = 0;
        long long frames = 0;
        bool timing = false;
        std::vector<double> blockMs;
        long long news = 0, fluidAllocs = 0, midiGrowth = 0, blocks = 0;
        const juce::uint8* midiStorage = nullptr;
        std::vector<float>* capL = nullptr;                  // output capture (optional)
        std::vector<float>* capR = nullptr;
        std::function<void()> beforeBlock, afterBlock;
        int maxVoices = 0;

        int latencyIn = 0, latencyOut = 0;

        Session (double r, int b, int latIn, int latOut) : rate (r), block (b), buf (2, b), latencyIn (latIn), latencyOut (latOut)
        {
            auto layout = proc->getBusesLayout();
            layout.inputBuses.getReference (0) = juce::AudioChannelSet::stereo();
            layout.outputBuses.getReference (0) = juce::AudioChannelSet::stereo();
            proc->setBusesLayout (layout);
            proc->setDeviceLatency (latIn, latOut);
            midi.ensureSize (8192);
            midiStorage = midi.data.getRawDataPointer();
        }

        void set (const juce::String& id, float plain)
        {
            auto* p = proc->apvts.getParameter (id);
            if (p == nullptr)
            {
                std::fprintf (stderr, "no parameter %s\n", id.toRawUTF8());
                return;
            }
            p->setValueNotifyingHost (p->convertTo0to1 (plain));
        }

        bool prepare()
        {
            proc->setRateAndBufferSizeDetails (rate, block);
            proc->prepareToPlay (rate, block);
            proc->setDeviceLatency (latencyIn, latencyOut);   // + the processor's own (the safety limiter's)
            const bool ok = proc->waitForResources (60000);
            juce::Thread::sleep (2500);              // the POLY state, built on its thread
            runFrames ((long long) (0.3 * rate));     // ...installed by the first blocks
            return ok && proc->guitar.meters.polyReady.load();
        }

        lp::Looper& looper() { return proc->getLooper(); }
        const lp::BarCore& core() { return *looper().getCore(); }
        void post (Cmd c, int track = -1, long long value = 0) { looper().post (c, track, value); }

        void runBlock()
        {
            buf.clear();
            if (take != nullptr && take->getNumSamples() > 0)
                for (int i = 0; i < block; ++i)
                {
                    const float v = take->getSample (0, (int) (takePos++ % take->getNumSamples()));
                    buf.setSample (0, i, v);
                    buf.setSample (1, i, v);
                }
            midi.clear();
            if (beforeBlock)
                beforeBlock();
            countedNews.store (0);
            const long fluidBefore = jamrack_fluid_alloc_count();
            counting = true;
            jamrack_fluid_watch_this_thread (1);
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            proc->processBlock (buf, midi);
            const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
            jamrack_fluid_watch_this_thread (0);
            counting = false;
            news += countedNews.load();
            fluidAllocs += jamrack_fluid_alloc_count() - fluidBefore;
            if (midi.data.getRawDataPointer() != midiStorage)
                ++midiGrowth;
            if (timing)
            {
                blockMs.push_back (ms);
                maxVoices = juce::jmax (maxVoices, proc->synthMeters.voices.load());
            }
            ++blocks;
            if (capL != nullptr)
            {
                capL->insert (capL->end(), buf.getReadPointer (0), buf.getReadPointer (0) + block);
                capR->insert (capR->end(), buf.getReadPointer (1), buf.getReadPointer (1) + block);
            }
            if (afterBlock)
                afterBlock();
            proc->looperIdle();                     // the app's 30 Hz timer, every block here
            frames += block;
        }

        void runFrames (long long n)
        {
            for (long long done = 0; done < n; done += block)
                runBlock();
        }
        void runSeconds (double s) { runFrames ((long long) std::llround (s * rate)); }
        void runBlocks (int n) { for (int i = 0; i < n; ++i) runBlock(); }

        std::vector<float> snapshot (int track, int ch)
        {
            const auto& t = core().track (track);
            const float* p = ch == 0 ? t.L : t.R;
            if (p == nullptr)
                return {};
            return std::vector<float> (p, p + core().length);
        }
    };

    double rmsOf (const std::vector<float>& l, const std::vector<float>& r, size_t from, size_t n)
    {
        double s = 0.0;
        for (size_t i = from; i < from + n && i < l.size(); ++i)
            s += (double) l[i] * l[i] + (double) r[i] * r[i];
        return n > 0 ? std::sqrt (s / (2.0 * (double) n)) : 0.0;
    }

    double db (double v) { return v > 0.0 ? 20.0 * std::log10 (v) : -400.0; }

    juce::String jsonBool (bool b) { return b ? "true" : "false"; }

    int checkFailures = 0;
    juce::StringArray checkReport;

    void verdict (bool ok, const juce::String& what)
    {
        if (! ok)
            ++checkFailures;
        std::printf ("%s  %s\n", ok ? "ok  " : "FAIL", what.toRawUTF8());
        checkReport.add ("  { \"ok\": " + jsonBool (ok) + ", \"check\": \"" + what.replace ("\"", "'") + "\" }");
    }

    //==============================================================================
    // 0.4.0: the DAW-like looper's session

    /** Click onsets in an output block: the first non-zero sample after 96 quiet ones. */
    struct OnsetFinder
    {
        int quiet = 1000;
        std::vector<long long> onsets;
        void scan (const float* x, int n, long long at)
        {
            for (int i = 0; i < n; ++i)
            {
                if (x[i] != 0.0f)
                {
                    if (quiet >= 96)
                        onsets.push_back (at + i);
                    quiet = 0;
                }
                else
                {
                    ++quiet;
                }
            }
        }
    };

    /**
     * A take of LENGTH bars at one tempo and meter, the device latency 192 in / 320 out (and the
     * safety limiter's look-ahead): the player hits on every click he HEARS (the output's
     * onsets, delayed by the output and input latencies) into an AUDIO IN track. The loop must
     * be bars x beats x the beat long, the take must start on bar 1 after the count-in, and
     * every hit must land on its beat of the loop, to the sample.
     */
    void checkTimeline (double bpm, int beats, int bars, double rate, int block)
    {
        Session s (rate, block, 192, 320);
        s.set (rk::master::tempo, (float) bpm);
        s.set (lpp::id::metBeats, (float) beats);
        s.set (lpp::id::bars, (float) bars);
        s.set (lpp::id::countIn, 1.0f);
        s.set (lpp::id::metMode, (float) lpp::metRecPlay);
        s.set (lpp::id::metVol, 1.0f);
        s.set (lpp::id::monitor, 0.0f);                       // the hits stay out of the output...
        s.set (lpp::trackParamId (5, lpp::tVol), 0.0f);       // ...and so does the take played back
        s.prepare();
        const auto tl = lp::Looper::timelineFor (bpm, beats, bars, rate);
        const juce::String what = juce::String (bpm) + " BPM, " + juce::String (bars) + " bars of " + juce::String (beats) + ": ";
        verdict (s.core().length == tl.length && s.core().bar == tl.bar,
                 what + "the loop is " + juce::String (tl.length) + " frames (" + juce::String (tl.seconds, 3) + " s)");
        const long long delay = 192 + 320;                  // heard, then played back into the input
        OnsetFinder finder;
        std::vector<long long> hits;
        std::vector<float> out;
        s.capL = &out;
        std::vector<float> outR;
        s.capR = &outR;
        s.take = nullptr;
        s.beforeBlock = [&]
        {
            for (int i = 0; i < s.block; ++i)
                if (std::binary_search (hits.begin(), hits.end(), s.frames + i))
                {
                    s.buf.setSample (0, i, 1.0f);
                    s.buf.setSample (1, i, 1.0f);
                }
        };
        s.afterBlock = [&]
        {
            const size_t n0 = finder.onsets.size();
            finder.scan (out.data() + out.size() - (size_t) s.block, s.block, s.frames);
            for (size_t k = n0; k < finder.onsets.size(); ++k)
                hits.push_back (finder.onsets[k] - 1 + delay);
        };
        s.post (Cmd::rec, 5);                                // AUDIO IN: count-in, then the take
        const long long limit = (long long) (tl.length + 3 * tl.bar + delay + 4 * rate);
        long long ran = 0;
        while (ran < limit && ! (s.core().track (5).mode == lp::Mode::play))
        {
            s.runBlock();
            ran += s.block;
        }
        s.beforeBlock = nullptr;
        s.afterBlock = nullptr;
        s.capL = s.capR = nullptr;
        const auto& t = s.core().track (5);
        int onBeat = 0, off = 0;
        juce::String offAt;
        for (long long i = 0; i < tl.length && t.L != nullptr; ++i)
            if (t.L[i] != 0.0f)
            {
                (i % tl.beat == 0 ? onBeat : off)++;
                if (i % tl.beat != 0 && offAt.length() < 80)
                    offAt << " " << i << " (" << t.L[i] << ")";
            }
        if (off > 0)
            std::printf ("      off the beat:%s\n", offAt.toRawUTF8());
        verdict (t.mode == lp::Mode::play && onBeat == bars * beats && off == 0,
                 what + "every hit on its beat of the loop: " + juce::String (onBeat) + " of " + juce::String (bars * beats)
                     + ", " + juce::String (off) + " elsewhere (0 sample error)");
        // the count-in: one bar of clicks, then the transport on bar 1 (beat 1 = frame 0)
        int countInClicks = 0;
        for (auto o : finder.onsets)
            countInClicks += o < finder.onsets.front() + tl.bar - tl.beat / 2 ? 1 : 0;
        verdict (countInClicks == beats, what + "a count-in of one bar (" + juce::String (countInClicks) + " clicks)");
        std::printf ("      %s%lld-frame loop, %d hits on their beat, %zu clicks heard\n", what.toRawUTF8(), tl.length, onBeat, finder.onsets.size());
    }

    /** Reads what the arrange view reads, 60 times a second (the window's side). */
    class ArrangeReader final : public juce::Thread
    {
    public:
        explicit ArrangeReader (lp::Looper& l) : juce::Thread ("arrange reader"), looper (l) {}
        void run() override
        {
            while (! threadShouldExit())
            {
                long long sum = 0;
                for (int k = 0; k < lp::numTracks; ++k)
                {
                    const auto& lane = looper.lane (k);
                    const int n = lane.count.load (std::memory_order_acquire);
                    for (int i = 0; i < n; ++i)
                        sum += (long long) lane.entries[i].word.load (std::memory_order_relaxed) + lane.entries[i].length.load (std::memory_order_relaxed);
                    const int bins = looper.overviewBins();
                    for (int b = 0; b < bins; ++b)
                    {
                        float lo, hi;
                        looper.readOverview (k, b, lo, hi);
                        sum += (long long) (hi * 100.0f);
                    }
                    long long ps, pw;
                    bool active;
                    looper.passProgress (k, ps, pw, active);
                    sum += pw;
                }
                reads += 1;
                checksum += sum;
                wait (16);
            }
        }
        std::atomic<long long> reads { 0 }, checksum { 0 };
    private:
        lp::Looper& looper;
    };

    struct Main
    {
        std::vector<float> loops[4][2];
        long long length = 0;
        int notes[4] = {};
    };

    std::vector<float> copyOf (const float* p, long long n) { return p != nullptr ? std::vector<float> (p, p + n) : std::vector<float>(); }

    /** Runs until track k's pass is over (PLAY), at most `seconds`. */
    void runUntilPlay (Session& s, int k, double seconds)
    {
        for (long long n = 0; n < (long long) (seconds * s.rate) && s.core().track (k).mode != lp::Mode::play; n += s.block)
            s.runBlock();
    }

    /**
     * The scripted session at 100 BPM, 4 bars, count-in: bass (track 1, SFZ, MONO, the comp take),
     * pad (track 2, GM strings, POLY; an overdub, UNDO and redo bit-exact), the guitar's own audio
     * (track 6, AUDIO IN), lead (track 3, ANALOG, MONO, the solo take); then jumps of the play head
     * while playing, and the cost of a block with the arrange view's data read alongside.
     */
    bool runMain (Main& m, int metMode, const juce::AudioBuffer<float>& comp, const juce::AudioBuffer<float>& solo,
                  double rate, int block, bool fullChecks, juce::String& cpuJson, const juce::File& wavOut)
    {
        Session s (rate, block, 192, 320);
        s.set (rk::master::tempo, 100.0f);
        s.set (lpp::id::bars, 4.0f);
        s.set (lpp::id::countIn, 1.0f);
        s.set (lpp::id::metBeats, 4.0f);
        s.set (lpp::id::metMode, (float) metMode);
        s.set (midpluck::params::id::mode, 0.0f);   // MONO
        s.set (lpp::trackParamId (0, lpp::tVol), 0.45f);
        s.set (lpp::trackParamId (1, lpp::tVol), 1.0f);
        s.set (lpp::trackParamId (2, lpp::tVol), 0.9f);
        s.set (lpp::trackParamId (5, lpp::tVol), 0.7f);
        s.set (lpp::id::monitor, 0.0f);
        s.set (jid::level, 6.0f);
        const bool ready = s.prepare();
        if (fullChecks)
            verdict (ready, "resources loaded, POLY ready");
        if (wavOut != juce::File())
        {
            juce::String error;
            if (! s.looper().recorder.start (wavOut, error))
                std::printf ("cannot record the session: %s\n", error.toRawUTF8());
        }
        const long long beat = lp::Metronome::beatFrames (100.0, rate), bar = 4 * beat, cycle = 4 * bar;
        s.take = &comp;
        s.takePos = 0;

        // 1. bass: count-in, then 4 bars from bar 1, then PLAY
        s.post (Cmd::rec, 0);
        runUntilPlay (s, 0, 30.0);
        if (fullChecks)
            verdict (s.core().length == cycle && s.core().track (0).mode == lp::Mode::play,
                     "track 1 (bass): count-in, a take of 4 bars (" + juce::String (s.core().length) + " frames), then PLAY");
        // 2. pad: POLY, the take waits for the next bar line
        s.set (midpluck::params::id::mode, 1.0f);
        s.runSeconds (0.5);
        s.post (Cmd::rec, 1);
        s.runBlocks (2);
        const bool waited = s.core().track (1).pass == lp::BarCore::Pass::waiting;
        runUntilPlay (s, 1, 30.0);
        if (fullChecks)
            verdict (waited && s.core().track (1).mode == lp::Mode::play && s.core().published[1].passWritten.load() == cycle,
                     "track 2 (pad): waited for the next bar line, recorded 4 bars, then PLAY");
        // an overdub on the pad, then UNDO / redo
        const auto before = copyOf (s.core().track (1).L, cycle);
        s.post (Cmd::rec, 1);
        for (int i = 0; i < 4000 && s.core().track (1).pass != lp::BarCore::Pass::writing; ++i)
            s.runBlock();
        s.runSeconds (3.0);
        s.post (Cmd::rec, 1);                    // ends at the next bar line
        runUntilPlay (s, 1, 20.0);
        s.runSeconds (0.5);                      // the undo layer completes
        const auto after = copyOf (s.core().track (1).L, cycle);
        s.post (Cmd::undo, 1);
        s.runBlocks (2);
        const bool undoExact = copyOf (s.core().track (1).L, cycle) == before && before != after;
        s.post (Cmd::undo, 1);
        s.runBlocks (2);
        const bool redoExact = copyOf (s.core().track (1).L, cycle) == after;
        if (fullChecks)
        {
            verdict (undoExact, "UNDO restores the pad before the overdub, bit-exact (" + juce::String (cycle) + " frames x 2)");
            verdict (redoExact, "UNDO again (redo) restores the overdub, bit-exact");
        }
        // 3. the guitar's own audio on track 6 (MONO again for the lead after)
        s.post (Cmd::rec, 5);
        runUntilPlay (s, 5, 30.0);
        // 4. lead: ANALOG, MONO, the solo take
        s.set (midpluck::params::id::mode, 0.0f);
        s.take = &solo;
        s.takePos = 0;
        s.runSeconds (0.3);
        s.post (Cmd::rec, 2);
        runUntilPlay (s, 2, 30.0);
        s.post (Cmd::arm, -1);
        s.take = nullptr;
        if (fullChecks)
        {
            const auto& lo = s.looper();
            for (int k : { 0, 1, 2 })
                m.notes[k] = lo.lane (k).count.load();
            verdict (s.core().track (5).has && m.notes[0] > 10 && m.notes[1] > 5 && m.notes[2] > 10,
                     "four loops: bass " + juce::String (m.notes[0]) + " notes, pad " + juce::String (m.notes[1]) + " notes, guitar audio, lead "
                         + juce::String (m.notes[2]) + " notes");
        }

        // 5. jumps of the play head while playing: every track at the new place, the click re-phased
        int aligned = 0, jumps = 0, clickOk = 0;
        for (const long long to : { 2 * bar, 3 * bar + 2 * beat, beat, 0LL, 3 * bar })
        {
            s.runSeconds (0.7);
            s.post (Cmd::locate, -1, to);
            s.runBlock();                        // the jump happens at this block's start
            const int xf = (int) std::lround (lp::BarCore::crossfadeSeconds * rate);
            s.runFrames (((xf / s.block) + 1) * s.block);
            ++jumps;
            const long long pos = s.core().pos;
            bool ok = true;
            for (int k : { 0, 1, 2, 5 })
            {
                const auto& t = s.core().track (k);
                const float* o = s.looper().lastTrackOutput (k, 0);
                for (int i = 0; i < s.block && ok; ++i)
                {
                    const long long q = ((pos - s.block + i) % cycle + cycle) % cycle;
                    ok = t.L[q] == o[i];
                }
            }
            aligned += ok ? 1 : 0;
            clickOk += (s.looper().getMetronome().clock % bar) == (s.core().pos % bar) ? 1 : 0;
        }
        if (fullChecks)
        {
            verdict (aligned == jumps, "5 jumps of the play head while playing: the four tracks at the new position, to the sample ("
                                           + juce::String (aligned) + " / " + juce::String (jumps) + ")");
            verdict (clickOk == jumps, "...and the click re-phased on the new position each time");
        }

        // 6. the cost of a block: 4 loops, POLY live on the RACK, the arrange view's data read alongside
        if (fullChecks)
        {
            s.set (midpluck::params::id::mode, 1.0f);
            s.take = &comp;
            ArrangeReader reader (s.looper());
            reader.startThread();
            s.timing = true;
            s.runSeconds (15.0);
            s.timing = false;
            reader.stopThread (2000);
            auto ms = s.blockMs;
            std::sort (ms.begin(), ms.end());
            const double budget = 1000.0 * block / rate;
            double mean = 0.0;
            for (double v : ms)
                mean += v;
            mean /= (double) std::max<size_t> (1, ms.size());
            const double p99 = ms.empty() ? 0.0 : ms[(size_t) (0.99 * (double) (ms.size() - 1))];
            const double mx = ms.empty() ? 0.0 : ms.back();
            const int over = (int) std::count_if (ms.begin(), ms.end(), [budget] (double v) { return v > budget; });
            std::printf ("      cost: %zu blocks of %d at %.0f Hz: mean %.3f ms, p99 %.3f ms, max %.3f ms, budget %.3f ms (p99 %.0f %%), "
                         "%d over budget; the arrange view's data read %lld times meanwhile\n",
                         ms.size(), block, rate, mean, p99, mx, budget, 100.0 * p99 / budget, over, reader.reads.load());
            cpuJson << "{ \"blocks\": " << (int) ms.size() << ", \"meanMs\": " << mean << ", \"p99Ms\": " << p99 << ", \"maxMs\": " << mx
                    << ", \"budgetMs\": " << budget << ", \"overBudget\": " << over << ", \"arrangeReads\": " << reader.reads.load() << " }";
            verdict (reader.reads.load() > 100 && p99 < budget, "4 loops + POLY live + the arrange view's data read: p99 "
                                                                    + juce::String (p99, 3) + " ms of " + juce::String (budget, 2) + " ms");
            verdict (s.news == 0 && s.fluidAllocs == 0 && s.midiGrowth == 0,
                     juce::String (s.blocks) + " processBlock calls with 5 jumps of the play head, 4 takes, an overdub, UNDO / redo: "
                         + "0 allocations (operator new " + juce::String (s.news) + ", FluidSynth " + juce::String (s.fluidAllocs)
                         + ", MIDI buffer growths " + juce::String (s.midiGrowth) + ")");
        }
        if (wavOut != juce::File())
        {
            const auto dropped = s.looper().recorder.droppedFrames();
            s.looper().recorder.stop();
            if (fullChecks)
                verdict (dropped == 0, "the WAV recorder kept up (" + juce::String ((int) dropped) + " frames dropped)");
        }
        m.length = s.core().length;
        for (int i = 0; i < 4; ++i)
        {
            const int k = i == 3 ? 5 : i;
            for (int ch = 0; ch < 2; ++ch)
                m.loops[i][ch] = s.snapshot (k, ch);
        }
        // 7. (0.6.0, after the loops were kept for the comparison) NOTES tracks with the device's latency: the lead becomes its notes, a REC QUANTIZE
        //    take of the guitar (POLY) on the empty track 4, a second take merged into it; the notes on
        //    the grid, nothing allocated on the audio thread, the cost of a block
        if (fullChecks)
        {
            auto& lo = s.looper();
            const auto waitStaged = [&] (int before)
            {
                for (int i = 0; i < 2000 && lo.notesStaged() == before; ++i)
                {
                    juce::Thread::sleep (1);          // the worker's turn
                    s.runBlock();
                }
                s.runBlock();                         // adopted at this block's start
                return lo.notesStaged() > before;
            };
            const auto takeOn = [&] (int k)
            {
                s.post (Cmd::rec, k);
                for (long long n = 0; n < (long long) (30.0 * rate) && s.core().track (k).pass != lp::BarCore::Pass::writing; n += s.block)
                    s.runBlock();
                const bool wrote = s.core().track (k).pass == lp::BarCore::Pass::writing;
                for (long long n = 0; n < (long long) (30.0 * rate) && s.core().track (k).pass != lp::BarCore::Pass::none; n += s.block)
                    s.runBlock();
                return wrote;
            };
            const auto lead = lo.notesOf (2);
            const bool stagedLead = lo.setTrackNotes (2, lead);
            s.runBlock();
            verdict (stagedLead && lo.meters.tracks[2].notes.load() && ! s.core().track (2).has && lo.notesOf (2).size() == lead.size(),
                     "NOTES: the lead (track 3) now plays its " + juce::String ((int) lead.size()) + " notes, its recorded sound dropped");
            lo.noteSettings.recQuantize.store (lp::noteedit::grid16);
            s.take = &comp;
            s.takePos = 0;
            s.post (Cmd::arm, 3);
            s.runBlock();
            int stagedBefore = lo.notesStaged();
            const bool wrote = takeOn (3);
            const bool merged = waitStaged (stagedBefore);
            const auto first = lo.notesOf (3);
            const long long grid = beat / 4;
            int offGrid = 0;
            for (const auto& n : first)
                offGrid += n.start % grid != 0 ? 1 : 0;
            verdict (wrote && merged && first.size() > 5 && offGrid == 0 && lo.meters.tracks[3].notes.load() && ! s.core().track (3).has,
                     "REC QUANTIZE 1/16: the guitar's take on track 4 is " + juce::String ((int) first.size()) + " notes, every start on a 1/16 line ("
                         + juce::String (offGrid) + " off)");
            stagedBefore = lo.notesStaged();
            const bool wrote2 = takeOn (3);
            const bool merged2 = waitStaged (stagedBefore);
            const auto second = lo.notesOf (3);
            offGrid = 0;
            bool sorted = true;
            for (size_t i = 0; i < second.size(); ++i)
            {
                offGrid += second[i].start % grid != 0 ? 1 : 0;
                sorted = sorted && (i == 0 || second[i].start >= second[i - 1].start);
            }
            verdict (wrote2 && merged2 && second.size() >= first.size() && offGrid == 0 && sorted,
                     "a second take on the NOTES track: merged (" + juce::String ((int) first.size()) + " -> " + juce::String ((int) second.size())
                         + " notes), on the grid, sorted");
            s.post (Cmd::arm, -1);
            s.blockMs.clear();
            s.timing = true;
            s.runSeconds (12.0);
            s.timing = false;
            auto ms = s.blockMs;
            std::sort (ms.begin(), ms.end());
            const double budget = 1000.0 * block / rate;
            const double p99 = ms.empty() ? 0.0 : ms[(size_t) (0.99 * (double) (ms.size() - 1))];
            verdict (p99 < budget, "two NOTES tracks played by their instruments + two loops + POLY live: p99 " + juce::String (p99, 3) + " ms of "
                                       + juce::String (budget, 2) + " ms");
            verdict (s.news == 0 && s.fluidAllocs == 0 && s.midiGrowth == 0,
                     juce::String (s.blocks) + " processBlock calls with the NOTES tracks (an edit adopted, two NOTES takes merged): 0 allocations (operator new "
                         + juce::String (s.news) + ", FluidSynth " + juce::String (s.fluidAllocs) + ", MIDI buffer growths " + juce::String (s.midiGrowth) + ")");
            lo.noteSettings.recQuantize.store (lp::noteedit::gridOff);
        }
        return true;
    }

    int runLooperSession (int argc, char** argv)
    {
        const double rate = arg (argc, argv, "--rate", "48000").getDoubleValue();
        const int block = arg (argc, argv, "--block", "128").getIntValue();
        const auto compPath = arg (argc, argv, "--comp", guitarSetTake ("00_SS1-100-C#_comp_mix.wav"));
        const auto soloPath = arg (argc, argv, "--solo", guitarSetTake ("00_SS1-100-C#_solo_mix.wav"));
        const juce::File outDir (arg (argc, argv, "--out", juce::File::getCurrentWorkingDirectory().getFullPathName()));
        const auto reportPath = arg (argc, argv, "--report");
        const auto comp = loadTake (compPath, rate), solo = loadTake (soloPath, rate);
        if (comp.getNumSamples() == 0 || solo.getNumSamples() == 0)
        {
            std::fprintf (stderr, "cannot read %s or %s\n", compPath.toRawUTF8(), soloPath.toRawUTF8());
            return 2;
        }
        outDir.createDirectory();
        std::printf ("looper session at %.0f Hz, blocks of %d; guitar: %s / %s\n", rate, block,
                     juce::File (compPath).getFileName().toRawUTF8(), juce::File (soloPath).getFileName().toRawUTF8());

        // takes of LENGTH bars at several tempos and meters, to the sample
        struct T { double bpm; int beats, bars; };
        for (const auto& t : { T { 90, 4, 4 }, T { 100, 3, 2 }, T { 120, 4, 8 }, T { 133, 7, 1 }, T { 174, 5, 3 } })
            checkTimeline (t.bpm, t.beats, t.bars, rate, block);
        if (arg (argc, argv, "--only") == "timeline")
            return checkFailures == 0 ? 0 : 1;

        // the session with the click (REC + PLAY), then the same session without it (NEVER)
        Main withClick, without;
        juce::String cpu;
        runMain (withClick, lpp::metRecPlay, comp, solo, rate, block, true, cpu, outDir.getChildFile ("session-output.wav"));
        juce::String unused;
        runMain (without, lpp::metNever, comp, solo, rate, block, false, unused, juce::File());
        bool identical = withClick.length == without.length && withClick.length > 0;
        long long compared = 0;
        double energy[4] = {};
        for (int k = 0; k < 4; ++k)
        {
            for (int ch = 0; ch < 2; ++ch)
            {
                identical = identical && withClick.loops[k][ch] == without.loops[k][ch];
                compared += (long long) withClick.loops[k][ch].size();
            }
            for (float v : withClick.loops[k][0])
                energy[k] += (double) v * v;
        }
        verdict (identical, "the click is in no loop: the four loops recorded with the click (REC + PLAY) are bit-identical to the "
                            "same session without it (NEVER), " + juce::String (compared) + " samples");
        verdict (energy[0] > 0.0 && energy[1] > 0.0 && energy[2] > 0.0 && energy[3] > 0.0, "the four loops hold sound");

        // memory: 4 bars at 100 BPM, and the 5-minute cap (64 bars of 7 at 30 BPM: limited)
        juce::String memJson;
        {
            const long long p0 = privateBytes();
            auto proc = std::make_unique<JamRackProcessor>();
            proc->setRateAndBufferSizeDetails (rate, block);
            proc->prepareToPlay (rate, block);
            const long long p1 = privateBytes();
            const auto b4 = proc->getLooper().memoryBytes();
            auto setP = [&proc] (const char* id, float v) { auto* p = proc->apvts.getParameter (id); p->setValueNotifyingHost (p->convertTo0to1 (v)); };
            setP (lpp::id::bars, 64.0f);
            setP (lpp::id::metBeats, 7.0f);
            setP (rk::master::tempo, 30.0f);
            proc->looperIdle();
            const long long p2 = privateBytes();
            const auto bMax = proc->getLooper().memoryBytes();
            const auto tl = lp::Looper::timelineFor (30.0, 7, 64, rate);
            const auto mb = [] (double b) { return b / 1048576.0; };
            std::printf ("      memory: 4 bars at 100 BPM (9.6 s): loops %.1f MB (process +%.1f MB); 64 bars of 7 at 30 BPM, limited to %d bars "
                         "(%.1f s): loops %.1f MB (process +%.1f MB)\n", mb ((double) b4), mb ((double) (p1 - p0)), tl.bars, tl.seconds,
                         mb ((double) bMax), mb ((double) (p2 - p0)));
            verdict (tl.limited && tl.seconds <= lp::Looper::maxLoopSeconds && proc->getLooper().secondsAllocated() >= tl.seconds - 1e-6,
                     "LENGTH beyond 5 minutes is limited (" + juce::String (tl.bars) + " bars, " + juce::String (tl.seconds, 1) + " s), its memory made off the audio thread: "
                         + juce::String (mb ((double) bMax), 0) + " MB");
            memJson << "{ \"loopMB4bars\": " << mb ((double) b4) << ", \"processAddedMB4bars\": " << mb ((double) (p1 - p0))
                    << ", \"loopMBmax\": " << mb ((double) bMax) << ", \"processAddedMBmax\": " << mb ((double) (p2 - p0)) << " }";
            proc->releaseResources();
        }

        juce::String json;
        json << "{\n \"rate\": " << rate << ",\n \"block\": " << block << ",\n \"cost\": " << cpu << ",\n \"memory\": " << memJson
             << ",\n \"checks\": [\n" << checkReport.joinIntoString (",\n") << "\n ],\n \"failures\": " << checkFailures << "\n}\n";
        if (reportPath.isNotEmpty())
            juce::File (reportPath).replaceWithText (json);
        std::printf ("looper session: %d checks, %d failed\n", checkReport.size(), checkFailures);
        return checkFailures == 0 ? 0 : 1;
    }

    //==============================================================================
    /** A short arrange session for the pictures and the layout checks: bass, pad, the guitar's
     *  audio and a lead, 2 bars at 100 BPM; the play head stopped mid-loop, track 3 armed. */
    void buildArrangeSession (Session& s, const juce::AudioBuffer<float>& comp, const juce::AudioBuffer<float>& solo)
    {
        s.set (rk::master::tempo, 100.0f);
        s.set (lpp::id::bars, 2.0f);
        s.set (lpp::id::metMode, (float) lpp::metRecPlay);
        s.set (lpp::id::monitor, 0.0f);
        s.set (midpluck::params::id::mode, 0.0f);
        s.prepare();
        s.take = &comp;
        s.takePos = 0;
        s.post (Cmd::rec, 0);
        runUntilPlay (s, 0, 20.0);
        s.set (midpluck::params::id::mode, 1.0f);
        s.post (Cmd::rec, 1);
        runUntilPlay (s, 1, 20.0);
        s.post (Cmd::rec, 5);
        runUntilPlay (s, 5, 20.0);
        s.set (midpluck::params::id::mode, 0.0f);
        s.take = &solo;
        s.takePos = 0;
        s.post (Cmd::rec, 2);
        runUntilPlay (s, 2, 20.0);
        s.take = nullptr;
        s.runSeconds (0.6);
        s.post (Cmd::stop);
        s.runBlocks (2);
        s.looper().post (Cmd::locate, -1, s.core().length / 2 + s.core().bar / 4);
        s.runBlocks (2);
        for (int i = 0; i < 20; ++i)
        {
            s.runBlock();
            juce::Thread::sleep (2);            // the worker thread's overview
        }
    }

    //==============================================================================
    /** The LOOPER view to PNG after the arrange session, with a footswitch learnt. */
    int runLooperSnapshot (const juce::File& dir)
    {
        if (! dir.createDirectory())
            return 1;
        const double rate = 48000.0;
        const auto comp = loadTake (guitarSetTake ("00_SS1-100-C#_comp_mix.wav"), rate);
        const auto solo = loadTake (guitarSetTake ("00_SS1-100-C#_solo_mix.wav"), rate);
        Session s (rate, 128, 192, 320);
        buildArrangeSession (s, comp, solo);
        lp::Binding b;
        b.kind = lp::Binding::cc;
        b.number = 80;
        b.momentary = true;
        s.looper().learn.set (lp::Action::recPlay, b);
        std::unique_ptr<juce::AudioProcessorEditor> editor (s.proc->createEditorAndMakeActive());
        auto* e = dynamic_cast<JamRackEditor*> (editor.get());
        int failed = 0;
        if (e == nullptr)
            return 1;
        for (const bool withCard : { false, true })
        {
            e->showLooper (true);
            if (withCard)
                e->editTrack (1);
            e->setSize (1280, 1400);
            for (int i = 0; i < 3; ++i)
                e->refresh (true);
            const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
            const auto file = dir.getChildFile (juce::String ("looper") + (withCard ? "-2" : "") + "@1.0x.png");
            const bool ok = savePng (image, file);
            failed += ok ? 0 : 1;
            std::printf ("%s %s  %d x %d\n", ok ? "wrote" : "FAILED", file.getFullPathName().toRawUTF8(), image.getWidth(), image.getHeight());
        }
        s.proc->editorBeingDeleted (editor.get());
        editor = nullptr;
        return failed == 0 ? 0 : 1;
    }

    //==============================================================================
    /** The app's window content (no window, no audio device): the RACK and LOOPER tabs at
     *  every size of the matrix, after a short looper session (two loops, track 3 armed).
     *  --demo <folder>: also the three pictures for the owner (a small laptop, 1920 x 1080
     *  and 4K, maximised). */
    int runAppLayout (const juce::File& dir, bool allScales, const juce::File& demoDir)
    {
        if (! dir.createDirectory())
            return 1;
        const double rate = 48000.0;
        const auto comp = loadTake (guitarSetTake ("00_SS1-100-C#_comp_mix.wav"), rate);
        const auto solo = loadTake (guitarSetTake ("00_SS1-100-C#_solo_mix.wav"), rate);
        Session s (rate, 128, 192, 320);
        buildArrangeSession (s, comp, solo);
        s.post (Cmd::arm, 2);
        s.runBlocks (2);
        lp::Binding b;
        b.kind = lp::Binding::cc;
        b.number = 80;
        b.momentary = true;
        s.looper().learn.set (lp::Action::recPlay, b);

        jamrack::ui::AppContent content (*s.proc, nullptr, {});
        content.setDeviceInfo ({ "ASIO: Focusrite USB ASIO  |  48000 Hz, buffer 128  |  guitar in: Analogue 1  |  MIDI out: loopMIDI Port",
                                 "Focusrite USB ASIO  |  48000 Hz, buffer 128  |  guitar in: Analogue 1  |  MIDI out: loopMIDI Port",
                                 "Focusrite USB ASIO  |  48000 Hz, 128  |  in: Analogue 1",
                                 "48000 Hz, 128  |  in: Analogue 1",
                                 "48000 Hz, 128" });
        auto* e = content.getEditor();
        auto* kb = content.getKeyboard();
        if (e == nullptr || kb == nullptr)
            return 1;
        auto& pc = content.getPcKeys();
        LayoutLog log;
        const auto cases = layoutCases (jamrack::ui::AppContent::minWidth, jamrack::ui::AppContent::minHeight);
        // RACK, LOOPER (the arrange view), NOTES (0.6.0: the LOOPER tab with track 3's piano roll)
        for (const int view : { 0, 1, 2 })
        {
            const bool looper = view >= 1;
            e->showLooper (looper);
            e->showTrackNotes (view == 2 ? 2 : -1);
            for (const auto& c : cases)
            {
                e->setDisplayScaleOverride (c.dpi);
                content.setSize (c.w, c.h);
                for (int i = 0; i < 3; ++i)
                    e->refresh (true);
                if (view == 2 && e->getPianoRoll() != nullptr)
                    e->getPianoRoll()->refreshNow();
                const int lo = 12 * (pc.octave + 1);
                const auto rep = jamrack::uicheck::check (content, kb, lo, lo + 19);
                const juce::String extra = ", \"keyboardH\": " + juce::String (kb->getHeight()) + ", \"whiteKeys\": "
                                         + juce::String (dynamic_cast<jamrack::ui::CaptionKeyboard*> (kb)->visibleWhiteKeys());
                log.add (view == 2 ? "NOTES" : (looper ? "LOOPER" : "RACK"), c, *e, rep, extra);
                log.png (content, dir, juce::String ("app-") + (view == 2 ? "notes-" : (looper ? "looper-" : "rack-")) + c.name, allScales);
            }
        }
        e->showTrackNotes (-1);

        // the octave buttons move the keys' octave and the keyboard follows
        {
            e->setDisplayScaleOverride (1.25f);
            content.setSize (1093, 552);
            bool ok = true;
            for (int oct = 1; oct <= 6; ++oct)
            {
                pc.octave = oct;
                if (pc.changed)
                    pc.changed();
                const int lo = 12 * (oct + 1);
                ok = ok && dynamic_cast<jamrack::ui::CaptionKeyboard*> (kb)->showsNotes (lo, juce::jmin (108, lo + 19));
            }
            pc.octave = 4;
            if (pc.changed)
                pc.changed();
            std::printf ("app: the keyboard shows the computer keys' octave at octaves 1..6: %s\n", ok ? "OK" : "FAILED");
            if (! ok)
                ++log.failed;
        }

        if (demoDir != juce::File())
        {
            demoDir.createDirectory();
            struct Demo { const char* file; int w, h; float scale; int view; };
            for (const auto& d : { Demo { "JamRack-0.7.1-rack-laptop-1920x1080-125pc-maximised.png", 1536, 786, 1.25f, 0 },
                                   Demo { "JamRack-0.7.1-looper-laptop-1920x1080-125pc-maximised.png", 1536, 786, 1.25f, 1 },
                                   Demo { "JamRack-0.7.1-notes-laptop-1920x1080-125pc-maximised.png", 1536, 786, 1.25f, 2 },
                                   Demo { "JamRack-0.7.1-notes-1920x1080-maximised.png", 1920, 1009, 1.0f, 2 } })
            {
                e->showLooper (d.view >= 1);
                e->showTrackNotes (d.view == 2 ? 2 : -1);
                e->setDisplayScaleOverride (d.scale);
                content.setSize (d.w, d.h);
                for (int i = 0; i < 3; ++i)
                    e->refresh (true);
                if (d.view == 2 && e->getPianoRoll() != nullptr)
                    e->getPianoRoll()->refreshNow();
                const auto image = content.createComponentSnapshot (content.getLocalBounds(), true, d.scale);
                const auto file = demoDir.getChildFile (d.file);
                const bool ok = savePng (image, file);
                std::printf ("%s %s  %d x %d\n", ok ? "wrote" : "FAILED", file.getFullPathName().toRawUTF8(), image.getWidth(), image.getHeight());
            }
        }
        return log.finish (dir);
    }
}
#endif

#if JUCE_LINUX && JAMRACK_WITH_LOOPER
namespace
{
    /** jamrack_app_check live: the processor in a device callback, the WAV in place of the input. */
    class LiveRunner final : public juce::AudioIODeviceCallback
    {
    public:
        LiveRunner (JamRackProcessor& p, const juce::AudioBuffer<float>& take, int notes, float gain, int capacity)
            : proc (p), wav (take), extraNotes (notes), outGain (gain)
        {
            blockMs.assign ((size_t) capacity, 0.0);
            buf.setSize (2, 8192);
            midi.ensureSize (8192);
            midiStorage = midi.data.getRawDataPointer();
        }

        void prepare (double sampleRate, int blockSize)
        {
            rate = sampleRate;
            block = juce::jlimit (16, 8192, blockSize);
            periodMs = 1000.0 * block / rate;
        }

        void audioDeviceAboutToStart (juce::AudioIODevice*) override { lastTicks = 0; }
        void audioDeviceStopped() override {}

        void audioDeviceIOCallbackWithContext (const float* const*, int, float* const* outputs, int numOutputs, int numSamples,
                                               const juce::AudioIODeviceCallbackContext&) override
        {
            const auto now = juce::Time::getHighResolutionTicks();
            if (lastTicks != 0)
            {
                const double gap = juce::Time::highResolutionTicksToSeconds (now - lastTicks) * 1000.0;
                maxGapMs = juce::jmax (maxGapMs.load(), gap);
                if (gap > 1.5 * periodMs * numSamples / block)
                    late.fetch_add (1);
            }
            lastTicks = now;
            double ms = 0.0;
            if (! process)
            {
                for (int ch = 0; ch < numOutputs; ++ch)
                    if (outputs[ch] != nullptr)
                        juce::FloatVectorOperations::clear (outputs[ch], numSamples);
                callbacks.fetch_add (1);
                return;
            }
            for (int done = 0; done < numSamples;)
            {
                const int n = juce::jmin (block, numSamples - done);
                buf.setSize (2, n, false, false, true);
                const int len = wav.getNumSamples();
                for (int s = 0; s < n; ++s)
                {
                    const float x = wav.getSample (0, (int) ((position + s) % len));
                    buf.setSample (0, s, x);
                    buf.setSample (1, s, x);
                }
                midi.clear();
                if (extraNotes > 0)
                {
                    const long long period = (long long) (2.0 * rate), hold = (long long) (1.5 * rate), at = (long long) (0.25 * rate);
                    for (int s = 0; s < n; ++s)
                    {
                        const long long t = position + s;
                        if (t % period == at)
                            for (int k = 0; k < extraNotes; ++k)
                                midi.addEvent (juce::MidiMessage::noteOn (2, 40 + 3 * k, (juce::uint8) 100), s);
                        if (t % period == at + hold)
                            for (int k = 0; k < extraNotes; ++k)
                                midi.addEvent (juce::MidiMessage::noteOff (2, 40 + 3 * k), s);
                    }
                }
                countedNews.store (0);
                const long fluidBefore = jamrack_fluid_alloc_count();
                counting = true;
                jamrack_fluid_watch_this_thread (1);
                const double t0 = juce::Time::getMillisecondCounterHiRes();
                proc.processBlock (buf, midi);
                ms += juce::Time::getMillisecondCounterHiRes() - t0;
                jamrack_fluid_watch_this_thread (0);
                counting = false;
                news.fetch_add (countedNews.load());
                fluidAllocs.fetch_add (jamrack_fluid_alloc_count() - fluidBefore);
                if (midi.data.getRawDataPointer() != midiStorage)
                    midiGrowth.fetch_add (1);
                for (int ch = 0; ch < numOutputs; ++ch)
                    if (outputs[ch] != nullptr)
                        for (int s = 0; s < n; ++s)
                            outputs[ch][done + s] = outGain * buf.getSample (juce::jmin (ch, 1), s);
                position += n;
                done += n;
            }
            const int i = callbacks.fetch_add (1);
            if (i < (int) blockMs.size())
                blockMs[(size_t) i] = ms;
        }

        JamRackProcessor& proc;
        const juce::AudioBuffer<float>& wav;
        const int extraNotes;
        const float outGain;
        bool process = true;         // false (--no-process): the card alone, silence, no processBlock
        double rate = 48000.0, periodMs = 1.0;
        int block = 128;
        juce::AudioBuffer<float> buf;
        juce::MidiBuffer midi;
        const juce::uint8* midiStorage = nullptr;
        long long position = 0;
        juce::int64 lastTicks = 0;
        std::vector<double> blockMs;
        std::atomic<int> callbacks { 0 }, late { 0 };
        std::atomic<double> maxGapMs { 0.0 };
        std::atomic<long long> news { 0 }, fluidAllocs { 0 }, midiGrowth { 0 };
    };

    int runLive (int argc, char** argv)
    {
        namespace la = jamrack::linuxaudio;
        const auto type = arg (argc, argv, "--type", "JACK");
        const auto deviceName = arg (argc, argv, "--device");
        const int buffer = arg (argc, argv, "--buffer", "0").getIntValue();
        const double wantedRate = arg (argc, argv, "--rate", "48000").getDoubleValue();
        const int seconds = juce::jmax (1, arg (argc, argv, "--seconds", "600").getIntValue());
        const auto wavPath = arg (argc, argv, "--wav");
        const bool poly = arg (argc, argv, "--mode", "poly").equalsIgnoreCase ("poly");
        const auto spec = arg (argc, argv, "--rack", "analog:supersaw,gm:0,sfz:2,gmkit:0");
        const int extraNotes = juce::jlimit (0, 24, arg (argc, argv, "--notes", "16").getIntValue());
        const auto volume = arg (argc, argv, "--volume", "off");
        const float gain = volume.equalsIgnoreCase ("off") ? 0.0f : juce::Decibels::decibelsToGain (volume.getFloatValue());
        const auto outPath = arg (argc, argv, "--out");
        if (wavPath.isEmpty())
        {
            std::fprintf (stderr, "usage: jamrack_app_check live [--type JACK|ALSA] [--device NAME] [--buffer N] [--rate 48000] "
                                  "[--seconds 600] --wav take.wav [--mode mono|poly] [--rack SPEC] [--notes N] [--volume dB|off] [--out report.json]\n");
            return 2;
        }

        // the device, as the app opens it (JACK: the buffer asked for before, given back at the end)
        la::JackBuffer jackBuffer;
        if (type == "JACK" && buffer > 0)
            jackBuffer.request (buffer);
        struct GiveBack { la::JackBuffer& b; ~GiveBack() { b.restore(); } } giveBack { jackBuffer };
        juce::AudioDeviceManager dm;
        auto err = dm.initialise (1, 2, nullptr, true);
        dm.setCurrentAudioDeviceType (type, true);
        if (dm.getCurrentAudioDeviceType() != type)
        {
            std::fprintf (stderr, "device type %s not available\n", type.toRawUTF8());
            return 1;
        }
        auto setup = dm.getAudioDeviceSetup();
        if (deviceName.isNotEmpty())
            setup.inputDeviceName = setup.outputDeviceName = deviceName;
        if (type != "JACK")
        {
            if (buffer > 0)
                setup.bufferSize = buffer;
            setup.sampleRate = wantedRate;
        }
        setup.useDefaultInputChannels = setup.useDefaultOutputChannels = true;
        err = dm.setAudioDeviceSetup (setup, true);
        auto* dev = dm.getCurrentAudioDevice();
        if (dev == nullptr || err.isNotEmpty())
        {
            std::fprintf (stderr, "cannot open the %s device: %s\n", type.toRawUTF8(), err.toRawUTF8());
            if (auto* t = dm.getCurrentDeviceTypeObject())
            {
                t->scanForDevices();
                std::fprintf (stderr, "outputs: %s\ninputs: %s\n", t->getDeviceNames (false).joinIntoString (" | ").toRawUTF8(),
                              t->getDeviceNames (true).joinIntoString (" | ").toRawUTF8());
            }
            return 1;
        }
        const double rate = dev->getCurrentSampleRate();
        const int block = dev->getCurrentBufferSizeSamples();
        const auto devName = dev->getName();

        // the take at the device's rate
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (wavPath)));
        if (reader == nullptr) { std::fprintf (stderr, "cannot read %s\n", wavPath.toRawUTF8()); return 1; }
        const int fileLen = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> file (1, fileLen);
        reader->read (&file, 0, fileLen, 0, true, false);
        const double ratio = reader->sampleRate / rate;
        const int total = (int) std::floor (fileLen / ratio);
        juce::AudioBuffer<float> wav (1, total);
        {
            juce::LagrangeInterpolator interp;
            interp.process (ratio, file.getReadPointer (0), wav.getWritePointer (0), total, fileLen, 0);
        }

        auto proc = std::make_unique<JamRackProcessor>();
        auto layout = proc->getBusesLayout();
        layout.inputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        layout.outputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        proc->setBusesLayout (layout);
        juce::String rackText;
        if (! applyRack (*proc, spec, rackText))
        {
            std::fprintf (stderr, "bad --rack %s\n", spec.toRawUTF8());
            return 2;
        }
        setParam (*proc, mid::mode, poly ? 1.0f : 0.0f);
        proc->setRateAndBufferSizeDetails (rate, block);
        proc->prepareToPlay (rate, block);
        const bool loaded = proc->waitForResources (60000);
        juce::Thread::sleep (2000);     // the POLY state, built on a background thread

        LiveRunner runner (*proc, wav, extraNotes, gain, (int) (rate * (seconds + 60) / juce::jmax (16, block)) + 1000);
        runner.prepare (rate, block);
        for (int i = 1; i < argc; ++i)
            if (juce::String (argv[i]) == "--no-process")
                runner.process = false;
        la::RealtimeBooster booster;
        std::printf ("live: %s \"%s\", %.0f Hz, buffer %d (%.2f ms), %d s, %s, %s + %d notes every 2 s, output %s\n",
                     type.toRawUTF8(), dev->getName().toRawUTF8(), rate, block, 1000.0 * block / rate, seconds,
                     poly ? "POLY" : "MONO", rackText.toRawUTF8(), extraNotes, gain > 0.0f ? volume.toRawUTF8() : "silent");
        std::fflush (stdout);
        const int xrunsBefore = juce::jmax (0, dev->getXRunCount());
        dm.addAudioCallback (&runner);
        dm.addAudioCallback (&booster);

        double cpuSum = 0.0, cpuMax = 0.0;
        int cpuN = 0;
        const double startMs = juce::Time::getMillisecondCounterHiRes();
        for (int s = 1; s <= seconds; ++s)
        {
            while (juce::Time::getMillisecondCounterHiRes() - startMs < 1000.0 * s)
                juce::Thread::sleep (20);
            const double cpu = 100.0 * dm.getCpuUsage();
            cpuSum += cpu;
            cpuMax = juce::jmax (cpuMax, cpu);
            ++cpuN;
            if (s % 10 == 0 || s == seconds)
            {
                std::printf ("  %4d s: xruns %d, late callbacks %d, CPU %.1f %% (max %.1f %%), %s\n", s,
                             juce::jmax (0, dev->getXRunCount()) - xrunsBefore, runner.late.load(), cpu, cpuMax,
                             booster.describe().toRawUTF8());
                std::fflush (stdout);
            }
            if (dm.getCurrentAudioDevice() == nullptr)
            {
                std::printf ("  the device stopped at %d s\n", s);
                break;
            }
        }
        dev = dm.getCurrentAudioDevice();
        const int xruns = dev != nullptr ? juce::jmax (0, dev->getXRunCount()) - xrunsBefore : -1;
        dm.removeAudioCallback (&booster);
        dm.removeAudioCallback (&runner);
        const auto rtText = booster.describe();
        const bool realtime = booster.isRealtime();
        dm.closeAudioDevice();
        proc->releaseResources();

        const int n = juce::jmin (runner.callbacks.load(), (int) runner.blockMs.size());
        std::vector<double> sorted (runner.blockMs.begin(), runner.blockMs.begin() + n);
        std::sort (sorted.begin(), sorted.end());
        double sum = 0.0;
        for (double v : sorted) sum += v;
        const auto pct = [&sorted] (double q) { return sorted.empty() ? 0.0 : sorted[(size_t) std::floor (q * (double) (sorted.size() - 1))]; };
        const double budget = 1000.0 * block / rate;
        int over = 0;
        for (double v : sorted) over += v > budget ? 1 : 0;

        juce::String report;
        report << "{\n \"type\": \"" << type << "\",\n \"device\": \"" << devName.replace ("\"", "'")
               << "\",\n \"sampleRate\": " << rate << ",\n \"buffer\": " << block << ",\n \"periodMs\": " << budget
               << ",\n \"seconds\": " << seconds << ",\n \"wav\": \"" << wavPath << "\",\n \"mode\": \"" << (poly ? "poly" : "mono")
               << "\",\n \"rack\": \"" << rackText.replace ("\"", "'") << "\",\n \"extraNotesPerChord\": " << extraNotes
               << ",\n \"resourcesLoaded\": " << (loaded ? "true" : "false") << ",\n \"audioThread\": \"" << rtText
               << "\",\n \"callbacks\": " << runner.callbacks.load() << ",\n \"xruns\": " << xruns
               << ",\n \"lateCallbacks\": " << runner.late.load() << ",\n \"maxCallbackGapMs\": " << runner.maxGapMs.load()
               << ",\n \"processBlockMeanMs\": " << (n > 0 ? sum / n : 0.0) << ",\n \"processBlockP50Ms\": " << pct (0.5)
               << ",\n \"processBlockP99Ms\": " << pct (0.99) << ",\n \"processBlockP999Ms\": " << pct (0.999)
               << ",\n \"processBlockMaxMs\": " << (sorted.empty() ? 0.0 : sorted.back())
               << ",\n \"callbacksOverPeriod\": " << over << ",\n \"cpuMeanPercent\": " << (cpuN > 0 ? cpuSum / cpuN : 0.0)
               << ",\n \"cpuMaxPercent\": " << cpuMax << ",\n \"allocationsInProcessBlock\": " << (int) runner.news.load()
               << ",\n \"fluidSynthAllocationsInProcessBlock\": " << (int) runner.fluidAllocs.load()
               << ",\n \"midiBufferGrowths\": " << (int) runner.midiGrowth.load() << "\n}\n";
        std::printf ("%s", report.toRawUTF8());
        if (outPath.isNotEmpty())
            juce::File (outPath).replaceWithText (report);
        return xruns == 0 && runner.late.load() == 0 && realtime && runner.news.load() == 0 && runner.fluidAllocs.load() == 0 && loaded ? 0 : 1;
    }
}
#endif

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::String cmd = argc > 1 ? juce::String (argv[1]) : juce::String();
    if (cmd == "rt")
        return runRt (argc, argv);
    if (cmd == "state")
        return runState (argc, argv);
    if (cmd == "memory")
        return runMemory (argc, argv);
    if (cmd == "snapshot" && argc > 2)
        return runSnapshot (juce::File (juce::String (juce::CharPointer_UTF8 (argv[2]))));
    const auto hasFlag = [argc, argv] (const char* f)
    {
        for (int i = 2; i < argc; ++i)
            if (juce::String (argv[i]) == f)
                return true;
        return false;
    };
   #if JAMRACK_WITH_LOOPER
    if (cmd == "layout" && argc > 2)
    {
        juce::File demo;
        for (int i = 3; i + 1 < argc; ++i)
            if (juce::String (argv[i]) == "--demo")
                demo = juce::File (juce::String (juce::CharPointer_UTF8 (argv[i + 1])));
        return runAppLayout (juce::File (juce::String (juce::CharPointer_UTF8 (argv[2]))), ! hasFlag ("--one-scale"), demo);
    }
   #else
    if (cmd == "layout" && argc > 2)
        return runPluginLayout (juce::File (juce::String (juce::CharPointer_UTF8 (argv[2]))), ! hasFlag ("--one-scale"));
   #endif
   #if JAMRACK_WITH_LOOPER
    if (cmd == "displays")
    {
        const auto& displays = juce::Desktop::getInstance().getDisplays().displays;
        for (const auto& d : displays)
            std::printf ("display%s: %d x %d logical pixels (user area %d x %d at %d,%d), scale factor %.3f, %.0f dpi -> panels' minimum %.0f %%\n",
                         d.isMain ? " (main)" : "", juce::roundToInt (d.logicalBounds.getWidth()), juce::roundToInt (d.logicalBounds.getHeight()), juce::roundToInt (d.userBounds.getWidth()),
                         juce::roundToInt (d.userBounds.getHeight()), juce::roundToInt (d.userBounds.getX()), juce::roundToInt (d.userBounds.getY()), d.scale, d.dpi,
                         100.0 * jamrack::layout::minScaleFor ((float) d.scale));
        std::printf ("displays: %d\n", (int) displays.size());
        return displays.isEmpty() ? 1 : 0;
    }
    if (cmd == "looper")
        return runLooperSession (argc, argv);
    if (cmd == "looper-snapshot" && argc > 2)
        return runLooperSnapshot (juce::File (juce::String (juce::CharPointer_UTF8 (argv[2]))));
   #endif
   #if JUCE_LINUX && JAMRACK_WITH_LOOPER
    if (cmd == "live")
        return runLive (argc, argv);
   #endif
    std::fprintf (stderr, "usage: jamrack_check rt|state|memory|snapshot ... (see the header of jamrack_check.cpp)\n");
    return 2;
}
