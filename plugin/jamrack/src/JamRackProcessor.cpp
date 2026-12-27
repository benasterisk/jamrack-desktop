#include "JamRackProcessor.h"
#include "GuitarProfiles.h"
#include "JamRackEditor.h"
#include "gm/FluidLibrary.h"
#include "jamrack_git_hash.h"   // generated at build time (plugin/cmake/git_hash.cmake)

#include <cmath>
#include <cstring>

#if JAMRACK_WITH_LOOPER && (JUCE_LINUX || JUCE_MAC)
 #include <juce_audio_devices/juce_audio_devices.h>     // the virtual MIDI port (extraMidiOutput)
#endif

#ifndef JAMRACK_SOUNDFONT_DIR
 #define JAMRACK_SOUNDFONT_DIR "D:/JamRack-app/soundfonts"
#endif

using namespace jamrack;
namespace rk = jamrack::rack;

namespace
{
    int readInt (const std::atomic<float>* p) noexcept
    {
        const float v = p->load (std::memory_order_relaxed);
        return std::isfinite (v) ? static_cast<int> (std::lround (v)) : 0;
    }

    int clampInt (int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

    /** The settings the plugins and the app share on this computer (the SoundFont folder):
     *  %APPDATA%\OpenMindLab\JamRack-common.settings (~/.config/OpenMindLab on Linux). */
    std::unique_ptr<juce::PropertiesFile> openCommonSettings()
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "JamRack-common";
        o.filenameSuffix = ".settings";
        o.osxLibrarySubFolder = "Application Support";
       #if JUCE_LINUX || JUCE_BSD
        o.folderName = "~/.config/OpenMindLab";
       #else
        o.folderName = "OpenMindLab";
       #endif
        return std::make_unique<juce::PropertiesFile> (o);
    }

    /** web addInstance('bank'): the 2nd module suggests strings, the 3rd a bass, etc. */
    int gmSuggestion (int modulesBefore)
    {
        static const int suggestions[4] = { 48, 33, 4, 16 };   // string ensemble 1, finger bass, EP 1, drawbar organ
        return suggestions[((modulesBefore - 1) % 4 + 4) % 4];
    }

    void setXmlParam (juce::XmlElement& xml, const juce::String& id, double plainValue)
    {
        auto* child = xml.getChildByAttribute ("id", id);
        if (child == nullptr)
        {
            child = xml.createNewChildElement ("PARAM");
            child->setAttribute ("id", id);
        }
        child->setAttribute ("value", plainValue);
    }
}

//==============================================================================
class JamRackProcessor::ResourceThread final : public juce::Thread
{
public:
    explicit ResourceThread (JamRackProcessor& o) : juce::Thread ("JamRack resources"), owner (o) {}

    void run() override
    {
        while (! threadShouldExit())
        {
            owner.resourceWake.wait (50);
            if (threadShouldExit())
                break;
            owner.updateResources();
        }
    }

private:
    JamRackProcessor& owner;
};

//==============================================================================
juce::AudioProcessor::BusesProperties JamRackProcessor::makeBuses()
{
    // FX: the guitar track's audio in, the rack (stereo) out. Inst: the same main
    // input, which REAPER feeds with the track's audio (Live would need a side-chain).
    return BusesProperties()
               .withInput ("Input", juce::AudioChannelSet::stereo(), true)
               .withOutput ("Output", juce::AudioChannelSet::stereo(), true);
}

JamRackProcessor::JamRackProcessor()
    : AudioProcessor (makeBuses()),
      apvts (*this, nullptr, "JAMRACK", jamrack::params::createLayout()),
      guitar (apvts),
      rack (apvts, shared, gmHost)
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter (midpluck::params::id::bypass));
    jassert (bypassParam != nullptr);
    pBypass = apvts.getRawParameterValue (midpluck::params::id::bypass);
    pRange = apvts.getRawParameterValue (midpluck::params::id::range);
    pSound = apvts.getRawParameterValue (jamrack::params::id::sound);
    pLevel = apvts.getRawParameterValue (jamrack::params::id::level);
    pDry = apvts.getRawParameterValue (jamrack::params::id::dry);
    pMidiOut = apvts.getRawParameterValue (jamrack::params::id::midiOut);
    pRevDecay = apvts.getRawParameterValue (rk::master::revDecay);
    pEven = apvts.getRawParameterValue (jamrack::params::id::even);
    pEvenVel = apvts.getRawParameterValue (jamrack::params::id::evenVel);
    pLimiter = apvts.getRawParameterValue (jamrack::params::id::limiter);
    pCeiling = apvts.getRawParameterValue (jamrack::params::id::ceiling);
    jassert (pBypass && pRange && pSound && pLevel && pDry && pMidiOut && pRevDecay && pEven && pEvenVel && pLimiter && pCeiling);
    limiter.prepare (48000.0);

    for (auto& l : sfzLoading) l.store (false);
    takesMidiIn = isInstrument || wrapperType == wrapperType_Standalone;
   #if JAMRACK_WITH_LOOPER
    takesMidiIn = true;          // the app: MIDI devices, the on-screen keyboard, the footswitches
    looper = std::make_unique<jamrack::looper::Looper> (*this, apvts);
    rack.setGuest (looper.get());
   #endif

    {
        auto settings = openCommonSettings();
        soundFontFolder = settings->getValue ("soundFontFolder", defaultSoundFontFolder().getFullPathName());
    }

    (void) jamrack::synth::preset (0);   // the preset table is built here, not on the audio thread
    shared.count.store (1);
    rack.prepare (48000.0, 512);
    requestedReverb = (double) pRevDecay->load();
    dryGain.reset (48000.0, 0.02);
    keyboardState.addListener (this);

    resources = std::make_unique<ResourceThread> (*this);
    resources->startThread (juce::Thread::Priority::low);
    gmHost.prepare (48000.0);
    wakeResources();
   #if JAMRACK_WITH_LOOPER
    startTimerHz (30);
   #endif
}

JamRackProcessor::~JamRackProcessor()
{
   #if JAMRACK_WITH_LOOPER
    stopTimer();
   #endif
    keyboardState.removeListener (this);
    if (resources != nullptr)
    {
        resources->signalThreadShouldExit();
        resourceWake.signal();
        resources->stopThread (20000);
    }
}

juce::String JamRackProcessor::buildLabel()
{
    return juce::String (JucePlugin_Name) + " " + JucePlugin_VersionString + " (" + JAMRACK_GIT_HASH + ")";
}

