// Duplicate of MidPluckProcessor's shell logic (plugin/src/PluginProcessor.cpp,
// MidPluck 0.2.0, build b4864d8): same order of operations, same MIDI. Any
// change here must keep JamRack's MIDI output identical to MidPluck's (checked
// with jamrack_vst3_probe + plugin/jamrack/tools/compare_midi.py).
#include "GuitarToMidi.h"

#include "midpluck/jsmath.h"

#include <algorithm>
#include <cmath>
#include <new>

using namespace midpluck;

namespace
{
    int clampInt (int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

    int readInt (const std::atomic<float>* p) noexcept
    {
        const float v = p->load (std::memory_order_relaxed);
        return std::isfinite (v) ? static_cast<int> (std::lround (v)) : 0;
    }

    poly::Style engineStyle (int choice) noexcept
    {
        switch (choice)
        {
            case params::styleChords: return poly::Style::Chords;
            case params::styleLines:  return poly::Style::Lines;
            default:                  return poly::Style::Auto;
        }
    }

    int clampRounded (double x, int lo, int hi) noexcept
    {
        if (! (x >= lo)) return lo;
        if (x > hi) return hi;
        return static_cast<int> (x);
    }
}

namespace jamrack
{
    GuitarToMidi::GuitarToMidi (juce::AudioProcessorValueTreeState& apvts)
    {
        pGain = apvts.getRawParameterValue (params::id::gain);
        pSens = apvts.getRawParameterValue (params::id::sens);
        pDecay = apvts.getRawParameterValue (params::id::decay);
        pDyn = apvts.getRawParameterValue (params::id::dyn);
        pBend = apvts.getRawParameterValue (params::id::bend);
        pRange = apvts.getRawParameterValue (params::id::range);
        pOctave = apvts.getRawParameterValue (params::id::octave);
        pTranspose = apvts.getRawParameterValue (params::id::transpose);
        pMode = apvts.getRawParameterValue (params::id::mode);
        pChannel = apvts.getRawParameterValue (params::id::channel);
        pBypass = apvts.getRawParameterValue (params::id::bypass);
        pStyle = apvts.getRawParameterValue (params::id::style);
        pArp = apvts.getRawParameterValue (params::id::arpeggio);
        jassert (pGain && pSens && pDecay && pDyn && pBend && pRange && pOctave && pTranspose && pMode && pChannel
                 && pBypass && pStyle && pArp);

        monoApplied = monoParamsNow();
        appliedOctave = static_cast<int> (monoApplied.octave);
        appliedTranspose = static_cast<int> (monoApplied.transpose);
        mono = std::make_unique<MonoTracker> (hostRate, monoApplied);
        monoRate = hostRate;

        startTimer (100);
    }

    GuitarToMidi::~GuitarToMidi()
    {
        stopTimer();
        builder.signalThreadShouldExit();
        builder.notify();
        builder.stopThread (10000);
        drainRetired();
        delete polyNext.exchange (nullptr, std::memory_order_acq_rel);
        delete polyCurrent;
        polyCurrent = nullptr;
    }

    MonoParams GuitarToMidi::monoParamsNow() const noexcept
    {
        MonoParams p;
        p.sens = params::sliderValue (pSens->load (std::memory_order_relaxed));
        p.release = params::sliderValue (pDecay->load (std::memory_order_relaxed));
        p.dyn = params::sliderValue (pDyn->load (std::memory_order_relaxed));
        p.bend = pBend->load (std::memory_order_relaxed) >= 0.5f;
        p.octave = clampInt (readInt (pOctave), -2, 2);
        p.transpose = clampInt (readInt (pTranspose), -12, 12);
        return p;
    }

    void GuitarToMidi::applyPolyRule() noexcept
    {
        if (polyCurrent == nullptr)
            return;
        polyCurrent->state.setStyle (engineStyle (clampInt (readInt (pStyle), 0, 2)));
        polyCurrent->state.setArpSens (params::arpValue (pArp->load (std::memory_order_relaxed)));
        polyCurrent->state.setVelDyn (params::sliderValue (pDyn->load (std::memory_order_relaxed)));
    }

