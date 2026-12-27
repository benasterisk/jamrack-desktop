// JamRack SFZ engine, part 2: a loaded SFZ instrument (js/audio/sfz/loader.js):
// the parsed regions plus every sample decoded to float at its file's own
// sample rate (the player resamples; offsets and loop points stay in file
// frames, so the Web Audio resampling trap of the JavaScript cannot happen).
//
// Sources:
//   - the three built-in banks of the web app (sfz/808, sfz/analog-drums,
//     sfz/basses, about 1.2 MB of OGG), EMBEDDED in the plugins and the app as
//     binary data (CMake target jamrack_sfz_banks): they work on any machine,
//     nothing to install next to the plugin;
//   - any .sfz file on disk ("Load .sfz..."), with its #include files and its
//     samples (WAV with smpl loop points, FLAC, OGG, AIFF: the formats JUCE reads).
// Everything is decoded at load (no streaming as on the web): fine for the
// built-ins (a few MB), slow for a huge third-party bank.
//
// Banks are shared by every module and every plugin instance of the process
// (SfzLibrary keeps weak references); a module keeps its bank alive through a
// std::shared_ptr held on the message thread, the audio thread only sees a raw
// pointer (see rack/Rack.h for the hand-over).
//
// Loading runs on a background thread (never the audio thread): file I/O and
// allocations.
#pragma once

#include "SfzParser.h"

#include <juce_core/juce_core.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace jamrack::sfz
{
    struct Sample
    {
        std::vector<float> left, right;    // right empty for a mono file
        long long length = 0;              // frames
        double rate = 44100.0;             // the file's sample rate
        bool hasLoop = false;              // a WAV smpl loop
        long long loopStart = 0, loopEnd = 0;
        bool stereo() const noexcept { return ! right.empty(); }
    };

    class Bank
    {
    public:
        std::string key;                   // "builtin:tr808" or the .sfz file path
        std::string name;                  // shown in the module card
        Instrument inst;
        std::vector<Sample> samples;
        std::string error;                 // non-empty: unusable (shown to the user)
        int missingSamples = 0;            // regions whose sample failed to load (skipped)

        bool ok() const noexcept { return error.empty() && ! inst.regions.empty(); }
        size_t bytes() const noexcept;
    };

    /** The web app's built-in SFZ instruments (js/data/sfz-banks.js), in its order. */
    struct BuiltinBank { const char* id; const char* name; const char* folder; const char* file; };
    int numBuiltinBanks() noexcept;
    const BuiltinBank& builtinBank (int index) noexcept;

    /** Process-wide cache of loaded banks (message / loader threads only). */
    class Library
    {
    public:
        static Library& instance();

        /** The bank already loaded under this key, or nullptr. */
        std::shared_ptr<const Bank> find (const std::string& key);

        /** Loads (or returns the cached) built-in bank `index`. Blocking: call it on a loader thread. */
        std::shared_ptr<const Bank> loadBuiltin (int index);

        /** Loads (or returns the cached) bank of an .sfz file. Blocking. */
        std::shared_ptr<const Bank> loadFile (const juce::File& sfzFile);

        static std::string builtinKey (int index);

    private:
        std::mutex mutex;
        std::vector<std::pair<std::string, std::weak_ptr<const Bank>>> cache;
    };
}
