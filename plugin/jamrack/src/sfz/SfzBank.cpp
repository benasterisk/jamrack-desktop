#include "SfzBank.h"

#include "JamRackSfzBanks.h"     // generated: the built-in banks (plugin/CMakeLists.txt, jamrack_sfz_banks)

#include <juce_audio_formats/juce_audio_formats.h>

#include <map>

namespace jamrack::sfz
{
    namespace
    {
        // js/data/sfz-banks.js (same ids, names and files)
        const BuiltinBank builtins[] = {
            { "tr808",       "808 Kit",      "808",          "808.sfz" },
            { "analogdrums", "Analog Drums", "analog-drums", "analog-drums.sfz" },
            { "basses",      "Synth Basses", "basses",       "basses.sfz" },
        };

        /** The embedded files, by their path in sfz/ ("808/samples/kick.ogg"). The build
         *  stores them flattened with "__" for "/" (BinaryData keeps the original name). */
        const std::map<std::string, std::pair<const char*, int>>& embedded()
        {
            static const std::map<std::string, std::pair<const char*, int>> files = []
            {
                std::map<std::string, std::pair<const char*, int>> m;
                for (int i = 0; i < JamRackSfzBanks::namedResourceListSize; ++i)
                {
                    const char* resource = JamRackSfzBanks::namedResourceList[i];
                    std::string name = JamRackSfzBanks::getNamedResourceOriginalFilename (resource);
                    for (size_t at = name.find ("__"); at != std::string::npos; at = name.find ("__", at + 1))
                        name.replace (at, 2, "/");
                    int size = 0;
                    if (const char* data = JamRackSfzBanks::getNamedResource (resource, size))
                        m[name] = { data, size };
                }
                return m;
            }();
            return files;
        }

        /** Decodes one audio file (any format JUCE reads) into a Sample. */
        bool decode (std::unique_ptr<juce::InputStream> stream, Sample& out, std::string& why)
        {
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (std::move (stream)));
            if (reader == nullptr)
            {
                why = "unreadable audio";
                return false;
            }
            const auto frames = (long long) reader->lengthInSamples;
            if (frames <= 0 || frames > (long long) 1 << 31)
            {
                why = "empty or too long";
                return false;
            }
            const int channels = juce::jlimit (1, 2, (int) reader->numChannels);
            juce::AudioBuffer<float> buf (channels, (int) frames);
            reader->read (&buf, 0, (int) frames, 0, true, channels > 1);
            out.length = frames;
            out.rate = reader->sampleRate > 0 ? reader->sampleRate : 44100.0;
            out.left.assign (buf.getReadPointer (0), buf.getReadPointer (0) + frames);
            if (channels > 1)
                out.right.assign (buf.getReadPointer (1), buf.getReadPointer (1) + frames);
            // a WAV "smpl" chunk: JUCE's WAV reader reports it in the metadata
            const auto& meta = reader->metadataValues;
            if (meta.getValue ("NumSampleLoops", "0").getIntValue() > 0)
            {
                const long long ls = meta.getValue ("Loop0Start", "0").getLargeIntValue();
                const long long le = meta.getValue ("Loop0End", "0").getLargeIntValue();
                if (le > ls)
                {
                    out.hasLoop = true;
                    out.loopStart = ls;
                    out.loopEnd = le;
                }
            }
            return true;
        }

        /** Inlines #include "file" (relative to the including file), 8 levels deep at most;
         *  a missing include is replaced by nothing (as loader.js). */
        std::string inlineIncludes (const std::string& text, const std::function<std::string (const std::string&, int)>& fetch,
                                    int depth)
        {
            if (depth >= 8 || text.find ("#include") == std::string::npos)
                return text;
            std::string out;
            size_t from = 0;
            for (;;)
            {
                const size_t at = text.find ("#include", from);
                if (at == std::string::npos) { out += text.substr (from); break; }
                const size_t q0 = text.find ('"', at + 8);
                const size_t q1 = q0 == std::string::npos ? std::string::npos : text.find ('"', q0 + 1);
                const size_t eol = text.find ('\n', at);
                if (q1 == std::string::npos || (eol != std::string::npos && q1 > eol))
                {
                    out += text.substr (from, at + 8 - from);
                    from = at + 8;
                    continue;
                }
                out += text.substr (from, at - from);
                std::string path = text.substr (q0 + 1, q1 - q0 - 1);
                for (auto& c : path) if (c == '\\') c = '/';
                out += fetch (path, depth + 1);
                from = q1 + 1;
            }
            return out;
        }