    void GuitarToMidi::prepare (double newSampleRate, int samplesPerBlock)
    {
        hostRate = newSampleRate > 0 ? newSampleRate : 48000.0;
        hostBlock = samplesPerBlock > 0 ? samplesPerBlock : 512;

        const MonoParams mp = monoParamsNow();
        if (mono == nullptr || monoRate != hostRate)
        {
            mono = std::make_unique<MonoTracker> (hostRate, mp);
            monoRate = hostRate;
        }
        else
        {
            mono->setParams (mp);
            mono->reset();
        }
        monoApplied = mp;
        appliedOctave = static_cast<int> (mp.octave);
        appliedTranspose = static_cast<int> (mp.transpose);

        ecoBudgetMs = PolyEngineState::ecoBudgetMs (hostRate, hostBlock);
        polyWantedRate.store (hostRate, std::memory_order_release);
        if (polyCurrent == nullptr)
            polyCurrent = polyNext.exchange (nullptr, std::memory_order_acq_rel);
        if (polyCurrent != nullptr)
        {
            if (polyCurrent->rate != hostRate)
            {
                polyCurrent->state.setSampleRate (hostRate);   // allocates: fine here, never on the audio thread
                polyCurrent->rate = hostRate;
            }
            polyCurrent->state.reset();
            polyCurrent->state.setBudgetMs (ecoBudgetMs);
            polyCurrent->state.setParams (appliedOctave, appliedTranspose);
            applyPolyRule();
            if (polyCurrent->gen != wantedGen.load (std::memory_order_acquire))
                requestPolyBuild();          // a profile set while no state was running
        }
        else
        {
            requestPolyBuild();
        }
        if (! builder.isThreadRunning())
            builder.startThread (juce::Thread::Priority::normal);

        if (const int ch = clampInt (readInt (pChannel), 1, 16); sounding.empty() && ch != curChannel)
        {
            curChannel = ch;
            lastWheel = -1;
        }
        shellFlushPending.store (true, std::memory_order_release);
    }

    //==============================================================================
    void GuitarToMidi::PolyBuilder::run()
    {
        while (! threadShouldExit())
        {
            if (! owner.polyBuildRequested.exchange (false, std::memory_order_acq_rel))
            {
                wait (-1);
                continue;
            }
            const double rate = owner.polyWantedRate.load (std::memory_order_acquire);
            if (rate <= 0)
                continue;
            const int gen = owner.wantedGen.load (std::memory_order_acquire);
            poly::Profile profile;
            {
                std::lock_guard<std::mutex> lock (owner.profileLock);
                profile = owner.wantedProfile != nullptr ? *owner.wantedProfile : poly::genericProfile();
            }

            PolyHolder* h = nullptr;
            try { h = new PolyHolder (rate, profile, gen); }
            catch (const std::bad_alloc&) { h = nullptr; }
            if (h == nullptr)
                continue;
            if (owner.polyWantedRate.load (std::memory_order_acquire) != rate
                || owner.wantedGen.load (std::memory_order_acquire) != gen)
            {
                delete h;
                owner.polyBuildRequested.store (true, std::memory_order_release);
                continue;
            }
            if (threadShouldExit())
            {
                delete h;
                break;
            }
            delete owner.polyNext.exchange (h, std::memory_order_acq_rel);
        }
    }

    void GuitarToMidi::requestPolyBuild()
    {
        polyBuildRequested.store (true, std::memory_order_release);
        builder.notify();
    }

    bool GuitarToMidi::retire (PolyHolder* h) noexcept
    {
        if (h == nullptr)
            return true;
        const auto scope = retireFifo.write (1);
        if (scope.blockSize1 > 0) { retireSlots[scope.startIndex1] = h; return true; }
        if (scope.blockSize2 > 0) { retireSlots[scope.startIndex2] = h; return true; }
        return false;
    }

    void GuitarToMidi::drainRetired()
    {
        const auto scope = retireFifo.read (retireFifo.getNumReady());
        scope.forEach ([this] (int i)
        {
            delete retireSlots[i];
            retireSlots[i] = nullptr;
        });
    }

    void GuitarToMidi::timerCallback()
    {
        drainRetired();
        if (polyRebuildNeeded.exchange (false, std::memory_order_acq_rel))
            requestPolyBuild();
    }

