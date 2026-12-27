#include "GmHost.h"
#include "FluidLibrary.h"

#include <fluidsynth.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>
#include <vector>

namespace jamrack::gm
{
    namespace
    {
        // js/data/gm.js `en` names (the web rack's), ASCII dashes for the hosts' lists
        const char* const programNames[128] = {
            "Grand piano", "Bright piano", "Electric grand", "Honky-tonk piano", "Electric piano 1 (Rhodes)", "Electric piano 2 (FM)",
            "Harpsichord", "Clavinet", "Celesta", "Glockenspiel", "Music box", "Vibraphone",
            "Marimba", "Xylophone", "Tubular bells", "Dulcimer", "Hammond organ", "Percussive organ",
            "Rock organ", "Church organ", "Reed organ", "Accordion", "Harmonica", "Bandoneon",
            "Nylon guitar", "Steel guitar", "Jazz guitar", "Clean guitar", "Muted guitar", "Overdriven guitar",
            "Distortion guitar", "Guitar harmonics", "Acoustic bass", "Finger bass", "Pick bass", "Fretless bass",
            "Slap bass 1", "Slap bass 2", "Synth bass 1", "Synth bass 2", "Violin", "Viola",
            "Cello", "Contrabass", "Tremolo strings", "Pizzicato strings", "Harp", "Timpani",
            "String ensemble 1", "String ensemble 2", "Synth strings 1", "Synth strings 2", "Choir \"Aah\"", "Voices \"Ooh\"",
            "Synth choir", "Orchestra hit", "Trumpet", "Trombone", "Tuba", "Muted trumpet",
            "French horn", "Brass section", "Synth brass 1", "Synth brass 2", "Soprano sax", "Alto sax",
            "Tenor sax", "Baritone sax", "Oboe", "English horn", "Bassoon", "Clarinet",
            "Piccolo", "Flute", "Recorder", "Pan flute", "Blown bottle", "Shakuhachi",
            "Whistle", "Ocarina", "Lead 1 - square", "Lead 2 - sawtooth", "Lead 3 - calliope", "Lead 4 - chiff",
            "Lead 5 - charang", "Lead 6 - voice", "Lead 7 - fifths", "Lead 8 - bass+lead", "Pad 1 - new age", "Pad 2 - warm",
            "Pad 3 - polysynth", "Pad 4 - choir", "Pad 5 - bowed", "Pad 6 - metallic", "Pad 7 - halo", "Pad 8 - sweep",
            "FX 1 - rain", "FX 2 - soundtrack", "FX 3 - crystal", "FX 4 - atmosphere", "FX 5 - brightness", "FX 6 - goblins",
            "FX 7 - echoes", "FX 8 - sci-fi", "Sitar", "Banjo", "Shamisen", "Koto",
            "Kalimba", "Bagpipe", "Fiddle", "Shanai", "Tinkle bell", "Agogo",
            "Steel drums", "Wood block", "Taiko drum", "Melodic tom", "Synth drum", "Reverse cymbal",
            "Guitar fret noise", "Breath noise", "Seashore", "Bird tweet", "Telephone ring", "Helicopter",
            "Applause", "Gunshot"
        };

        // the GS drum kits (bank 128), GeneralUser GS and MuseScore General have them all
        struct Kit { const char* name; int program; };
        const Kit kits[] = {
            { "Drums: Standard", 0 }, { "Drums: Room", 8 }, { "Drums: Power", 16 }, { "Drums: Electronic", 24 },
            { "Drums: TR-808", 25 }, { "Drums: Jazz", 32 }, { "Drums: Brush", 40 }, { "Drums: Orchestra", 48 },
            { "Drums: SFX", 56 }
        };
        constexpr int numKits = (int) (sizeof (kits) / sizeof (kits[0]));

        // FluidSynth's process-wide state (its one-time init, the sample cache) is set up
        // and torn down under this lock: synth creation, font loading and deletion only
        // (builder threads), never the audio thread.
        std::mutex& fluidLock()
        {
            static std::mutex m;
            return m;
        }

