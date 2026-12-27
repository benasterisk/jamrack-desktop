#include "GuitarProfiles.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace jamrack
{
    namespace
    {
        juce::String num (double x)
        {
            char b[64];
            std::snprintf (b, sizeof (b), "%.17g", x);
            return juce::String (b);
        }

        bool finiteNumber (const juce::var& v, double& out)
        {
            if (! (v.isDouble() || v.isInt() || v.isInt64())) return false;
            out = static_cast<double> (v);
            return std::isfinite (out);
        }

        /** rows(a, n) of validProfile() in profiles.js: six rows of n finite numbers. */
        bool readRows (const juce::var& a, int cols, double* dst)
        {
            const auto* rows = a.getArray();
            if (rows == nullptr || rows->size() != 6) return false;
            for (int s = 0; s < 6; s++)
            {
                const auto* row = rows->getReference (s).getArray();
                if (row == nullptr || row->size() != cols) return false;
                for (int c = 0; c < cols; c++)
                    if (! finiteNumber (row->getReference (c), dst[s * cols + c])) return false;
            }
            return true;
        }

        /** The number tokens of the array under "key" in the JSON text, in order, parsed with
         *  strtod (correctly rounded): juce::JSON's own reader keeps 18 digits COUNTING the zeros
         *  after the decimal point, so 0.0076123881499999997 comes back off by a few ulps. The
         *  structure is checked by readRows() first; this only re-reads the values exactly.
         *  `null` tokens are skipped (tuning of an unmeasured string). */
        bool exactNumbers (const juce::String& text, const char* key, int count, double* dst)
        {
            const juce::String needle = juce::String ("\"") + key + "\"";
            int at = text.indexOf (needle);
            if (at < 0) return false;
            at = text.indexOfChar (at, '[');
            if (at < 0) return false;
            const juce::String rest = text.substring (at);
            const char* p = rest.toRawUTF8();
            int depth = 0, n = 0;
            while (*p != 0)
            {
                const char c = *p;
                if (c == '[') { ++depth; ++p; continue; }
                if (c == ']')
                {
                    if (--depth == 0) break;
                    ++p;
                    continue;
                }
                if (c == 'n' && std::strncmp (p, "null", 4) == 0) { p += 4; continue; }
                if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.')
                {
                    char* end = nullptr;
                    const double v = std::strtod (p, &end);
                    if (end == p) return false;
                    if (n < count) dst[n] = v;
                    ++n;
                    p = end;
                    continue;
                }
                ++p;
            }
            return n == count;
        }
    }

    namespace
    {
        juce::File& testFolder()
        {
            static juce::File f;
            return f;
        }
    }

    void GuitarProfileStore::setFolderForTests (const juce::File& f) { testFolder() = f; }

    juce::File GuitarProfileStore::folder()
    {
        if (testFolder() != juce::File())
            return testFolder();
        juce::PropertiesFile::Options o;
        o.applicationName = "JamRack-common";
        o.filenameSuffix = ".settings";
        o.osxLibrarySubFolder = "Application Support";
       #if JUCE_LINUX || JUCE_BSD
        o.folderName = "~/.config/OpenMindLab";
       #else
        o.folderName = "OpenMindLab";
       #endif
        return o.getDefaultFile().getParentDirectory().getChildFile ("guitar-profiles");
    }

    juce::String GuitarProfileStore::newId()
    {
        juce::String id ("p");
        juce::int64 t = juce::Time::currentTimeMillis();
        juce::String base36;
        while (t > 0)
        {
            base36 = juce::String::charToString ((juce::juce_wchar) "0123456789abcdefghijklmnopqrstuvwxyz"[t % 36]) + base36;
            t /= 36;
        }
        id << base36;
        juce::Random r;
        for (int i = 0; i < 4; i++)
            id << juce::String::charToString ((juce::juce_wchar) "0123456789abcdefghijklmnopqrstuvwxyz"[r.nextInt (36)]);
        return id;
    }

    juce::String GuitarProfileStore::toJson (const GuitarProfile& p)
    {
        juce::String s;
        s << "{\n \"format\": \"" << format << "\",\n \"version\": 1,\n";
        s << " \"id\": " << juce::JSON::toString (juce::var (p.id)) << ",\n";
        s << " \"name\": " << juce::JSON::toString (juce::var (p.name)) << ",\n";
        s << " \"created\": " << juce::String (p.created) << ",\n";
        s << " \"bLaw\": [";
        for (int k = 0; k < 6; k++)
            s << (k ? ", " : "") << "[" << num (p.data.profile.bLaw[k][0]) << ", " << num (p.data.profile.bLaw[k][1]) << "]";
        s << "],\n \"prof\": [\n";
        for (int k = 0; k < 6; k++)
        {
            s << "  [";
            for (int i = 0; i < midpluck::poly::PROFILE_PARTIALS; i++)
                s << (i ? ", " : "") << num (p.data.profile.prof[k][i]);
            s << "]" << (k < 5 ? ",\n" : "\n");
        }
        s << " ],\n \"tuning\": [";
        for (int k = 0; k < 6; k++)
            s << (k ? ", " : "") << (p.data.measured[k] ? num (p.data.tuning[k]) : juce::String ("null"));
        s << "],\n \"measured\": [";
        for (int k = 0; k < 6; k++)
            s << (k ? ", " : "") << (p.data.measured[k] ? "true" : "false");
        s << "]\n}\n";
        return s;
    }

    bool GuitarProfileStore::fromJson (const juce::String& text, GuitarProfile& out)
    {
        const juce::var v = juce::JSON::parse (text);
        const auto* obj = v.getDynamicObject();
        if (obj == nullptr) return false;
        if (obj->getProperty ("format").toString() != format) return false;
        GuitarProfile p;
        if (! readRows (obj->getProperty ("bLaw"), 2, &p.data.profile.bLaw[0][0])) return false;
        if (! readRows (obj->getProperty ("prof"), midpluck::poly::PROFILE_PARTIALS, &p.data.profile.prof[0][0])) return false;
        // the values again, exactly (see exactNumbers)
        if (! exactNumbers (text, "bLaw", 12, &p.data.profile.bLaw[0][0])) return false;
        if (! exactNumbers (text, "prof", 6 * midpluck::poly::PROFILE_PARTIALS, &p.data.profile.prof[0][0])) return false;
        if (! midpluck::poly::validProfile (p.data.profile)) return false;
        for (int k = 0; k < 6; k++) { p.data.measured[k] = true; p.data.tuning[k] = 0; }
        if (const auto* m = obj->getProperty ("measured").getArray(); m != nullptr && m->size() == 6)
            for (int k = 0; k < 6; k++) p.data.measured[k] = static_cast<bool> (m->getReference (k));
        if (const auto* t = obj->getProperty ("tuning").getArray(); t != nullptr && t->size() == 6)
        {
            double exact[6] = {};
            int measured = 0;
            for (int k = 0; k < 6; k++)
            {
                double c = 0;
                p.data.tuning[k] = finiteNumber (t->getReference (k), c) ? c : 0;
                measured += finiteNumber (t->getReference (k), c) ? 1 : 0;
            }
            if (exactNumbers (text, "tuning", measured, exact))
            {
                int n = 0;
                for (int k = 0; k < 6; k++)
                {
                    double c = 0;
                    if (finiteNumber (t->getReference (k), c)) p.data.tuning[k] = exact[n++];
                }
            }
        }
        p.id = obj->getProperty ("id").toString();
        p.name = obj->getProperty ("name").toString();
        p.created = static_cast<juce::int64> (obj->getProperty ("created"));
        if (p.created <= 0) p.created = juce::Time::currentTimeMillis();
        out = p;
        return true;
    }

    juce::Array<GuitarProfile> GuitarProfileStore::list()
    {
        juce::Array<GuitarProfile> out;
        for (const auto& f : folder().findChildFiles (juce::File::findFiles, false, "*.json"))
        {
            GuitarProfile p;
            if (fromJson (f.loadFileAsString(), p))
            {
                if (p.id.isEmpty()) p.id = f.getFileNameWithoutExtension();
                out.add (p);
            }
        }
        std::sort (out.begin(), out.end(), [] (const GuitarProfile& a, const GuitarProfile& b) { return a.created > b.created; });
        return out;
    }

    bool GuitarProfileStore::load (const juce::String& id, GuitarProfile& out)
    {
        if (id.isEmpty()) return false;
        const auto f = folder().getChildFile (id + ".json");
        if (! f.existsAsFile()) return false;
        if (! fromJson (f.loadFileAsString(), out)) return false;
        out.id = id;
        return true;
    }

    bool GuitarProfileStore::save (GuitarProfile& p, juce::String& error)
    {
        if (! midpluck::poly::validProfile (p.data.profile))
        {
            error = "This measurement cannot be saved (a stiffness out of range): measure again.";
            return false;
        }
        if (p.id.isEmpty()) p.id = newId();
        if (p.created <= 0) p.created = juce::Time::currentTimeMillis();
        const auto dir = folder();
        if (! dir.createDirectory())
        {
            error = "Cannot create " + dir.getFullPathName();
            return false;
        }
        const auto f = dir.getChildFile (p.id + ".json");
        if (! f.replaceWithText (toJson (p)))
        {
            error = "Cannot write " + f.getFullPathName();
            return false;
        }
        return true;
    }

    bool GuitarProfileStore::remove (const juce::String& id)
    {
        if (id.isEmpty()) return false;
        const auto f = folder().getChildFile (id + ".json");
        return f.existsAsFile() && f.deleteFile();
    }
}
