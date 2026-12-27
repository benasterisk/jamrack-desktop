#include "Project.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>

namespace jamrack::looper::project
{
    namespace
    {
        constexpr const char* rootTag = "JAMRACK_PROJECT";
        constexpr const char* xmlName = "project.xml";
        constexpr const char* stateName = "state.bin";

        juce::String trackWavName (int k) { return "track" + juce::String (k + 1) + ".wav"; }

        bool wavToMemory (juce::MemoryBlock& dest, const std::vector<float>& l, const std::vector<float>& r, double rate)
        {
            std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::MemoryOutputStream> (dest, false);
            juce::WavAudioFormat wav;
            const auto options = juce::AudioFormatWriterOptions {}
                                     .withSampleRate (rate)
                                     .withNumChannels (2)
                                     .withBitsPerSample (32)
                                     .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
            auto writer = wav.createWriterFor (stream, options);
            if (writer == nullptr)
                return false;
            const long long frames = (long long) l.size();
            for (long long at = 0; at < frames; at += 65536)
            {
                const float* part[2] = { l.data() + at, r.data() + at };
                if (! writer->writeFromFloatArrays (part, 2, (int) std::min (65536LL, frames - at)))
                    return false;
            }
            writer.reset();         // the header is finished, the block holds the whole file
            return true;
        }

        bool readEntry (juce::ZipFile& zip, const juce::String& name, juce::MemoryBlock& dest)
        {
            const int index = zip.getIndexOfFileName (name);
            if (index < 0)
                return false;
            std::unique_ptr<juce::InputStream> in (zip.createStreamForEntry (index));
            if (in == nullptr)
                return false;
            dest.reset();
            in->readIntoMemoryBlock (dest);
            return true;
        }

        juce::String notesToText (const std::vector<noteedit::Note>& notes)
        {
            juce::String s;
            s.preallocateBytes (notes.size() * 24);
            for (const auto& n : notes)
                s << juce::String (n.start) << ' ' << juce::String (n.length) << ' ' << n.key << ' ' << n.velocity << '\n';
            return s;
        }

        std::vector<noteedit::Note> notesFromText (const juce::String& text)
        {
            std::vector<noteedit::Note> out;
            juce::StringArray lines;
            lines.addLines (text);
            for (const auto& line : lines)
            {
                juce::StringArray f;
                f.addTokens (line.trim(), " \t", {});
                f.removeEmptyStrings();
                if (f.size() < 4)
                    continue;
                noteedit::Note n;
                n.start = f[0].getLargeIntValue();
                n.length = f[1].getLargeIntValue();
                n.key = f[2].getIntValue();
                n.velocity = f[3].getIntValue();
                if (n.start >= 0 && n.length > 0 && n.key >= 0 && n.key <= 127)
                    out.push_back (n);
            }
            return out;
        }
    }

    //==============================================================================
    std::vector<float> resampleLoop (const std::vector<float>& in, long long outFrames)
    {
        const long long n = (long long) in.size();
        if (n == outFrames)
            return in;
        std::vector<float> out ((size_t) std::max (0LL, outFrames), 0.0f);
        if (n <= 0 || outFrames <= 0)
            return out;
        const double pi = 3.14159265358979323846;
        const double step = (double) n / (double) outFrames;      // input frames per output frame
        // the band kept: 92 % of the lower rate's (the filter needs room to fall before its Nyquist)
        const double cutoff = 0.92 * std::min (1.0, 1.0 / step);
        const int half = (int) std::ceil (48.0 / cutoff);         // 48 zero crossings a side
        for (long long o = 0; o < outFrames; ++o)
        {
            const double t = (double) o * step;
            const long long centre = (long long) std::floor (t);
            double acc = 0.0, weights = 0.0;
            for (int k = -half + 1; k <= half; ++k)
            {
                const double d = t - (double) (centre + k);
                const double a = std::abs (d) / (double) half;
                if (a >= 1.0)
                    continue;
                const double window = 0.42 + 0.5 * std::cos (pi * a) + 0.08 * std::cos (2.0 * pi * a);   // Blackman
                const double x = pi * d * cutoff;
                const double w = (std::abs (x) < 1.0e-9 ? 1.0 : std::sin (x) / x) * window;
                long long index = (centre + k) % n;
                if (index < 0)
                    index += n;
                acc += (double) in[(size_t) index] * w;
                weights += w;
            }
            out[(size_t) o] = (float) (std::abs (weights) > 1.0e-12 ? acc / weights : 0.0);
        }
        return out;
    }