        void silenceFluidLogs()
        {
            static bool done = false;
            if (done) return;
            done = true;
            for (int level = FLUID_PANIC; level <= FLUID_DBG; ++level)
                fluid_set_log_function (level, nullptr, nullptr);
        }

        constexpr double maxFluidRate = 96000.0;
    }

    int numSounds() noexcept { return 128 + numKits; }
    int firstKitIndex() noexcept { return 128; }
    bool isDrumKit (int index) noexcept { return index >= 128; }

    const char* soundName (int index) noexcept
    {
        index = juce::jlimit (0, numSounds() - 1, index);
        return index < 128 ? programNames[index] : kits[index - 128].name;
    }

    int programOf (int index) noexcept
    {
        index = juce::jlimit (0, numSounds() - 1, index);
        return index < 128 ? index : kits[index - 128].program;
    }

    const char* fontFileName (int choice) noexcept
    {
        switch (choice)
        {
            case fontGeneralUser: return "GeneralUser-GS.sf2";
            case fontMuseScore:   return "MuseScore_General.sf2";
            default:              return "";
        }
    }

    const char* fontDisplayName (int choice) noexcept
    {
        switch (choice)
        {
            case fontGeneralUser: return "GeneralUser GS";
            case fontMuseScore:   return "MuseScore General";
            default:              return "File";
        }
    }

    //==============================================================================
    struct GmHost::Synth
    {
        fluid_settings_t* settings = nullptr;
        fluid_synth_t* synth = nullptr;
        double rate = 0.0;
        juce::StringArray paths;            // fonts loaded, in load order
        std::vector<int> ids;               // their sfont ids (-1 = failed)
        juce::int64 bytes = 0;
        std::atomic<int> slotSfont[maxSlots];

        Synth()
        {
            for (auto& s : slotSfont) s.store (-1);
        }

        int idOf (const juce::String& path) const
        {
            const int i = paths.indexOf (path);
            return i >= 0 ? ids[(size_t) i] : -1;
        }
    };

    GmHost::GmHost() : juce::Thread ("JamRack GM builder")
    {
        for (auto& s : status) s.store ((int) Status::none);
        for (auto& f : fade) f = 1.0f;
        startThread (juce::Thread::Priority::low);
    }

    GmHost::~GmHost()
    {
        signalThreadShouldExit();
        wake.signal();
        stopThread (10000);
        // the audio thread is stopped when a processor is destroyed: everything left is ours
        Synth* p = pending.exchange (nullptr);
        if (p != nullptr && p != current && p != draining) destroy (p);
        if (draining != nullptr && draining != current) destroy (draining);
        if (current != nullptr) destroy (current);
        int s1, n1, s2, n2;
        retireFifo.prepareToRead (retireFifo.getNumReady(), s1, n1, s2, n2);
        for (int i = 0; i < n1; ++i) if (retireSlots[s1 + i] != current) destroy (retireSlots[s1 + i]);
        for (int i = 0; i < n2; ++i) if (retireSlots[s2 + i] != current) destroy (retireSlots[s2 + i]);
        retireFifo.finishedRead (n1 + n2);
    }

    bool GmHost::playable (const Synth* s) const noexcept
    {
        return s != nullptr && s->synth != nullptr && s->rate <= maxFluidRate
            && s->rate == hostRate.load (std::memory_order_relaxed);
    }

    void GmHost::prepare (double sampleRate)
    {
        hostRate.store (sampleRate, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock (requestLock);
            if (sampleRate == wantedRate)
                return;
            wantedRate = sampleRate;
            ++requestSerial;
        }
        builtEvent.reset();
        wake.signal();
    }

    void GmHost::setWanted (const juce::String (&slotPaths)[maxSlots], const juce::String& defaultPath)
    {
        {
            std::lock_guard<std::mutex> lock (requestLock);
            bool same = defaultPath == wantedDefault;
            for (int i = 0; i < maxSlots; ++i)
                same = same && slotPaths[i] == wantedPaths[i];
            if (same)
                return;
            for (int i = 0; i < maxSlots; ++i)
                wantedPaths[i] = slotPaths[i];
            wantedDefault = defaultPath;
            ++requestSerial;
        }
        builtEvent.reset();
        wake.signal();
    }