        /** Parses `text`, then loads each distinct sample through `open` (a path relative
         *  to the .sfz, forward slashes). Regions without a sample are dropped. */
        std::shared_ptr<Bank> build (const std::string& key, const std::string& name, const std::string& text,
                                     const std::function<std::unique_ptr<juce::InputStream> (const std::string&)>& open)
        {
            auto bank = std::make_shared<Bank>();
            bank->key = key;
            bank->name = name;
            bank->inst = parse (text);
            auto& regions = bank->inst.regions;
            regions.erase (std::remove_if (regions.begin(), regions.end(), [] (const Region& r) { return r.sample.empty(); }),
                           regions.end());
            std::map<std::string, int> loaded;     // path -> sample index (-1 = failed)
            for (auto& r : regions)
            {
                const std::string path = samplePath (r, bank->inst);
                auto it = loaded.find (path);
                if (it == loaded.end())
                {
                    Sample s;
                    std::string why;
                    auto stream = open (path);
                    int index = -1;
                    if (stream != nullptr && decode (std::move (stream), s, why))
                    {
                        index = (int) bank->samples.size();
                        bank->samples.push_back (std::move (s));
                    }
                    it = loaded.emplace (path, index).first;
                }
                r.sampleIndex = it->second;
                if (r.sampleIndex < 0)
                    ++bank->missingSamples;
            }
            regions.erase (std::remove_if (regions.begin(), regions.end(), [] (const Region& r) { return r.sampleIndex < 0; }),
                           regions.end());
            if (regions.empty())
                bank->error = "no playable region";
            return bank;
        }
    }

    size_t Bank::bytes() const noexcept
    {
        size_t n = 0;
        for (const auto& s : samples)
            n += (s.left.size() + s.right.size()) * sizeof (float);
        return n;
    }

    int numBuiltinBanks() noexcept { return (int) (sizeof (builtins) / sizeof (builtins[0])); }

    const BuiltinBank& builtinBank (int index) noexcept
    {
        return builtins[juce::jlimit (0, numBuiltinBanks() - 1, index)];
    }

    //==============================================================================
    Library& Library::instance()
    {
        static Library library;
        return library;
    }

    std::string Library::builtinKey (int index) { return std::string ("builtin:") + builtinBank (index).id; }

    std::shared_ptr<const Bank> Library::find (const std::string& key)
    {
        std::lock_guard<std::mutex> lock (mutex);
        for (auto& [k, weak] : cache)
            if (k == key)
                if (auto b = weak.lock())
                    return b;
        return nullptr;
    }

    std::shared_ptr<const Bank> Library::loadBuiltin (int index)
    {
        const std::string key = builtinKey (index);
        std::lock_guard<std::mutex> lock (mutex);
        for (auto& [k, weak] : cache)
            if (k == key)
                if (auto b = weak.lock())
                    return b;

        const BuiltinBank& info = builtinBank (index);
        const auto& files = embedded();
        const std::string folder = std::string (info.folder) + "/";
        std::shared_ptr<Bank> bank;
        const auto sfzIt = files.find (folder + info.file);
        if (sfzIt == files.end())
        {
            bank = std::make_shared<Bank>();
            bank->key = key;
            bank->name = info.name;
            bank->error = "built-in bank missing from the build";
        }
        else
        {
            const std::string text (sfzIt->second.first, (size_t) sfzIt->second.second);
            bank = build (key, info.name, text, [&files, &folder] (const std::string& path) -> std::unique_ptr<juce::InputStream>
            {
                const auto it = files.find (folder + path);
                if (it == files.end())
                    return nullptr;
                return std::make_unique<juce::MemoryInputStream> (it->second.first, (size_t) it->second.second, false);
            });
        }
        cache.erase (std::remove_if (cache.begin(), cache.end(), [] (const auto& e) { return e.second.expired(); }), cache.end());
        cache.emplace_back (key, bank);
        return bank;
    }

    std::shared_ptr<const Bank> Library::loadFile (const juce::File& sfzFile)
    {
        const std::string key = sfzFile.getFullPathName().toStdString();
        std::lock_guard<std::mutex> lock (mutex);
        for (auto& [k, weak] : cache)
            if (k == key)
                if (auto b = weak.lock())
                    return b;

        std::shared_ptr<Bank> bank;
        const std::string name = sfzFile.getFileNameWithoutExtension().toStdString();
        if (! sfzFile.existsAsFile())
        {
            bank = std::make_shared<Bank>();
            bank->key = key;
            bank->name = name;
            bank->error = "file not found";
        }
        else
        {
            const juce::File dir = sfzFile.getParentDirectory();
            std::function<std::string (const std::string&, int)> fetch;
            fetch = [&dir, &fetch] (const std::string& rel, int depth) -> std::string
            {
                const juce::File f = dir.getChildFile (juce::String (rel));
                if (! f.existsAsFile())
                    return {};
                return inlineIncludes (f.loadFileAsString().toStdString(), fetch, depth);
            };
            const std::string text = inlineIncludes (sfzFile.loadFileAsString().toStdString(), fetch, 0);
            bank = build (key, name, text, [&dir] (const std::string& path) -> std::unique_ptr<juce::InputStream>
            {
                const juce::File f = dir.getChildFile (juce::String (path));
                if (! f.existsAsFile())
                    return nullptr;
                return f.createInputStream();
            });
        }
        cache.erase (std::remove_if (cache.begin(), cache.end(), [] (const auto& e) { return e.second.expired(); }), cache.end());
        cache.emplace_back (key, bank);
        return bank;
    }
}