    bool convertToRate (Looper::LoopSet& set, double rate, juce::String& error)
    {
        if (set.length <= 0 || std::abs (set.sampleRate - rate) < 1.0e-6)
        {
            set.sampleRate = rate;
            return true;
        }
        if (set.bar <= 0 || rate <= 0.0)
        {
            error = "the project's loop length is not valid";
            return false;
        }
        const int bars = (int) (set.length / set.bar);
        const auto tl = Looper::timelineFor (set.bpm, set.beats, bars, rate);
        if (tl.length <= 0 || tl.limited || tl.bars != bars)
        {
            error = "the project's loop is too long at " + juce::String (rate, 0) + " Hz";
            return false;
        }
        const double ratio = (double) tl.length / (double) set.length;
        for (auto& tr : set.tracks)
        {
            if (tr.audio)
            {
                tr.l = resampleLoop (tr.l, tl.length);
                tr.r = resampleLoop (tr.r, tl.length);
            }
            for (auto& n : tr.notes)
            {
                n.start = std::min (tl.length - 1, std::max (0LL, (long long) std::llround ((double) n.start * ratio)));
                n.length = std::max (1LL, (long long) std::llround ((double) n.length * ratio));
            }
        }
        set.beat = tl.beat;
        set.bar = tl.bar;
        set.length = tl.length;
        set.sampleRate = rate;
        return true;
    }

    //==============================================================================
    bool write (const juce::File& file, const Looper::LoopSet& set, const juce::MemoryBlock& processorState, juce::String& error)
    {
        juce::XmlElement root (rootTag);
        root.setAttribute ("format", formatVersion);
       #ifdef JucePlugin_VersionString
        root.setAttribute ("app", JucePlugin_VersionString);
       #endif
        root.setAttribute ("sampleRate", set.sampleRate);
        root.setAttribute ("bpm", set.bpm);
        root.setAttribute ("beats", set.beats);
        root.setAttribute ("bars", set.bars);
        root.setAttribute ("beat", juce::String (set.beat));
        root.setAttribute ("bar", juce::String (set.bar));
        root.setAttribute ("length", juce::String (set.length));

        juce::MemoryBlock wavs[numTracks];
        for (int k = 0; k < numTracks; ++k)
        {
            const auto& tr = set.tracks[k];
            auto* t = root.createNewChildElement ("TRACK");
            t->setAttribute ("index", k);
            if (tr.audio)
            {
                if (! wavToMemory (wavs[k], tr.l, tr.r, set.sampleRate))
                {
                    error = "cannot prepare the sound of track " + juce::String (k + 1);
                    return false;
                }
                t->setAttribute ("audio", trackWavName (k));
            }
            t->setAttribute ("playsNotes", tr.playsNotes ? 1 : 0);
            t->setAttribute ("bandPart", tr.bandPart ? 1 : 0);
            if (! tr.notes.empty())
            {
                auto* n = t->createNewChildElement ("NOTES");
                n->setAttribute ("count", (int) tr.notes.size());
                n->addTextElement (notesToText (tr.notes));
            }
        }
        const auto xmlText = root.toString();
        juce::MemoryBlock xmlBlock (xmlText.toRawUTF8(), xmlText.getNumBytesAsUTF8());

        juce::ZipFile::Builder builder;
        const auto now = juce::Time::getCurrentTime();
        builder.addEntry (std::make_unique<juce::MemoryInputStream> (xmlBlock, false), 6, xmlName, now);
        builder.addEntry (std::make_unique<juce::MemoryInputStream> (processorState, false), 6, stateName, now);
        for (int k = 0; k < numTracks; ++k)
            if (set.tracks[k].audio)
                builder.addEntry (std::make_unique<juce::MemoryInputStream> (wavs[k], false), 0, trackWavName (k), now);   // stored as it is

        if (! file.getParentDirectory().isDirectory() && ! file.getParentDirectory().createDirectory())
        {
            error = "cannot create " + file.getParentDirectory().getFullPathName();
            return false;
        }
        juce::TemporaryFile temp (file);
        {
            juce::FileOutputStream out (temp.getFile());
            if (! out.openedOk())
            {
                error = "cannot write in " + file.getParentDirectory().getFullPathName();
                return false;
            }
            out.setPosition (0);
            out.truncate();
            if (! builder.writeToStream (out, nullptr))
            {
                error = "cannot write " + file.getFullPathName() + " (disk full?)";
                return false;
            }
            out.flush();
            if (out.getStatus().failed())
            {
                error = "cannot write " + file.getFullPathName() + ": " + out.getStatus().getErrorMessage();
                return false;
            }
        }
        if (! temp.overwriteTargetFileWithTemporary())
        {
            error = "cannot replace " + file.getFullPathName();
            return false;
        }
        return true;
    }