    bool GmHost::waitUntilReady (int timeoutMs)
    {
        const auto deadline = juce::Time::getMillisecondCounter() + (juce::uint32) timeoutMs;
        for (;;)
        {
            {
                std::lock_guard<std::mutex> lock (requestLock);
                if (builtSerial == requestSerial)
                    return true;
            }
            const auto now = juce::Time::getMillisecondCounter();
            if (now >= deadline)
                return false;
            builtEvent.wait ((int) juce::jmin<juce::uint32> (100, deadline - now));
        }
    }

    //==============================================================================
    GmHost::Synth* GmHost::build (double sampleRate, const juce::StringArray& paths)
    {
        std::lock_guard<std::mutex> lock (fluidLock());
        auto* s = new Synth();
        s->rate = sampleRate;
        if (! fluidLibraryAvailable())
        {
            // the library was taken out of the plugin's folder: every font "unreadable", GM silent
            for (const auto& path : paths)
            {
                s->paths.add (path);
                s->ids.push_back (-1);
            }
            return s;
        }
        silenceFluidLogs();
        s->settings = new_fluid_settings();
        fluid_settings_setnum (s->settings, "synth.sample-rate", juce::jlimit (8000.0, maxFluidRate, sampleRate));
        fluid_settings_setint (s->settings, "synth.audio-channels", maxSlots);
        fluid_settings_setint (s->settings, "synth.audio-groups", maxSlots);
        fluid_settings_setint (s->settings, "synth.reverb.active", 0);
        fluid_settings_setint (s->settings, "synth.chorus.active", 0);
        fluid_settings_setint (s->settings, "synth.polyphony", 256);
        fluid_settings_setint (s->settings, "synth.threadsafe-api", 0);   // driven from the audio thread only
        fluid_settings_setint (s->settings, "synth.lock-memory", 0);
        fluid_settings_setint (s->settings, "synth.cpu-cores", 1);
        fluid_settings_setint (s->settings, "synth.dynamic-sample-loading", 0);
        fluid_settings_setint (s->settings, "synth.verbose", 0);
        fluid_settings_setnum (s->settings, "synth.gain", 1.0);
        s->synth = new_fluid_synth (s->settings);
        if (s->synth == nullptr)
            return s;
        for (int ch = 0; ch < maxSlots; ++ch)
            fluid_synth_set_channel_type (s->synth, ch, CHANNEL_TYPE_MELODIC);
        for (const auto& path : paths)
        {
            int id = -1;
            if (juce::File (path).existsAsFile())
            {
                id = fluid_synth_sfload (s->synth, path.toRawUTF8(), 0);
                if (id >= 0)
                    s->bytes += juce::File (path).getSize();
            }
            s->paths.add (path);
            s->ids.push_back (id);
        }
        return s;
    }

    void GmHost::destroy (Synth* s)
    {
        if (s == nullptr)
            return;
        std::lock_guard<std::mutex> lock (fluidLock());
        if (s->synth != nullptr)
            delete_fluid_synth (s->synth);
        if (s->settings != nullptr)
            delete_fluid_settings (s->settings);
        delete s;
    }