    void GuitarToMidi::installPolyState (bool emit) noexcept
    {
        PolyHolder* h = polyNext.exchange (nullptr, std::memory_order_acq_rel);
        if (h == nullptr)
            return;

        if (h->rate != hostRate)
        {
            if (! retire (h))
                jassertfalse;
            if (polyCurrent == nullptr || polyCurrent->rate != hostRate)
                polyRebuildNeeded.store (true, std::memory_order_release);
            return;
        }
        if (polyCurrent != nullptr && polyCurrent->rate == hostRate && polyCurrent->gen == h->gen)
        {
            if (! retire (h))
                jassertfalse;
            return;
        }

        h->state.setBudgetMs (ecoBudgetMs);
        h->state.setParams (appliedOctave, appliedTranspose);
        if (polyCurrent != nullptr)
        {
            // a new bank (another guitar profile) replaces a running state: its notes end first
            if (activeMode == params::modePoly)
            {
                if (emit) flushActive (0);
                else flushSilently();
            }
            if (! retire (polyCurrent))
                jassertfalse;
        }
        polyCurrent = h;
        meters.polyProfileGen.store (h->gen, std::memory_order_relaxed);
    }

    void GuitarToMidi::setProfile (std::shared_ptr<const poly::Profile> profile)
    {
        {
            std::lock_guard<std::mutex> lock (profileLock);
            wantedProfile = std::move (profile);
        }
        wantedGen.fetch_add (1, std::memory_order_acq_rel);
        requestPolyBuild();
    }

    void GuitarToMidi::startCapture()
    {
        // whatever an earlier capture left unread goes (the audio thread only writes while capturing)
        capturing.store (false, std::memory_order_release);
        {
            const auto scope = captureFifo.read (captureFifo.getNumReady());
            juce::ignoreUnused (scope);
        }
        capturing.store (true, std::memory_order_release);
    }

    int GuitarToMidi::readCapture (float* dst, int maxSamples) noexcept
    {
        const int n = juce::jmin (maxSamples, captureFifo.getNumReady());
        if (n <= 0)
            return 0;
        const auto scope = captureFifo.read (n);
        if (scope.blockSize1 > 0)
            std::copy_n (captureBuf.data() + scope.startIndex1, scope.blockSize1, dst);
        if (scope.blockSize2 > 0)
            std::copy_n (captureBuf.data() + scope.startIndex2, scope.blockSize2, dst + scope.blockSize1);
        return n;
    }

    //==============================================================================
    void GuitarToMidi::sendWheel (int value, int at) noexcept
    {
        if (value == lastWheel)
            return;
        midiOut->addEvent (juce::MidiMessage::pitchWheel (curChannel, value), at);
        lastWheel = value;
    }

    void GuitarToMidi::releaseAll (int at) noexcept
    {
        sounding.releaseAll ([this, at] (int midi, int channel)
        {
            midiOut->addEvent (juce::MidiMessage::noteOff (channel, midi), at);
        });
    }

    void GuitarToMidi::sendReleaseOfHeld (juce::MidiBuffer& midi, int at) const noexcept
    {
        // a copy: iterating releases a Sounding, the held set itself must stay
        midpluck::Sounding copy = sounding;
        copy.releaseAll ([&midi, at] (int note, int channel)
        {
            midi.addEvent (juce::MidiMessage::noteOff (channel, note), at);
        });
        midi.addEvent (juce::MidiMessage::pitchWheel (curChannel, 8192), at);
    }