    bool read (const juce::File& file, Looper::LoopSet& set, juce::MemoryBlock& processorState, juce::String& error)
    {
        set = Looper::LoopSet();
        processorState.reset();
        if (! file.existsAsFile())
        {
            error = "no file " + file.getFullPathName();
            return false;
        }
        juce::ZipFile zip (file);
        juce::MemoryBlock xmlBlock;
        if (zip.getNumEntries() <= 0 || ! readEntry (zip, xmlName, xmlBlock))
        {
            error = file.getFileName() + " is not a JamRack project";
            return false;
        }
        const auto root = juce::parseXML (xmlBlock.toString());
        if (root == nullptr || ! root->hasTagName (rootTag))
        {
            error = file.getFileName() + " is not a JamRack project";
            return false;
        }
        if (root->getIntAttribute ("format", 0) > formatVersion)
        {
            error = file.getFileName() + " was made by a newer JamRack";
            return false;
        }
        readEntry (zip, stateName, processorState);

        set.sampleRate = root->getDoubleAttribute ("sampleRate", 0.0);
        set.bpm = root->getDoubleAttribute ("bpm", 100.0);
        set.beats = root->getIntAttribute ("beats", 4);
        set.bars = root->getIntAttribute ("bars", 4);
        set.beat = root->getStringAttribute ("beat").getLargeIntValue();
        set.bar = root->getStringAttribute ("bar").getLargeIntValue();
        set.length = root->getStringAttribute ("length").getLargeIntValue();
        if (set.length < 0 || set.sampleRate < 0.0 || (set.length > 0 && (set.sampleRate < 8000.0 || set.bar <= 0 || set.beat <= 0))
            || (double) set.length > Looper::maxLoopSeconds * std::max (1.0, set.sampleRate) + 1.0)
        {
            error = file.getFileName() + ": the loop's length is not valid";
            return false;
        }

        juce::WavAudioFormat wav;
        for (auto* t : root->getChildWithTagNameIterator ("TRACK"))
        {
            const int k = t->getIntAttribute ("index", -1);
            if (k < 0 || k >= numTracks)
                continue;
            auto& tr = set.tracks[k];
            tr.playsNotes = t->getIntAttribute ("playsNotes", 0) != 0;
            tr.bandPart = t->getIntAttribute ("bandPart", 0) != 0;
            if (auto* n = t->getChildByName ("NOTES"))
                tr.notes = notesFromText (n->getAllSubText());
            const auto name = t->getStringAttribute ("audio");
            if (name.isEmpty() || set.length <= 0)
                continue;
            juce::MemoryBlock data;
            if (! readEntry (zip, name, data))
            {
                error = file.getFileName() + ": the sound of track " + juce::String (k + 1) + " is missing";
                return false;
            }
            std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (new juce::MemoryInputStream (data, false), true));
            if (reader == nullptr || reader->lengthInSamples != set.length || reader->numChannels < 1)
            {
                error = file.getFileName() + ": the sound of track " + juce::String (k + 1) + " cannot be read";
                return false;
            }
            tr.l.assign ((size_t) set.length, 0.0f);
            tr.r.assign ((size_t) set.length, 0.0f);
            for (long long at = 0; at < set.length; at += 65536)
            {
                float* part[2] = { tr.l.data() + at, tr.r.data() + at };
                if (! reader->read (part, 2, at, (int) std::min (65536LL, set.length - at)))
                {
                    error = file.getFileName() + ": the sound of track " + juce::String (k + 1) + " cannot be read";
                    return false;
                }
            }
            if (reader->numChannels == 1)
                tr.r = tr.l;
            tr.audio = true;
        }
        return true;
    }

    //==============================================================================
    bool save (juce::AudioProcessor& processor, Looper& looper, const juce::File& file, juce::String& error)
    {
        Looper::LoopSet set;
        if (! looper.captureLoops (set, error))
            return false;
        juce::MemoryBlock state;
        processor.getStateInformation (state);
        return write (file, set, state, error);
    }

    bool open (juce::AudioProcessor&, Looper& looper, const juce::File& file, juce::String& error, juce::String& note)
    {
        Looper::LoopSet set;
        juce::MemoryBlock state;
        if (! read (file, set, state, error))
            return false;
        const double rate = looper.sampleRateNow();
        if (set.length > 0 && std::abs (set.sampleRate - rate) > 1.0e-6)
        {
            const double from = set.sampleRate;
            if (! convertToRate (set, rate, error))
                return false;
            note = "made at " + juce::String (from, 0) + " Hz: brought to " + juce::String (rate, 0) + " Hz";
        }
        return looper.restoreLoops (set, state.getData(), (int) state.getSize(), error);
    }

    void clear (Looper& looper)
    {
        looper.post (Looper::Cmd::stop);
        looper.post (Looper::Cmd::clearAll);
    }
}