juce::File JamRackProcessor::defaultSoundFontFolder()
{
    // The published plugins carry theirs in the bundle, on every system: Contents/<binary folder>/plugin,
    // Contents/Resources/soundfonts.
    const auto binaryFolder = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory();
    const auto inBundle = binaryFolder.getSiblingFile ("Resources").getChildFile ("soundfonts");
    if (binaryFolder.getParentDirectory().getFileName() == "Contents" && inBundle.isDirectory())
        return inBundle;

    // The published app carries its SoundFonts: next to the program (in the bundle on macOS).
    const auto program = juce::File::getSpecialLocation (juce::File::currentApplicationFile);
   #if JUCE_MAC
    const auto beside = program.getChildFile ("Contents/Resources/soundfonts");
   #else
    const auto beside = program.getSiblingFile ("soundfonts");
   #endif
    if (juce::JUCEApplicationBase::isStandaloneApp() && beside.isDirectory())
        return beside;
    return juce::File (juce::String (JAMRACK_SOUNDFONT_DIR));
}

juce::File JamRackProcessor::soundFontIn (const juce::File& folder, int font)
{
    const auto chosen = folder.getChildFile (gm::fontFileName (font));
    if (! chosen.existsAsFile())
    {
        const auto shipped = defaultSoundFontFolder().getChildFile (gm::fontFileName (font));
        if (shipped.existsAsFile())
            return shipped;
    }
    return chosen;
}

juce::File JamRackProcessor::getSoundFontFolder() const
{
    std::lock_guard<std::mutex> lock (pathsLock);
    return juce::File (soundFontFolder);
}

void JamRackProcessor::setSoundFontFolder (const juce::File& folder, bool persist)
{
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        soundFontFolder = folder.getFullPathName();
    }
    if (persist)
    {
        auto settings = openCommonSettings();
        settings->setValue ("soundFontFolder", folder.getFullPathName());
        settings->saveIfNeeded();
    }
    wakeResources();
}

juce::RangedAudioParameter& JamRackProcessor::slotParam (int slot, int p) const
{
    auto* param = apvts.getParameter (rk::slotParamId (slot, p));
    jassert (param != nullptr);
    return *param;
}

void JamRackProcessor::setParamValue (juce::RangedAudioParameter& p, float plainValue)
{
    const float norm = p.convertTo0to1 (p.getNormalisableRange().snapToLegalValue (plainValue));
    if (p.getValue() == norm)
        return;
    p.beginChangeGesture();
    p.setValueNotifyingHost (norm);
    p.endChangeGesture();
}

void JamRackProcessor::setInternalTempo (double bpm)
{
    setParamValue (*apvts.getParameter (rk::master::tempo), (float) juce::jlimit (30.0, 300.0, bpm));
}

//==============================================================================
// The POLY bank's guitar profile (the calibration assistant)

void JamRackProcessor::setGuitarProfile (const juce::String& id)
{
    jamrack::GuitarProfile p;
    const bool found = id.isNotEmpty() && jamrack::GuitarProfileStore::load (id, p);
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        guitarProfileId = found ? id : juce::String();
        guitarProfileName = found ? p.name : juce::String();
        guitarProfileMeasured = found ? p.measuredCount() : 0;
    }
    guitar.setProfile (found ? std::make_shared<const midpluck::poly::Profile> (p.data.profile) : nullptr);
}

juce::String JamRackProcessor::getGuitarProfileId() const
{
    std::lock_guard<std::mutex> lock (pathsLock);
    return guitarProfileId;
}

juce::String JamRackProcessor::getGuitarProfileName() const
{
    std::lock_guard<std::mutex> lock (pathsLock);
    return guitarProfileName;
}

int JamRackProcessor::getGuitarProfileMeasured() const
{
    std::lock_guard<std::mutex> lock (pathsLock);
    return guitarProfileMeasured;
}

//==============================================================================
// Module operations (message thread). The rack is "slot k = the k-th card": moving a
// module moves the values of its parameters; the slots touched get a new epoch, so the
// audio thread cuts what they were playing (their notes would belong to another sound).

void JamRackProcessor::resetSlot (int slot, int engine)
{
    for (int p = 0; p < rk::numSlotParams; ++p)
    {
        auto& param = slotParam (slot, p);
        setParamValue (param, param.convertFrom0to1 (param.getDefaultValue()));
    }
    setParamValue (slotParam (slot, rk::pEngine), (float) clampInt (engine, 0, 2));
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        gmFiles[slot].clear();
        sfzFiles[slot].clear();
    }
}

void JamRackProcessor::copySlot (int from, int to)
{
    for (int p = 0; p < rk::numSlotParams; ++p)
    {
        auto& src = slotParam (from, p);
        setParamValue (slotParam (to, p), src.convertFrom0to1 (src.getValue()));
    }
    std::lock_guard<std::mutex> lock (pathsLock);
    gmFiles[to] = gmFiles[from];
    sfzFiles[to] = sfzFiles[from];
}

bool JamRackProcessor::addModule (int engine)
{
    const int n = shared.count.load();
    if (n >= maxModules)
        return false;
    resetSlot (n, engine);
    // js/main.js addInstance: revSend 0.3, and a sound that plays the moment it lands
    setParamValue (slotParam (n, rk::pReverb), 0.3f);
    if (engine == rk::engineGm)
        setParamValue (slotParam (n, rk::pGmSound), (float) gmSuggestion (n));
    else if (engine == rk::engineAnalog)
        selectPreset (n, jamrack::synth::presetIndex ("supersaw"));
    bumpEpoch (n);
    shared.count.store (n + 1, std::memory_order_release);
    wakeResources();
    return true;
}

bool JamRackProcessor::removeModule (int slot)
{
    const int n = shared.count.load();
    if (n <= 1 || slot < 0 || slot >= n)
        return false;
    shared.count.store (n - 1, std::memory_order_release);     // the last slot stops at once
    for (int k = slot; k < n - 1; ++k)
    {
        copySlot (k + 1, k);
        bumpEpoch (k);
    }
    resetSlot (n - 1, rk::engineGm);
    bumpEpoch (n - 1);
    wakeResources();
    return true;
}