    void GmHost::run()
    {
        while (! threadShouldExit())
        {
            wake.wait (200);
            if (threadShouldExit())
                break;

            // retired synths (silent, handed back by the audio thread)
            {
                int s1, n1, s2, n2;
                retireFifo.prepareToRead (retireFifo.getNumReady(), s1, n1, s2, n2);
                for (int i = 0; i < n1; ++i) destroy (retireSlots[s1 + i]);
                for (int i = 0; i < n2; ++i) destroy (retireSlots[s2 + i]);
                retireFifo.finishedRead (n1 + n2);
            }

            double rateNow;
            juce::String paths[maxSlots], defaultPath;
            int serial;
            {
                std::lock_guard<std::mutex> lock (requestLock);
                rateNow = wantedRate;
                for (int i = 0; i < maxSlots; ++i) paths[i] = wantedPaths[i];
                defaultPath = wantedDefault;
                serial = requestSerial;
            }
            if (rateNow <= 0.0)
                continue;

            // the fonts needed: the default one (if it exists), then every module's
            juce::StringArray needed;
            if (defaultPath.isNotEmpty() && juce::File (defaultPath).existsAsFile())
                needed.add (defaultPath);
            for (const auto& p : paths)
                if (p.isNotEmpty())
                    needed.addIfNotAlreadyThere (p);

            const bool rateOk = rateNow <= maxFluidRate;
            bool rebuild = latest == nullptr || latest->rate != rateNow;
            if (! rebuild)
                for (const auto& p : needed)
                    if (! latest->paths.contains (p))
                        rebuild = true;
            // fonts nobody wants for 5 s are dropped (MuseScore General is 206 MB)
            bool extra = false;
            if (latest != nullptr)
                for (const auto& p : latest->paths)
                    if (! needed.contains (p))
                        extra = true;
            const auto now = juce::Time::getMillisecondCounter();
            if (extra && ! rebuild)
            {
                if (extraSince == 0) extraSince = now;
                else if (now - extraSince > 5000) rebuild = true;
            }
            if (! extra)
                extraSince = 0;

            if (rebuild)
            {
                for (int i = 0; i < maxSlots; ++i)
                    if (paths[i].isNotEmpty())
                        status[i].store ((int) (rateOk ? Status::loading : Status::rateTooHigh), std::memory_order_relaxed);
                Synth* fresh = build (rateNow, needed);
                for (int i = 0; i < maxSlots; ++i)
                    fresh->slotSfont[i].store (paths[i].isNotEmpty() ? fresh->idOf (paths[i]) : -1);
                fontBytes.store (fresh->bytes, std::memory_order_relaxed);
                int nOk = 0;
                for (int id : fresh->ids) nOk += id >= 0 ? 1 : 0;
                fontCount.store (nOk, std::memory_order_relaxed);
                if (Synth* stale = pending.exchange (fresh))
                    destroy (stale);        // never adopted by the audio thread
                latest = fresh;
                extraSince = 0;
            }
            else if (latest != nullptr)
            {
                for (int i = 0; i < maxSlots; ++i)
                    latest->slotSfont[i].store (paths[i].isNotEmpty() ? latest->idOf (paths[i]) : -1);
            }

            if (latest != nullptr)
                for (int i = 0; i < maxSlots; ++i)
                {
                    Status st = Status::none;
                    if (paths[i].isNotEmpty())
                    {
                        if (! rateOk) st = Status::rateTooHigh;
                        else if (! juce::File (paths[i]).existsAsFile()) st = Status::missing;
                        else st = latest->idOf (paths[i]) >= 0 ? Status::ready : Status::failed;
                    }
                    status[i].store ((int) st, std::memory_order_relaxed);
                }

            {
                std::lock_guard<std::mutex> lock (requestLock);
                builtSerial = serial;
            }
            builtEvent.signal();
        }
    }

    //==============================================================================
    void GmHost::beginBlock() noexcept
    {
        const auto retire = [this] (Synth* s) noexcept
        {
            int s1, n1, s2, n2;
            retireFifo.prepareToWrite (1, s1, n1, s2, n2);
            if (n1 + n2 == 0)
                return false;                 // 8 synths already waiting: try again next block
            retireSlots[n1 > 0 ? s1 : s2] = s;
            retireFifo.finishedWrite (1);
            return true;
        };

        if (pending.load (std::memory_order_acquire) != nullptr)
        {
            // an older synth still draining is cut now (a second swap within its tail)
            if (draining == nullptr || retire (draining))
            {
                draining = nullptr;
                if (Synth* fresh = pending.exchange (nullptr, std::memory_order_acq_rel))
                {
                    // the previous synth keeps its sounding notes (note-offs, sustain and
                    // bend still reach it) and is retired once silent
                    if (current != nullptr && current->synth != nullptr)
                        draining = current;
                    else if (current != nullptr && ! retire (current))
                        draining = current;
                    current = fresh;
                    rate = current->rate;
                    fadeStep = (float) (1.0 / (0.006 * juce::jmax (8000.0, rate)));
                    for (auto& ap : applied)
                        ap = Applied();
                }
            }
        }
        if (draining != nullptr && (! playable (draining) || fluid_synth_get_active_voice_count (draining->synth) == 0))
            if (retire (draining))
                draining = nullptr;
        if (playable (current))
            for (int slot = 0; slot < maxSlots; ++slot)
                applySlot (*current, slot);
    }