    void GuitarToMidi::dispatch (const EventList& list, int base) noexcept
    {
        const int last = blockSamples > 0 ? blockSamples - 1 : 0;
        const bool isMono = activeMode == params::modeMono;
        for (int i = 0; i < list.count; ++i)
        {
            const Event& e = list.items[i];
            const int at = clampInt (base + e.sampleOffset, 0, last);
            switch (e.type)
            {
                case EventType::NoteOn:
                {
                    const int m = clampInt (e.midi, 0, 127);
                    const int v = clampRounded (js::round (e.vel * 127), 1, 127);
                    if (isMono) sendWheel (8192, at);
                    midiOut->addEvent (juce::MidiMessage::noteOn (curChannel, m, static_cast<juce::uint8> (v)), at);
                    sounding.add (m, curChannel);
                    meters.notesSent.fetch_add (1, std::memory_order_relaxed);
                    meters.noteOut.store (m, std::memory_order_relaxed);
                    break;
                }
                case EventType::NoteOff:
                {
                    const int m = clampInt (e.midi, 0, 127);
                    if (sounding.has (m))
                    {
                        const int channel = sounding.remove (m);
                        midiOut->addEvent (juce::MidiMessage::noteOff (channel, m), at);
                    }
                    else if (isMono && ! sounding.empty())
                    {
                        releaseAll (at);
                    }
                    if (isMono) sendWheel (8192, at);
                    break;
                }
                case EventType::Bend:
                {
                    if (isMono)
                        sendWheel (clampRounded (8192 + js::round (e.semis / bendRange * 8192), 0, 16383), at);
                    break;
                }
                case EventType::Meter:
                {
                    meters.db.store (static_cast<float> (e.db), std::memory_order_relaxed);
                    if (isMono)
                    {
                        meters.midiF.store (static_cast<float> (e.midiF), std::memory_order_relaxed);
                        meters.latMs.store (static_cast<float> (e.latMs), std::memory_order_relaxed);
                    }
                    else
                    {
                        meters.voices.store (e.voices, std::memory_order_relaxed);
                        meters.hopMs.store (static_cast<float> (e.hopMs), std::memory_order_relaxed);
                        meters.eco.store (e.eco, std::memory_order_relaxed);
                        meters.polyStyle.store (e.style, std::memory_order_relaxed);
                    }
                    break;
                }
            }
        }
    }

    void GuitarToMidi::flushActive (int at) noexcept
    {
        events.clear();
        if (activeMode == params::modeMono) mono->flush (events);
        else if (polyCurrent != nullptr) polyCurrent->state.flush (events);
        dispatch (events, at);
        events.clear();
        releaseAll (at);
        sendWheel (8192, at);
    }

    void GuitarToMidi::flushSilently() noexcept
    {
        events.clear();
        if (activeMode == params::modeMono) mono->flush (events);
        else if (polyCurrent != nullptr) polyCurrent->state.flush (events);
        events.clear();
        sounding.clear();
    }

    void GuitarToMidi::resetActive() noexcept
    {
        if (activeMode == params::modeMono) mono->reset();
        else if (polyCurrent != nullptr) polyCurrent->state.reset();
    }

    void GuitarToMidi::resetEngines() noexcept
    {
        mono->reset();
        if (polyCurrent != nullptr) polyCurrent->state.reset();
    }