bool JamRackProcessor::moveModule (int slot, int delta)
{
    const int n = shared.count.load();
    const int other = slot + delta;
    if (slot < 0 || slot >= n || other < 0 || other >= n || delta == 0)
        return false;
    float a[rk::numSlotParams], b[rk::numSlotParams];
    for (int p = 0; p < rk::numSlotParams; ++p)
    {
        auto& pa = slotParam (slot, p);
        auto& pb = slotParam (other, p);
        a[p] = pa.convertFrom0to1 (pa.getValue());
        b[p] = pb.convertFrom0to1 (pb.getValue());
    }
    for (int p = 0; p < rk::numSlotParams; ++p)
    {
        setParamValue (slotParam (slot, p), b[p]);
        setParamValue (slotParam (other, p), a[p]);
    }
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        std::swap (gmFiles[slot], gmFiles[other]);
        std::swap (sfzFiles[slot], sfzFiles[other]);
    }
    bumpEpoch (slot);
    bumpEpoch (other);
    wakeResources();
    return true;
}

void JamRackProcessor::selectPreset (int slot, int presetIndex)
{
    presetIndex = clampInt (presetIndex, 0, jamrack::synth::numPresets() - 1);
    const auto& pr = jamrack::synth::preset (presetIndex);
    setParamValue (slotParam (slot, rk::pPreset), (float) presetIndex);
    setParamValue (slotParam (slot, rk::pAttack), (float) pr.a);
    setParamValue (slotParam (slot, rk::pDecay), (float) pr.d);
    setParamValue (slotParam (slot, rk::pSustain), (float) pr.s);
    setParamValue (slotParam (slot, rk::pRelease), (float) pr.r);
    setParamValue (slotParam (slot, rk::pCutoff), (float) pr.filterCut);
    setParamValue (slotParam (slot, rk::pReso), (float) pr.filterRes);
}

void JamRackProcessor::setGmFile (int slot, const juce::File& sf2)
{
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        gmFiles[slot] = sf2.getFullPathName();
    }
    setParamValue (slotParam (slot, rk::pGmFont), (float) jamrack::gm::fontFile);
    wakeResources();
}

void JamRackProcessor::setSfzFile (int slot, const juce::File& sfzFile)
{
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        sfzFiles[slot] = sfzFile.getFullPathName();
    }
    setParamValue (slotParam (slot, rk::pSfzBank), (float) rk::sfzFileChoice());
    wakeResources();
}

juce::String JamRackProcessor::getGmFile (int slot) const
{
    std::lock_guard<std::mutex> lock (pathsLock);
    return gmFiles[slot];
}

juce::String JamRackProcessor::getSfzFile (int slot) const
{
    std::lock_guard<std::mutex> lock (pathsLock);
    return sfzFiles[slot];
}

//==============================================================================
// The resource thread: what the modules need, loaded off the audio thread.
void JamRackProcessor::updateResources()
{
    const int serial = resourceSerial.load();
    const int n = clampInt (shared.count.load(), 1, maxModules);
    juce::String folder, gmPaths[numSlots], sfzPaths[numSlots];
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        folder = soundFontFolder;
        for (int s = 0; s < numSlots; ++s)
        {
            gmPaths[s] = gmFiles[s];
            sfzPaths[s] = sfzFiles[s];
        }
    }
    const juce::File dir (folder);
    // the slots in use: the rack's modules, then (the app) the looper tracks' instruments
    const auto inUse = [this, n] (int s)
    {
       #if JAMRACK_WITH_LOOPER
        if (s >= maxModules)
            return slotIsTrackInstrument (s);
       #else
        juce::ignoreUnused (this);
       #endif
        return s < n;
    };

    // GM: the SoundFont each GM module wants (GeneralUser GS always, when present)
    juce::String wanted[gm::maxSlots];
    for (int s = 0; s < numSlots; ++s)
    {
        if (! inUse (s) || readInt (apvts.getRawParameterValue (rk::slotParamId (s, rk::pEngine))) != rk::engineGm)
            continue;
        const int font = clampInt (readInt (apvts.getRawParameterValue (rk::slotParamId (s, rk::pGmFont))), 0, 2);
        wanted[s] = font == gm::fontFile ? gmPaths[s] : soundFontIn (dir, font).getFullPathName();
        if (wanted[s].isEmpty())
            wanted[s] = "(no file)";       // a GM module whose File was never chosen: "missing"
    }
    gmHost.setWanted (wanted, soundFontIn (dir, gm::fontGeneralUser).getFullPathName());

    // SFZ: the bank each SFZ module plays (built-ins embedded, or a file)
    for (int s = 0; s < numSlots; ++s)
    {
        if (! inUse (s) || readInt (apvts.getRawParameterValue (rk::slotParamId (s, rk::pEngine))) != rk::engineSfz)
            continue;
        const int choice = clampInt (readInt (apvts.getRawParameterValue (rk::slotParamId (s, rk::pSfzBank))), 0,
                                     rk::sfzFileChoice());
        const bool builtin = choice < rk::sfzFileChoice();
        const std::string key = builtin ? sfz::Library::builtinKey (choice) : sfzPaths[s].toStdString();
        bool same;
        {
            std::lock_guard<std::mutex> lock (pathsLock);
            same = sfzWantedKey[s] == key;
        }
        if (same)
            continue;
        if (key.empty())
        {
            shared.sfzBank[s].store (nullptr, std::memory_order_release);
            std::lock_guard<std::mutex> lock (pathsLock);
            sfzWantedKey[s] = key;
            sfzError[s] = "no file chosen";
            continue;
        }
        sfzLoading[s].store (true);
        auto bank = builtin ? sfz::Library::instance().loadBuiltin (choice)
                            : sfz::Library::instance().loadFile (juce::File (juce::String (key)));
        {
            std::lock_guard<std::mutex> lock (pathsLock);
            bool kept = false;
            for (const auto& k : keepAlive)
                kept = kept || k == bank;
            if (! kept)
                keepAlive.push_back (bank);
            sfzWantedKey[s] = key;
            sfzError[s] = bank->ok() ? std::string() : bank->error;
        }
        shared.sfzBank[s].store (bank->ok() ? bank.get() : nullptr, std::memory_order_release);
        sfzLoading[s].store (false);
    }

    // master reverb: a new impulse when the decay has rested 180 ms (the web's debounce)
    {
        const double decay = juce::jlimit (0.3, 8.0, (double) pRevDecay->load());
        const auto now = juce::Time::getMillisecondCounter();
        std::lock_guard<std::mutex> lock (masterLock);
        if (std::abs (decay - rack.master.getReverbSeconds()) > 1e-6)
        {
            if (std::abs (decay - requestedReverb) > 1e-6)
            {
                requestedReverb = decay;
                reverbChangedAt = now;
            }
            else if (now - reverbChangedAt >= 180)
            {
                rack.master.requestReverb (decay);
            }
        }
        rack.master.collectGarbage();
    }

    resourceDone.store (serial);
}