    void GmHost::applySlot (Synth& s, int slot) noexcept
    {
        fluid_synth_t* fs = s.synth;
        Applied& ap = applied[slot];
        const int sfont = s.slotSfont[slot].load (std::memory_order_relaxed);
        const int sound = wantSound[slot];
        if (sfont != ap.sfont || sound != ap.sound)
        {
            ap.sfont = sfont;
            ap.sound = sound;
            if (sfont < 0)
            {
                fluid_synth_unset_program (fs, slot);
            }
            else
            {
                const bool drums = isDrumKit (sound);
                const int bank = drums ? 128 : 0;
                int program = programOf (sound);
                fluid_synth_set_channel_type (fs, slot, drums ? CHANNEL_TYPE_DRUM : CHANNEL_TYPE_MELODIC);
                fluid_sfont_t* font = fluid_synth_get_sfont_by_id (fs, sfont);
                if (font != nullptr && fluid_sfont_get_preset (font, bank, program) == nullptr)
                    program = 0;     // a kit (or program) the font lacks: its first one
                if (font != nullptr && fluid_sfont_get_preset (font, bank, program) != nullptr)
                    fluid_synth_program_select (fs, slot, sfont, bank, program);
                else
                    fluid_synth_unset_program (fs, slot);
            }
        }
        if (wantRange[slot] != ap.range)
        {
            ap.range = wantRange[slot];
            fluid_synth_pitch_wheel_sens (fs, slot, juce::jlimit (0, 72, ap.range));
        }
        if (wantWheel[slot] != ap.wheel)
        {
            ap.wheel = wantWheel[slot];
            fluid_synth_pitch_bend (fs, slot, juce::jlimit (0, 16383, ap.wheel));
        }
        if ((int) wantSustain[slot] != ap.sustain)
        {
            ap.sustain = (int) wantSustain[slot];
            fluid_synth_cc (fs, slot, 64, ap.sustain != 0 ? 127 : 0);
        }
        // the module ADSR as offsets of the SoundFont's envelope (defaults = no offset)
        const auto changed = [] (double a, double b) { return std::abs (a - b) > 1e-6; };
        if (changed (wantA[slot], ap.a))
        {
            ap.a = wantA[slot];
            fluid_synth_set_gen (fs, slot, GEN_VOLENVATTACK, (float) (1200.0 * std::log2 (juce::jmax (0.001, ap.a) / 0.002)));
        }
        if (changed (wantD[slot], ap.d))
        {
            ap.d = wantD[slot];
            fluid_synth_set_gen (fs, slot, GEN_VOLENVDECAY, (float) (1200.0 * std::log2 (juce::jmax (0.01, ap.d) / 0.08)));
        }
        if (changed (wantS[slot], ap.s))
        {
            ap.s = wantS[slot];
            fluid_synth_set_gen (fs, slot, GEN_VOLENVSUSTAIN,
                                 (float) juce::jlimit (0.0, 1440.0, -200.0 * std::log10 (juce::jmax (1e-5, ap.s))));
        }
        if (changed (wantR[slot], ap.r))
        {
            ap.r = wantR[slot];
            fluid_synth_set_gen (fs, slot, GEN_VOLENVRELEASE, (float) (1200.0 * std::log2 (juce::jmax (0.02, ap.r) / 0.35)));
        }
    }

    void GmHost::noteOn (int slot, int note, int velocity) noexcept
    {
        if (! playable (current) || slot < 0 || slot >= maxSlots)
            return;
        applySlot (*current, slot);
        fluid_synth_noteon (current->synth, slot, juce::jlimit (0, 127, note), juce::jlimit (1, 127, velocity));
    }

    void GmHost::noteOff (int slot, int note) noexcept
    {
        if (slot < 0 || slot >= maxSlots)
            return;
        if (current != nullptr && current->synth != nullptr)
            fluid_synth_noteoff (current->synth, slot, juce::jlimit (0, 127, note));
        if (draining != nullptr && draining->synth != nullptr)
            fluid_synth_noteoff (draining->synth, slot, juce::jlimit (0, 127, note));
    }