    //==============================================================================
    bool GuitarToMidi::process (const float* in, int n, juce::MidiBuffer& midi) noexcept
    {
        midiOut = &midi;
        blockSamples = n;

        // 0. the calibration dialog's tap: the raw input, before GAIN and whatever the bypass does
        if (in != nullptr && capturing.load (std::memory_order_relaxed))
        {
            const int room = juce::jmin (n, captureFifo.getFreeSpace());
            if (room > 0)
            {
                const auto scope = captureFifo.write (room);
                if (scope.blockSize1 > 0)
                    std::copy_n (in, scope.blockSize1, captureBuf.data() + scope.startIndex1);
                if (scope.blockSize2 > 0)
                    std::copy_n (in + scope.blockSize1, scope.blockSize2, captureBuf.data() + scope.startIndex2);
            }
        }

        const bool bypass = pBypass->load (std::memory_order_relaxed) >= 0.5f;
        const int mode = readInt (pMode) == params::modePoly ? params::modePoly : params::modeMono;
        const int channel = clampInt (readInt (pChannel), 1, 16);
        const MonoParams mp = monoParamsNow();
        const int octave = static_cast<int> (mp.octave);
        const int transpose = static_cast<int> (mp.transpose);
        bendRange = params::rangeSemis[clampInt (readInt (pRange), 0, 3)];

        // 1. entering bypass: release everything once, then nothing more is sent
        if (bypass && ! wasBypassed)
        {
            flushActive (0);
            wasBypassed = true;
        }

        // 2. a POLY state finished by the builder; STYLE and ARPEGGIO reach the running state
        installPolyState (! bypass);
        applyPolyRule();

        // 3. prepare / reset asked for a flush (and a reset)
        const bool doReset = engineResetPending.exchange (false, std::memory_order_acq_rel);
        if (shellFlushPending.exchange (false, std::memory_order_acq_rel) || doReset)
        {
            if (bypass) flushSilently();
            else flushActive (0);
        }
        if (doReset)
            resetEngines();

        meters.polyReady.store (polyCurrent != nullptr, std::memory_order_relaxed);
        meters.budgetMs.store (static_cast<float> (ecoBudgetMs), std::memory_order_relaxed);

        if (bypass)
        {
            activeMode = mode;
            if (channel != curChannel) { curChannel = channel; lastWheel = -1; }
            if (octave != appliedOctave || transpose != appliedTranspose)
            {
                appliedOctave = octave;
                appliedTranspose = transpose;
                if (polyCurrent != nullptr) polyCurrent->state.setParams (octave, transpose);
            }
            if (mp.sens != monoApplied.sens || mp.release != monoApplied.release || mp.dyn != monoApplied.dyn
                || mp.bend != monoApplied.bend || mp.octave != monoApplied.octave || mp.transpose != monoApplied.transpose)
            {
                mono->setParams (mp);
                monoApplied = mp;
            }
            meters.mode.store (activeMode, std::memory_order_relaxed);
            meters.bypassed.store (true, std::memory_order_relaxed);
            meters.notesHeld.store (sounding.size(), std::memory_order_relaxed);
            midiOut = nullptr;
            return true;
        }

        // 4. leaving bypass: the active engine starts from a clean state
        if (wasBypassed)
        {
            wasBypassed = false;
            resetActive();
        }

        // 5. mode switch: flush the outgoing engine, reset the incoming one
        if (mode != activeMode)
        {
            flushActive (0);
            activeMode = mode;
            resetActive();
        }

        // 6. MIDI channel change
        if (channel != curChannel)
        {
            flushActive (0);
            curChannel = channel;
            lastWheel = -1;
        }

        // 7. octave / transpose change: flush with the old shift, then apply
        if (octave != appliedOctave || transpose != appliedTranspose)
        {
            flushActive (0);
            appliedOctave = octave;
            appliedTranspose = transpose;
            if (polyCurrent != nullptr) polyCurrent->state.setParams (octave, transpose);
        }
        if (mp.sens != monoApplied.sens || mp.release != monoApplied.release || mp.dyn != monoApplied.dyn
            || mp.bend != monoApplied.bend || mp.octave != monoApplied.octave || mp.transpose != monoApplied.transpose)
        {
            mono->setParams (mp);
            monoApplied = mp;
        }

        // 8. the engine, in chunks of at most maxChunk samples
        PolyHolder* poly = polyCurrent;
        const bool isMono = activeMode == params::modeMono;
        if (in != nullptr && (isMono || poly != nullptr))
        {
            const float g = static_cast<float> (params::sliderValue (pGain->load (std::memory_order_relaxed)));
            for (int pos = 0; pos < n; pos += maxChunk)
            {
                const int len = juce::jmin (maxChunk, n - pos);
                int bad = 0;
                for (int i = 0; i < len; ++i)
                {
                    const float x = in[pos + i];
                    if (std::isfinite (x)) scratch[i] = x * g;
                    else { scratch[i] = 0.0f; ++bad; }
                }
                if (bad > 0)
                    meters.badSamples.fetch_add (bad, std::memory_order_relaxed);
                const float* src = scratch;
                events.clear();
                if (isMono) mono->process (src, len, events);
                else poly->state.process (src, len, events);
                if (events.dropped > 0)
                    meters.droppedEvents.fetch_add (events.dropped, std::memory_order_relaxed);
                dispatch (events, pos);
            }
            events.clear();
        }

        meters.mode.store (activeMode, std::memory_order_relaxed);
        meters.bypassed.store (false, std::memory_order_relaxed);
        meters.notesHeld.store (sounding.size(), std::memory_order_relaxed);
        midiOut = nullptr;
        return false;
    }
}