bool JamRackProcessor::waitForResources (int timeoutMs)
{
    const auto start = juce::Time::getMillisecondCounter();
    const int serial = ++resourceSerial;
    wakeResources();
    while (resourceDone.load() < serial)
    {
        if ((int) (juce::Time::getMillisecondCounter() - start) > timeoutMs)
            return false;
        juce::Thread::sleep (5);
    }
    const int left = timeoutMs - (int) (juce::Time::getMillisecondCounter() - start);
    return gmHost.waitUntilReady (juce::jmax (0, left));
}

JamRackProcessor::ModuleStatus JamRackProcessor::getModuleStatus (int slot) const
{
    // short texts for the card, the whole story in the tooltip
    ModuleStatus st;
    const juce::String ellipsis (juce::CharPointer_UTF8 ("\xe2\x80\xa6"));
    const int engine = readInt (apvts.getRawParameterValue (rk::slotParamId (slot, rk::pEngine)));
    if (engine == rk::engineAnalog)
    {
        st.text = "ready";
        st.detail = "ANALOG: the JAMRACK synth, preset " + slotParam (slot, rk::pPreset).getCurrentValueAsText() + ".";
        return st;
    }
    if (engine == rk::engineGm)
    {
        const int font = juce::jlimit (0, 2, readInt (apvts.getRawParameterValue (rk::slotParamId (slot, rk::pGmFont))));
        juce::String file;
        {
            std::lock_guard<std::mutex> lock (pathsLock);
            file = font == gm::fontFile ? gmFiles[slot] : soundFontIn (juce::File (soundFontFolder), font).getFullPathName();
        }
        using S = gm::GmHost::Status;
        switch (gmHost.slotStatus (slot))
        {
            case S::loading:     st.text = "loading" + ellipsis; st.busy = true; st.detail = "Loading " + file; break;
            case S::ready:       st.text = "ready"; st.detail = "GM (FluidSynth): " + file; break;
            case S::missing:
                st.text = "missing";
                st.warning = true;
                st.detail = file.isEmpty() || file == "(no file)"
                              ? juce::String ("No SoundFont file chosen: click ... to load a .sf2.")
                              : file + " not found. Set the SoundFont folder (bottom of the window) or load a .sf2 (...).";
                break;
            case S::failed:
                st.text = "unreadable";
                st.warning = true;
                st.detail = gm::fluidLibraryAvailable() ? file + " could not be loaded as a SoundFont."
                                                        : juce::String ("The FluidSynth library is missing from the plugin's folder: install JamRack again.");
                break;
            case S::rateTooHigh: st.text = "96 kHz max"; st.warning = true; st.detail = "FluidSynth renders up to 96 kHz: GM is silent at this rate."; break;
            case S::none:
            default:             st.text = ellipsis; st.busy = true; break;
        }
        return st;
    }
    if (sfzLoading[slot].load())
    {
        st.text = "loading" + ellipsis;
        st.busy = true;
        return st;
    }
    std::lock_guard<std::mutex> lock (pathsLock);
    if (! sfzError[slot].empty())
    {
        st.text = sfzError[slot] == "file not found" ? "missing" : "error";
        st.warning = true;
        st.detail = "SFZ: " + juce::String (sfzError[slot]) + (sfzFiles[slot].isNotEmpty() ? " (" + sfzFiles[slot] + ")" : juce::String());
    }
    else if (const auto* bank = shared.sfzBank[slot].load())
    {
        st.text = juce::String ((int) bank->inst.regions.size()) + " regions";
        st.detail = "SFZ: " + juce::String (bank->name) + ", " + juce::String ((int) bank->inst.regions.size()) + " regions, "
                  + juce::String ((int) bank->samples.size()) + " samples ("
                  + juce::String ((double) bank->bytes() / (1024.0 * 1024.0), 1) + " MB)"
                  + (bank->missingSamples > 0 ? ", " + juce::String (bank->missingSamples) + " regions without their sample" : juce::String())
                  + ".";
    }
    else
    {
        st.text = ellipsis;
        st.busy = true;
    }
    return st;
}

//==============================================================================
void JamRackProcessor::handleNoteOn (juce::MidiKeyboardState*, int channel, int note, float velocity)
{
    int s1, n1, s2, n2;
    keyboardFifo.prepareToWrite (1, s1, n1, s2, n2);
    if (n1 + n2 == 0)
        return;
    auto& e = keyboardEvents[n1 > 0 ? s1 : s2];
    e.pos = 0;
    e.size = 3;
    e.data[0] = (juce::uint8) (0x90 | ((channel - 1) & 0x0F));
    e.data[1] = (juce::uint8) (note & 0x7F);
    e.data[2] = (juce::uint8) juce::jlimit (1, 127, juce::roundToInt (velocity * 127.0f));
    keyboardFifo.finishedWrite (1);
}

void JamRackProcessor::sendKeyboardController (int controller, int value)
{
    int s1, n1, s2, n2;
    keyboardFifo.prepareToWrite (1, s1, n1, s2, n2);
    if (n1 + n2 == 0)
        return;
    auto& e = keyboardEvents[n1 > 0 ? s1 : s2];
    e.pos = 0;
    e.size = 3;
    e.data[0] = (juce::uint8) 0xB0;
    e.data[1] = (juce::uint8) (controller & 0x7F);
    e.data[2] = (juce::uint8) juce::jlimit (0, 127, value);
    keyboardFifo.finishedWrite (1);
}

void JamRackProcessor::handleNoteOff (juce::MidiKeyboardState*, int channel, int note, float)
{
    int s1, n1, s2, n2;
    keyboardFifo.prepareToWrite (1, s1, n1, s2, n2);
    if (n1 + n2 == 0)
        return;
    auto& e = keyboardEvents[n1 > 0 ? s1 : s2];
    e.pos = 0;
    e.size = 3;
    e.data[0] = (juce::uint8) (0x80 | ((channel - 1) & 0x0F));
    e.data[1] = (juce::uint8) (note & 0x7F);
    e.data[2] = 0;
    keyboardFifo.finishedWrite (1);
}