    void GmHost::setSustain (int slot, bool down) noexcept
    {
        if (slot < 0 || slot >= maxSlots)
            return;
        wantSustain[slot] = down;
        if (! down && draining != nullptr && draining->synth != nullptr)
            fluid_synth_cc (draining->synth, slot, 64, 0);
    }

    void GmHost::setBend (int slot, int wheel14, int rangeSemis) noexcept
    {
        if (slot < 0 || slot >= maxSlots)
            return;
        wantWheel[slot] = wheel14;
        wantRange[slot] = rangeSemis;
        if (draining != nullptr && draining->synth != nullptr)
        {
            fluid_synth_pitch_wheel_sens (draining->synth, slot, juce::jlimit (0, 72, rangeSemis));
            fluid_synth_pitch_bend (draining->synth, slot, juce::jlimit (0, 16383, wheel14));
        }
    }

    void GmHost::allNotesOff (int slot, bool fast) noexcept
    {
        if (slot < 0 || slot >= maxSlots)
            return;
        for (Synth* s : { current, draining })
            if (s != nullptr && s->synth != nullptr)
            {
                fluid_synth_cc (s->synth, slot, 64, 0);
                fluid_synth_all_notes_off (s->synth, slot);
            }
        applied[slot].sustain = -1;
        wantSustain[slot] = false;
        if (fast)
            fading[slot] = true;
    }

    void GmHost::setSound (int slot, int soundIndex) noexcept
    {
        if (slot >= 0 && slot < maxSlots)
            wantSound[slot] = juce::jlimit (0, numSounds() - 1, soundIndex);
    }

    void GmHost::setEnvelope (int slot, double a, double d, double s, double r) noexcept
    {
        if (slot < 0 || slot >= maxSlots)
            return;
        wantA[slot] = a;
        wantD[slot] = d;
        wantS[slot] = s;
        wantR[slot] = r;
    }

    int GmHost::activeVoices() const noexcept
    {
        int n = 0;
        if (current != nullptr && current->synth != nullptr)
            n += fluid_synth_get_active_voice_count (current->synth);
        if (draining != nullptr && draining->synth != nullptr)
            n += fluid_synth_get_active_voice_count (draining->synth);
        return n;
    }

    bool GmHost::slotSilent (int /*slot*/) const noexcept
    {
        return activeVoices() == 0;
    }

    void GmHost::render (float* const* left, float* const* right, int n) noexcept
    {
        n = juce::jmin (n, maxBlock);
        const bool cur = playable (current);
        const bool drn = playable (draining);
        if (n <= 0 || (! cur && ! drn))
            return;
        float* out[2 * maxSlots];
        for (int i = 0; i < 2 * maxSlots; ++i)
        {
            juce::FloatVectorOperations::clear (scratch[i], n);
            out[i] = scratch[i];
        }
        if (cur)
            fluid_synth_process (current->synth, n, 0, nullptr, 2 * maxSlots, out);
        if (drn)
            fluid_synth_process (draining->synth, n, 0, nullptr, 2 * maxSlots, out);

        for (int slot = 0; slot < maxSlots; ++slot)
        {
            const float* l = scratch[2 * slot];
            const float* r = scratch[2 * slot + 1];
            if (! fading[slot])
            {
                juce::FloatVectorOperations::add (left[slot], l, n);
                juce::FloatVectorOperations::add (right[slot], r, n);
                continue;
            }
            // fast stop: 6 ms fade, then the voices of the channel are cut
            float g = fade[slot];
            for (int i = 0; i < n; ++i)
            {
                g = juce::jmax (0.0f, g - fadeStep);
                left[slot][i] += l[i] * g;
                right[slot][i] += r[i] * g;
            }
            fade[slot] = g;
            if (g <= 0.0f)
            {
                for (Synth* s : { current, draining })
                    if (s != nullptr && s->synth != nullptr)
                        fluid_synth_all_sounds_off (s->synth, slot);
                fading[slot] = false;
                fade[slot] = 1.0f;
            }
        }
    }
}