//==============================================================================
void JamRackProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const double rate = sampleRate > 0 ? sampleRate : 48000.0;
    currentRate = rate;
    guitar.prepare (rate, samplesPerBlock);

    chunkSize = clampInt (samplesPerBlock > 0 ? samplesPerBlock : chunk, 16, chunk);
    {
        std::lock_guard<std::mutex> lock (masterLock);
        rack.prepare (rate, chunkSize);
        requestedReverb = rack.master.getReverbSeconds();
    }
    gmHost.prepare (rate);
   #if JAMRACK_WITH_LOOPER
    looper->prepare (rate, chunkSize);
   #endif
    wakeResources();
    if (isNonRealtime())
        waitForResources (30000);     // an offline render starts with every sound loaded

    soundWasOn = pSound->load (std::memory_order_relaxed) >= 0.5f;
    rack.master.setOutputGain (soundWasOn ? jamrack::params::dbToGain (pLevel->load (std::memory_order_relaxed)) : 0.0);
    rackStopPending.store (false, std::memory_order_release);

    dryGain.reset (rate, 0.02);
    dryGain.setCurrentAndTargetValue (juce::jlimit (0.0f, 1.0f, pDry->load (std::memory_order_relaxed)));

    midiOutWasOn = pMidiOut->load (std::memory_order_relaxed) >= 0.5f;
    forwarded.clear();
    // the safety limiter's look-ahead is the plugin's only latency (the same whether it is on or off)
    limiter.prepare (rate);
    limiter.setEnabled (pLimiter->load (std::memory_order_relaxed) >= 0.5f);
    limiter.setCeilingDb (pCeiling->load (std::memory_order_relaxed));
    setLatencySamples (limiter.latencySamples());
    guitarHeld.reset();
   #if JAMRACK_WITH_LOOPER
    recL.assign ((size_t) juce::jmax (8192, samplesPerBlock), 0.0f);
    recR.assign ((size_t) juce::jmax (8192, samplesPerBlock), 0.0f);
   #endif
}

void JamRackProcessor::releaseResources()
{
    guitar.requestReset();
    rackStopPending.store (true, std::memory_order_release);
}

void JamRackProcessor::reset()
{
    guitar.requestReset();
    rackStopPending.store (true, std::memory_order_release);
    limiterResetPending.store (true, std::memory_order_release);
}

bool JamRackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    const bool inOk = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo()
                   || (isInstrument && in.isDisabled());
    const bool outOk = out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo();
    return inOk && outOk;
}

//==============================================================================
void JamRackProcessor::forwardRelease (juce::MidiBuffer& midi, int at) noexcept
{
    forwarded.releaseAll ([&midi, at] (int note, int channel)
    {
        midi.addEvent (juce::MidiMessage::noteOff (channel, note), at);
    });
}

// The rack over the block, in chunks of `chunkSize` samples. withEvents: the notes of
// `events` (the guitar's and the keyboard's, already in the output buffer) reach the rack
// at their sample; note-ons are skipped while SOUND is off. addToBuffer (BYPASS): the
// rack's tail is added to the buffer (the guitar passes); otherwise the output is written:
// rack + DRY x guitar (the buffer is in-place: the dry input is copied first).
void JamRackProcessor::renderRack (juce::AudioBuffer<float>& buffer, const juce::MidiBuffer& events, int n,
                                   bool withEvents, bool addToBuffer, bool soundOn) noexcept
{
    int numEvents = 0;
    if (withEvents)
        for (const auto meta : events)
        {
            if (meta.numBytes < 1 || meta.numBytes > 3)
                continue;
            const int type = meta.data[0] & 0xF0;
            const bool isNoteOn = type == 0x90 && meta.numBytes == 3 && meta.data[2] > 0;
            if (! soundOn && isNoteOn)
                continue;
            if (numEvents >= maxRackEvents)
            {
                synthMeters.midiInOverflow.fetch_add (1, std::memory_order_relaxed);
                break;
            }
            auto& e = rackEvents[numEvents];
            e.size = meta.numBytes;
            for (int i = 0; i < meta.numBytes; ++i)
                e.data[i] = meta.data[i];
            rackEventPos[numEvents] = juce::jlimit (0, juce::jmax (0, n - 1), meta.samplePosition);
            ++numEvents;
        }

    const bool render = soundOn || ! rack.isSilent() || numEvents > 0;
    const int numCh = buffer.getNumChannels();
    int ei = 0;
    for (int from = 0; from < n;)
    {
        const int len = juce::jmin (chunkSize, n - from);

        // the dry guitar first (the buffer is in-place); the app's looper records it (AUDIO IN)
        if (! addToBuffer || hasLooper)
        {
            if (nIn > 0 && numCh > 0)
            {
                const float* inL = buffer.getReadPointer (0, from);
                const float* inR = (nIn > 1 && numCh > 1) ? buffer.getReadPointer (1, from) : inL;
                for (int i = 0; i < len; ++i)
                {
                    // a NaN / Inf from a device before us stays out of the output
                    dryL[i] = std::isfinite (inL[i]) ? inL[i] : 0.0f;
                    dryR[i] = std::isfinite (inR[i]) ? inR[i] : 0.0f;
                }
            }
            else
            {
                juce::FloatVectorOperations::clear (dryL, len);
                juce::FloatVectorOperations::clear (dryR, len);
            }
        }

        if (render)
        {
           #if JAMRACK_WITH_LOOPER
            looper->setLiveInput (dryL, dryR);
           #endif
            const int e0 = ei;
            while (ei < numEvents && rackEventPos[ei] < from + len)
            {
                rackEvents[ei].offset = rackEventPos[ei] - from;
                ++ei;
            }
            rack.render (rackEvents + e0, ei - e0, synL, synR, len);
            for (int i = 0; i < len; ++i)
                blockPeak = juce::jmax (blockPeak, std::abs (synL[i]), std::abs (synR[i]));
        }
        else
        {
            juce::FloatVectorOperations::clear (synL, len);
            juce::FloatVectorOperations::clear (synR, len);
        }

        if (addToBuffer)
        {
            if (render)
                for (int ch = 0; ch < juce::jmin (2, nOut, numCh); ++ch)
                    buffer.addFrom (ch, from, ch == 0 ? synL : synR, len);
           #if JAMRACK_WITH_LOOPER
            addLooperOutput (buffer, from, len);
           #endif
        }
        else
        {
            float* outL = nOut > 0 && numCh > 0 ? buffer.getWritePointer (0, from) : nullptr;
            float* outR = nOut > 1 && numCh > 1 ? buffer.getWritePointer (1, from) : nullptr;
            for (int i = 0; i < len; ++i)
            {
                const float dg = dryGain.getNextValue();
                const float l = synL[i] + dg * dryL[i];
                const float r = synR[i] + dg * dryR[i];
                if (outR != nullptr)
                {
                    outL[i] = l;
                    outR[i] = r;
                }
                else if (outL != nullptr)
                {
                    outL[i] = 0.5f * (l + r);
                }
            }
           #if JAMRACK_WITH_LOOPER
            addLooperOutput (buffer, from, len);
           #endif
        }
        from += len;
    }
}

void JamRackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
   #if JAMRACK_WITH_LOOPER && (JUCE_LINUX || JUCE_MAC)
    // Linux and macOS app: the block's MIDI output also goes to the virtual port, whichever return ends the block
    struct ExtraMidiSend
    {
        juce::MidiOutput* out;
        const juce::MidiBuffer& events;
        ~ExtraMidiSend()
        {
            if (out != nullptr && ! events.isEmpty())
                out->sendBlockOfMessagesNow (events);
        }
    } const extraMidiSend { extraMidiOutput.load (std::memory_order_acquire), midi };
   #endif
    const int n = buffer.getNumSamples();
    nIn = getTotalNumInputChannels();
    nOut = getTotalNumOutputChannels();
    blockPeak = 0.0f;

    if (rackStopPending.exchange (false, std::memory_order_acq_rel))
        rack.hardStop();

    // 0. Inst / app: the host's MIDI (a keyboard) is kept aside; the buffer becomes our output
    incomingCount = 0;
    if (takesMidiIn)
    {
        for (const auto meta : midi)
        {
            if (meta.numBytes < 1 || meta.numBytes > 3)
                continue;   // sysex and meta events: not forwarded
            if (incomingCount >= maxIncoming)
            {
                synthMeters.midiInOverflow.fetch_add (1, std::memory_order_relaxed);
                break;
            }
           #if JAMRACK_WITH_LOOPER
            // a footswitch bound to a looper action (MIDI LEARN) goes no further
            if (looper->handleMidi (meta.data, meta.numBytes, juce::jlimit (0, juce::jmax (0, n - 1), meta.samplePosition)))
                continue;
           #endif
            auto& e = incoming[incomingCount++];
            e.pos = juce::jlimit (0, juce::jmax (0, n - 1), meta.samplePosition);
            e.size = meta.numBytes;
            for (int i = 0; i < meta.numBytes; ++i)
                e.data[i] = meta.data[i];
        }
        // the app's on-screen keyboard
        int s1, n1, s2, n2;
        keyboardFifo.prepareToRead (keyboardFifo.getNumReady(), s1, n1, s2, n2);
        for (int k = 0; k < n1 + n2; ++k)
            if (incomingCount < maxIncoming)
                incoming[incomingCount++] = keyboardEvents[k < n1 ? s1 + k : s2 + (k - n1)];
        keyboardFifo.finishedRead (n1 + n2);
    }
    midi.clear();

    // 1. the guitar -> MIDI stage, exactly MidPluck's (channel 0 of the input)
    const float* in = (nIn > 0 && buffer.getNumChannels() > 0) ? buffer.getReadPointer (0) : nullptr;
    const bool bypassed = guitar.process (in, n, midi);
    // EVEN: every guitar note at one velocity (sound and MIDI out); the notes it holds (the display)
    applyEvenAndWatch (midi);
   #if JAMRACK_WITH_LOOPER
    recFilled = false;
   #endif

    // 2. the rack's block start: the host's tempo (plugins) or TEMPO (app), BEND RANGE
    double hostBpm = 0.0;
    if (wrapperType != wrapperType_Standalone)
        if (auto* ph = getPlayHead())
            if (const auto pos = ph->getPosition())
                if (const auto bpm = pos->getBpm())
                    hostBpm = *bpm;
    const int range = midpluck::params::rangeSemis[clampInt (readInt (pRange), 0, 3)];
   #if JAMRACK_WITH_LOOPER
    looper->beginBlock (n, hostBpm);       // before the rack: it decides where the live notes go
   #endif
    rack.beginBlock (hostBpm, range);

    const bool soundOn = pSound->load (std::memory_order_relaxed) >= 0.5f;
    const bool midiOutOn = pMidiOut->load (std::memory_order_relaxed) >= 0.5f;

    if (bypassed)
    {
        // BYPASS: the input passes unchanged, no MIDI; the rack fades out (6 ms)
        if (! wasBypassed)
        {
            rack.hardStop();
            if (midiOutWasOn)
                forwardRelease (midi, 0);
            else
                forwarded.clear();
            if (! midiOutWasOn)
                midi.clear();   // the guitar's bypass flush: the host had nothing held
            wasBypassed = true;
        }
        if (nIn == 0)
            buffer.clear();
        else if (nOut > 1 && nIn == 1 && buffer.getNumChannels() > 1)
            buffer.copyFrom (1, 0, buffer, 0, 0, n);
        if (! rack.isSilent())
            renderRack (buffer, midi, n, false, true, false);
        finishOutput (buffer, n);
        synthMeters.voices.store (rack.meters.totalVoices.load (std::memory_order_relaxed), std::memory_order_relaxed);
        synthMeters.peakDb.store (-200.0f, std::memory_order_relaxed);
       #if JAMRACK_WITH_LOOPER
        looper->endBlock (n);
       #endif
        return;
    }
    wasBypassed = false;

    // 3. Inst / app: the keyboard's events go out after the guitar's (same sample: after)
    for (int i = 0; i < incomingCount; ++i)
    {
        const auto& e = incoming[i];
        midi.addEvent (e.data, e.size, e.pos);
        const int type = e.data[0] & 0xF0, channel = (e.data[0] & 0x0F) + 1;
        if (type == 0x90 && e.size == 3 && e.data[2] > 0)
        {
            forwarded.add (e.data[1] & 0x7F, channel);
            synthMeters.notesIn.fetch_add (1, std::memory_order_relaxed);
        }
        else if ((type == 0x80 || type == 0x90) && e.size == 3)
        {
            forwarded.remove (e.data[1] & 0x7F);
        }
    }

    // 4. SOUND / SYNTH LEVEL: the rack glides to its gain; SOUND off fades it out
    if (soundOn != soundWasOn)
    {
        if (! soundOn)
            rack.hardStop();
        soundWasOn = soundOn;
    }
    rack.master.setOutputGain (soundOn ? jamrack::params::dbToGain (pLevel->load (std::memory_order_relaxed)) : 0.0);
    dryGain.setTargetValue (juce::jlimit (0.0f, 1.0f, pDry->load (std::memory_order_relaxed)));

    // 5. audio: the rack follows the MIDI at its sample (guitar and keyboard alike)
    renderRack (buffer, midi, n, true, false, soundOn);
    // channels beyond the stereo pair (none in the supported layouts) stay silent
    for (int ch = 2; ch < juce::jmin (nOut, buffer.getNumChannels()); ++ch)
        buffer.clear (ch, 0, n);
    // the safety limiter: everything that reaches the outputs (rack, DRY, looper, click)
    finishOutput (buffer, n);

    // 6. MIDI OUT off: nothing reaches the host; what it held is released once
    if (! midiOutOn)
    {
        midi.clear();
        if (midiOutWasOn)
        {
            guitar.sendReleaseOfHeld (midi, 0);
            forwardRelease (midi, 0);
        }
        forwarded.clear();
    }
    midiOutWasOn = midiOutOn;

    synthMeters.voices.store (rack.meters.totalVoices.load (std::memory_order_relaxed), std::memory_order_relaxed);
    synthMeters.peakDb.store (blockPeak > 0.0f ? 20.0f * std::log10 (blockPeak) : -200.0f, std::memory_order_relaxed);
   #if JAMRACK_WITH_LOOPER
    looper->endBlock (n);
   #endif
}

//==============================================================================
// EVEN and the display's notes: the guitar's events only (they are the whole buffer here)
void JamRackProcessor::applyEvenAndWatch (juce::MidiBuffer& midi) noexcept
{
    const bool even = pEven->load (std::memory_order_relaxed) >= 0.5f;
    const auto vel = (juce::uint8) clampInt (readInt (pEvenVel), 1, 127);
    for (const auto meta : midi)
    {
        if (meta.numBytes != 3)
            continue;
        auto* d = const_cast<juce::uint8*> (meta.data);     // our own buffer, edited in place
        const int type = d[0] & 0xF0;
        if (type == 0x90 && d[2] > 0)
        {
            if (even)
                d[2] = vel;
            guitarHeld.set (d[1] & 0x7F, true);
        }
        else if (type == 0x80 || type == 0x90)
        {
            guitarHeld.set (d[1] & 0x7F, false);
        }
        else if (type == 0xB0 && (d[1] == 120 || d[1] == 123))
        {
            guitarHeld.reset();
        }
    }
    guitarNotes[0].store (guitarHeld.word (0), std::memory_order_relaxed);
    guitarNotes[1].store (guitarHeld.word (1), std::memory_order_relaxed);
}

// The safety limiter over the output (in place); in the app, the WAV recorder gets the same
// signal without the metronome's click (the "aux" stream of the limiter).
void JamRackProcessor::finishOutput (juce::AudioBuffer<float>& buffer, int n) noexcept
{
    if (limiterResetPending.exchange (false, std::memory_order_acq_rel))
        limiter.reset();
    limiter.setEnabled (pLimiter->load (std::memory_order_relaxed) >= 0.5f);
    limiter.setCeilingDb (pCeiling->load (std::memory_order_relaxed));
    const int numCh = buffer.getNumChannels();
    if (nOut <= 0 || numCh <= 0 || n <= 0)
        return;
    float* outL = buffer.getWritePointer (0);
    float* outR = (nOut > 1 && numCh > 1) ? buffer.getWritePointer (1) : outL;
   #if JAMRACK_WITH_LOOPER
    if (n <= (int) recL.size())
    {
        if (! recFilled)
        {
            std::memcpy (recL.data(), outL, sizeof (float) * (size_t) n);
            std::memcpy (recR.data(), outR, sizeof (float) * (size_t) n);
        }
        limiter.process (outL, outR, recL.data(), recR.data(), n);
        looper->recorder.push (recL.data(), recR.data(), n);
        return;
    }
    limiter.process (outL, outR, nullptr, nullptr, n);
    looper->recorder.push (outL, outR, n);
   #else
    limiter.process (outL, outR, nullptr, nullptr, n);
   #endif
}

#if JAMRACK_WITH_LOOPER
bool JamRackProcessor::slotIsTrackInstrument (int slot) const
{
    const int k = slot - maxModules;
    if (k < 0 || k >= jamrack::rack::numTracks)
        return false;
    const auto* p = apvts.getRawParameterValue (jamrack::looper::params::trackParamId (k, jamrack::looper::params::tSrc));
    return p != nullptr && p->load() < 0.5f;
}

// The app: the output of this chunk (rack + DRY, already in the buffer) goes to the WAV
// recorder, then the metronome's click is added (never recorded, never in a loop).
void JamRackProcessor::addLooperOutput (juce::AudioBuffer<float>& buffer, int from, int len) noexcept
{
    const int numCh = buffer.getNumChannels();
    if (nOut <= 0 || numCh <= 0)
        return;
    float* outL = buffer.getWritePointer (0, from);
    float* outR = (nOut > 1 && numCh > 1) ? buffer.getWritePointer (1, from) : outL;
    // what the WAV recorder gets: the output without the click (limited later with it)
    if (from + len <= (int) recL.size())
    {
        std::memcpy (recL.data() + from, outL, sizeof (float) * (size_t) len);
        std::memcpy (recR.data() + from, outR, sizeof (float) * (size_t) len);
        recFilled = true;
    }
    int clickN = 0;
    if (const float* cl = looper->takeClickL (clickN); cl != nullptr && clickN == len)
    {
        juce::FloatVectorOperations::add (outL, cl, len);
        if (outR != outL)
            juce::FloatVectorOperations::add (outR, looper->clickRight(), len);
    }
}
#endif

//==============================================================================
juce::AudioProcessorEditor* JamRackProcessor::createEditor()
{
    return new JamRackEditor (*this);
}

void JamRackProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    juce::ValueTree rackTree ("RACK");
    rackTree.setProperty ("version", 2, nullptr);
    rackTree.setProperty ("count", shared.count.load(), nullptr);
    {
        std::lock_guard<std::mutex> lock (pathsLock);
        for (int s = 0; s < numSlots; ++s)
        {
            juce::ValueTree slot ("SLOT");
            slot.setProperty ("index", s, nullptr);
            slot.setProperty ("gmFile", gmFiles[s], nullptr);
            slot.setProperty ("sfzFile", sfzFiles[s], nullptr);
            rackTree.appendChild (slot, nullptr);
        }
    }
    if (auto old = state.getChildWithName ("RACK"); old.isValid())
        state.removeChild (old, nullptr);
    state.appendChild (rackTree, nullptr);
   #if JAMRACK_WITH_LOOPER
    if (auto old = state.getChildWithName ("LOOPER"); old.isValid())
        state.removeChild (old, nullptr);
    state.appendChild (looper->saveState(), nullptr);
   #endif
    // 29 October 2026: the POLY bank's guitar profile (the id of a saved profile, GuitarProfiles.h)
    if (auto old = state.getChildWithName ("GUITAR"); old.isValid())
        state.removeChild (old, nullptr);
    if (const auto id = getGuitarProfileId(); id.isNotEmpty())
    {
        juce::ValueTree g ("GUITAR");
        g.setProperty ("profile", id, nullptr);
        state.appendChild (g, nullptr);
    }
    // 0.3.1: the plugin window's size (the app's window keeps its own)
    if (auto old = state.getChildWithName ("UI"); old.isValid())
        state.removeChild (old, nullptr);
    if (editorWidth.load() > 0 && editorHeight.load() > 0)
    {
        juce::ValueTree ui ("UI");
        ui.setProperty ("editorWidth", editorWidth.load(), nullptr);
        ui.setProperty ("editorHeight", editorHeight.load(), nullptr);
        state.appendChild (ui, nullptr);
    }
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void JamRackProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType()))
        return;

    int count = 1;
    juce::String gm[numSlots], sf[numSlots];
    if (auto* rackXml = xml->getChildByName ("RACK"))
    {
        count = clampInt (rackXml->getIntAttribute ("count", 1), 1, maxModules);
        for (auto* slot : rackXml->getChildWithTagNameIterator ("SLOT"))
        {
            const int s = slot->getIntAttribute ("index", -1);
            if (s >= 0 && s < numSlots)
            {
                gm[s] = slot->getStringAttribute ("gmFile");
                sf[s] = slot->getStringAttribute ("sfzFile");
            }
        }
    }
    else
    {
        // a 0.1.0 prototype state: one ANALOG module with its old preset, its envelope and
        // filter, and no reverb or delay (0.1.0 had none)
        int presetIndex = 0;
        if (auto* old = xml->getChildByAttribute ("id", jamrack::params::id::legacyPreset))
        {
            presetIndex = clampInt ((int) std::lround (old->getDoubleAttribute ("value", 0.0)), 0,
                                    jamrack::synth::numPresets() - 1);
            xml->removeChildElement (old, true);
        }
        const auto& pr = jamrack::synth::preset (presetIndex);
        setXmlParam (*xml, rk::slotParamId (0, rk::pEngine), rk::engineAnalog);
        setXmlParam (*xml, rk::slotParamId (0, rk::pPreset), presetIndex);
        setXmlParam (*xml, rk::slotParamId (0, rk::pAttack), pr.a);
        setXmlParam (*xml, rk::slotParamId (0, rk::pDecay), pr.d);
        setXmlParam (*xml, rk::slotParamId (0, rk::pSustain), pr.s);
        setXmlParam (*xml, rk::slotParamId (0, rk::pRelease), pr.r);
        setXmlParam (*xml, rk::slotParamId (0, rk::pCutoff), pr.filterCut);
        setXmlParam (*xml, rk::slotParamId (0, rk::pReso), pr.filterRes);
        setXmlParam (*xml, rk::slotParamId (0, rk::pReverb), 0.0);
        setXmlParam (*xml, rk::slotParamId (0, rk::pDelay), 0.0);
    }
    if (auto* r = xml->getChildByName ("RACK"))
        xml->removeChildElement (r, true);
    juce::String profileId;
    if (auto* g = xml->getChildByName ("GUITAR"))
    {
        profileId = g->getStringAttribute ("profile");
        xml->removeChildElement (g, true);
    }
    if (auto* ui = xml->getChildByName ("UI"))
    {
        const int w = ui->getIntAttribute ("editorWidth"), h = ui->getIntAttribute ("editorHeight");
        if (w > 0 && h > 0)
        {
            editorWidth.store (w);
            editorHeight.store (h);
        }
        xml->removeChildElement (ui, true);
    }
   #if JAMRACK_WITH_LOOPER
    juce::ValueTree looperTree;
    if (auto* l = xml->getChildByName ("LOOPER"))
    {
        looperTree = juce::ValueTree::fromXml (*l);
        xml->removeChildElement (l, true);
    }
   #endif

    // a parameter missing from an older state loads with its default, whatever the
    // instance held before (as MidPluckProcessor::setStateInformation)
    for (auto* p : getParameters())
        if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
            if (xml->getChildByAttribute ("id", rp->paramID) == nullptr)
            {
                auto* child = xml->createNewChildElement ("PARAM");
                child->setAttribute ("id", rp->paramID);
                child->setAttribute ("value", (double) rp->convertFrom0to1 (rp->getDefaultValue()));
            }
    apvts.replaceState (juce::ValueTree::fromXml (*xml));

    {
        std::lock_guard<std::mutex> lock (pathsLock);
        for (int s = 0; s < numSlots; ++s)
        {
            gmFiles[s] = gm[s];
            sfzFiles[s] = sf[s];
        }
    }
    shared.count.store (count, std::memory_order_release);
    for (int s = 0; s < numSlots; ++s)
        bumpEpoch (s);
    if (profileId != getGuitarProfileId())
        setGuitarProfile (profileId);
   #if JAMRACK_WITH_LOOPER
    looper->loadState (looperTree);
   #endif

    // bools keep the raw value a host sent (0.54 = on): snap them (pluginval, strictness 10)
    for (auto* p : getParameters())
        if (auto* b = dynamic_cast<juce::AudioParameterBool*> (p))
        {
            const float v = b->get() ? 1.0f : 0.0f;
            if (p->getValue() != v)
                p->setValueNotifyingHost (v);
        }
    wakeResources();
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new JamRackProcessor();
}
