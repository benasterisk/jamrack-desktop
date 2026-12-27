#include "SfzParser.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <utility>

namespace jamrack::sfz
{
    namespace
    {
        using Opcodes = std::map<std::string, std::string>;

        std::string lower (std::string s)
        {
            for (auto& c : s)
                c = (char) std::tolower ((unsigned char) c);
            return s;
        }

        std::string trim (const std::string& s)
        {
            size_t a = 0, b = s.size();
            while (a < b && std::isspace ((unsigned char) s[a])) ++a;
            while (b > a && std::isspace ((unsigned char) s[b - 1])) --b;
            return s.substr (a, b - a);
        }

        bool isWordChar (char c) { return std::isalnum ((unsigned char) c) || c == '_'; }

        /** parseFloat: the leading number of the string, 0 when there is none (JS toNumber). */
        double toNumber (const std::string& v)
        {
            const char* s = v.c_str();
            while (*s != 0 && std::isspace ((unsigned char) *s)) ++s;
            // parseFloat accepts [+-]digits[.digits][e[+-]digits] (and Infinity, not used here)
            const char* p = s;
            if (*p == '+' || *p == '-') ++p;
            bool digits = false;
            while (std::isdigit ((unsigned char) *p)) { ++p; digits = true; }
            if (*p == '.') { ++p; while (std::isdigit ((unsigned char) *p)) { ++p; digits = true; } }
            if (! digits)
                return 0.0;
            if (*p == 'e' || *p == 'E')
            {
                const char* q = p + 1;
                if (*q == '+' || *q == '-') ++q;
                if (std::isdigit ((unsigned char) *q))
                {
                    while (std::isdigit ((unsigned char) *q)) ++q;
                    p = q;
                }
            }
            const std::string number (s, p);
            const double d = std::strtod (number.c_str(), nullptr);
            return std::isfinite (d) ? d : 0.0;
        }

        /** #define $VAR value lines removed, then every $VAR replaced (longest first). */
        std::string applyDefines (const std::string& text)
        {
            std::vector<std::pair<std::string, std::string>> defines;
            std::string out;
            out.reserve (text.size());
            size_t pos = 0;
            while (pos <= text.size())
            {
                size_t eol = text.find ('\n', pos);
                if (eol == std::string::npos) eol = text.size();
                const std::string line = text.substr (pos, eol - pos);
                // ^\s*#define\s+(\$\w+)\s+(\S+)\s*$
                bool isDefine = false;
                {
                    size_t i = 0;
                    while (i < line.size() && std::isspace ((unsigned char) line[i])) ++i;
                    if (line.compare (i, 7, "#define") == 0)
                    {
                        i += 7;
                        const size_t s1 = i;
                        while (i < line.size() && std::isspace ((unsigned char) line[i])) ++i;
                        if (i > s1 && i < line.size() && line[i] == '$')
                        {
                            const size_t k0 = i++;
                            while (i < line.size() && isWordChar (line[i])) ++i;
                            const std::string key = line.substr (k0, i - k0);
                            const size_t s2 = i;
                            while (i < line.size() && std::isspace ((unsigned char) line[i])) ++i;
                            const size_t v0 = i;
                            while (i < line.size() && ! std::isspace ((unsigned char) line[i])) ++i;
                            const std::string value = line.substr (v0, i - v0);
                            while (i < line.size() && std::isspace ((unsigned char) line[i])) ++i;
                            if (key.size() > 1 && i > s2 && s2 != v0 && ! value.empty() && i == line.size())
                            {
                                defines.emplace_back (key, value);
                                isDefine = true;
                            }
                        }
                    }
                }
                if (! isDefine)
                    out += line;
                if (eol < text.size())
                    out += '\n';
                pos = eol + 1;
            }
            if (defines.empty())
                return out;
            std::stable_sort (defines.begin(), defines.end(),
                              [] (const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
            for (const auto& [key, value] : defines)
            {
                std::string next;
                size_t from = 0;
                for (;;)
                {
                    const size_t at = out.find (key, from);
                    if (at == std::string::npos) { next += out.substr (from); break; }
                    next += out.substr (from, at - from);
                    next += value;
                    from = at + key.size();
                }
                out.swap (next);
            }
            return out;
        }

        /** Strips "//" comments that start a line or follow whitespace (not the // of http://). */
        std::string stripComments (const std::string& text)
        {
            std::string out;
            out.reserve (text.size());
            for (size_t i = 0; i < text.size(); ++i)
            {
                if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '/'
                    && (i == 0 || std::isspace ((unsigned char) text[i - 1])))
                {
                    while (i < text.size() && text[i] != '\n') ++i;
                    if (i < text.size()) out += '\n';
                    continue;
                }
                out += text[i];
            }
            return out;
        }

        /** Splits on whitespace; a token without '=' continues the previous value (spaced paths). */
        void parseOpcodes (const std::string& text, Opcodes& into)
        {
            std::string lastKey;
            size_t i = 0;
            while (i < text.size())
            {
                while (i < text.size() && std::isspace ((unsigned char) text[i])) ++i;
                if (i >= text.size()) break;
                const size_t t0 = i;
                while (i < text.size() && ! std::isspace ((unsigned char) text[i])) ++i;
                const std::string tok = text.substr (t0, i - t0);
                const size_t eq = tok.find ('=');
                if (eq != std::string::npos && eq > 0)
                {
                    lastKey = lower (tok.substr (0, eq));
                    into[lastKey] = tok.substr (eq + 1);
                }
                else if (! lastKey.empty())
                {
                    into[lastKey] += " " + tok;
                }
            }
        }

        const std::string* find (const Opcodes& o, const char* key)
        {
            auto it = o.find (key);
            return it == o.end() ? nullptr : &it->second;
        }

        Region normalise (const Opcodes& raw, const Opcodes& control)
        {
            Region r;
            const auto num = [&raw] (const char* k, double def)
            {
                const auto* v = find (raw, k);
                return v == nullptr ? def : toNumber (*v);
            };
            const auto has = [&raw] (const char* k) { return find (raw, k) != nullptr; };
            const auto str = [&raw] (const char* k) -> std::string
            {
                const auto* v = find (raw, k);
                return v == nullptr ? std::string() : *v;
            };
            const auto controlNum = [&control] (const char* k)
            {
                const auto* v = find (control, k);
                return (v == nullptr || v->empty()) ? 0.0 : toNumber (*v);
            };
            const int noteOff = (int) (controlNum ("note_offset") + controlNum ("octave_offset") * 12.0);
            const auto note = [&] (const char* k, int def, bool* found = nullptr)
            {
                int v = 0;
                const auto* s = find (raw, k);
                if (s != nullptr && parseNote (*s, v))
                {
                    if (found != nullptr) *found = true;
                    return v + noteOff;
                }
                if (found != nullptr) *found = false;
                return def;
            };

            r.sample = trim (str ("sample"));
            int key = 0;
            if (has ("key") && parseNote (str ("key"), key))
            {
                r.lokey = r.hikey = r.keycenter = key + noteOff;
            }
            else
            {
                r.lokey = note ("lokey", 0);
                r.hikey = note ("hikey", 127);
                r.keycenter = note ("pitch_keycenter", 60);
            }
            std::string loopMode = str ("loop_mode");
            if (loopMode.empty()) loopMode = str ("loopmode");
            r.loopMode = lower (loopMode);

            r.lovel = num ("lovel", 0);
            r.hivel = num ("hivel", 127);
            r.tune = num ("tune", num ("pitch", 0));
            r.transpose = num ("transpose", 0);
            r.keytrack = num ("pitch_keytrack", 100);
            r.volume = num ("volume", 0);
            r.pan = num ("pan", 0);
            r.ampVeltrack = num ("amp_veltrack", 100);
            r.rtDecay = num ("rt_decay", 0);
            r.offset = num ("offset", 0);
            r.end = num ("end", -2);
            if (has ("loop_start") || has ("loopstart"))
            {
                r.hasLoopStart = true;
                r.loopStart = num ("loop_start", num ("loopstart", 0));
            }
            if (has ("loop_end") || has ("loopend"))
            {
                r.hasLoopEnd = true;
                r.loopEnd = num ("loop_end", num ("loopend", 0));
            }
            r.ampeg.delay = num ("ampeg_delay", 0);
            r.ampeg.attack = num ("ampeg_attack", 0);
            r.ampeg.hold = num ("ampeg_hold", 0);
            r.ampeg.decay = num ("ampeg_decay", 0);
            r.ampeg.sustain = num ("ampeg_sustain", 100) / 100.0;
            r.ampeg.release = std::fmax (0.02, num ("ampeg_release", 0.02));
            if (has ("cutoff"))
            {
                r.hasCutoff = true;
                r.cutoff = toNumber (str ("cutoff"));
            }
            r.resonance = num ("resonance", 0);
            std::string fil = str ("fil_type");
            if (fil.empty()) fil = str ("filtype");
            r.filType = fil.empty() ? std::string ("lpf_2p") : lower (fil);
            r.seqLength = (int) num ("seq_length", 1);
            r.seqPosition = (int) num ("seq_position", 1);
            r.group = (int) num ("group", 0);
            r.offBy = (int) num ("off_by", num ("offby", 0));
            const std::string offMode = str ("off_mode");
            r.offMode = offMode.empty() ? std::string ("fast") : lower (offMode);
            const std::string trigger = str ("trigger");
            r.trigger = trigger.empty() ? std::string ("attack") : lower (trigger);
            r.loRand = num ("lorand", 0);
            r.hiRand = num ("hirand", 1);
            if (has ("sw_last"))    r.swLast = note ("sw_last", 0, &r.hasSwLast);
            if (has ("sw_default")) r.swDefault = note ("sw_default", 0, &r.hasSwDefault);
            if (has ("sw_lokey"))   r.swLokey = note ("sw_lokey", 0, &r.hasSwLokey);
            if (has ("sw_hikey"))   r.swHikey = note ("sw_hikey", 0, &r.hasSwHikey);
            r.delay = num ("delay", 0);
            r.xfinLovel = num ("xfin_lovel", 0);
            r.xfinHivel = num ("xfin_hivel", 0);
            r.xfoutLovel = num ("xfout_lovel", 127);
            r.xfoutHivel = num ("xfout_hivel", 127);

            using T = Region::Trigger;
            r.triggerKind = (r.trigger == "attack" || r.trigger == "first" || r.trigger == "legato") ? T::attack
                          : (r.trigger == "release" || r.trigger == "release_key") ? T::release : T::other;
            using L = Region::Loop;
            r.loopKind = r.loopMode.empty() ? L::unset
                       : r.loopMode == "one_shot" ? L::oneShot
                       : r.loopMode == "loop_continuous" ? L::continuous
                       : r.loopMode == "loop_sustain" ? L::sustain : L::none;
            using F = Region::Filter;
            const auto starts = [&r] (const char* prefix) { return r.filType.rfind (prefix, 0) == 0; };
            r.filterKind = starts ("hpf") ? F::highpass : starts ("bpf") ? F::bandpass : starts ("brf") ? F::notch
                         : starts ("apf") ? F::allpass : (starts ("pkf") || starts ("peq")) ? F::peaking
                         : starts ("lsh") ? F::lowshelf : starts ("hsh") ? F::highshelf : F::lowpass;
            r.offModeNormal = r.offMode == "normal";
            return r;
        }
    }

    //==============================================================================
    bool parseNote (const std::string& raw, int& out)
    {
        const std::string s = trim (raw);
        if (s.empty())
            return false;
        // /^-?\d+$/
        {
            size_t i = s[0] == '-' ? 1 : 0;
            bool ok = i < s.size();
            for (size_t k = i; k < s.size(); ++k)
                ok = ok && std::isdigit ((unsigned char) s[k]);
            if (ok)
            {
                out = std::atoi (s.c_str());
                return true;
            }
        }
        // /^([a-gA-G])([#b]?)(-?\d+)$/
        static const int pitchClass[7] = { 9, 11, 0, 2, 4, 5, 7 };   // a b c d e f g
        const char letter = (char) std::tolower ((unsigned char) s[0]);
        if (letter < 'a' || letter > 'g')
            return false;
        size_t i = 1;
        int pc = pitchClass[letter - 'a'];
        if (i < s.size() && (s[i] == '#' || s[i] == 'b'))
        {
            pc += s[i] == '#' ? 1 : -1;
            ++i;
        }
        const size_t d0 = i;
        if (i < s.size() && s[i] == '-') ++i;
        if (i >= s.size())
            return false;
        for (size_t k = i; k < s.size(); ++k)
            if (! std::isdigit ((unsigned char) s[k]))
                return false;
        const int octave = std::atoi (s.c_str() + d0);
        out = (octave + 1) * 12 + pc;
        return true;
    }

    Instrument parse (const std::string& text)
    {
        const std::string src = stripComments (applyDefines (text));

        // cut the file at every <header>
        std::vector<std::pair<std::string, std::string>> parts;
        std::string lastName;
        bool haveName = false;
        size_t lastIndex = 0;
        for (size_t i = 0; i < src.size(); ++i)
        {
            if (src[i] != '<')
                continue;
            size_t j = i + 1;
            while (j < src.size() && isWordChar (src[j])) ++j;
            if (j == i + 1 || j >= src.size() || src[j] != '>')
                continue;
            if (haveName)
                parts.emplace_back (lastName, src.substr (lastIndex, i - lastIndex));
            lastName = lower (src.substr (i + 1, j - i - 1));
            haveName = true;
            lastIndex = j + 1;
            i = j;
        }
        if (haveName)
            parts.emplace_back (lastName, src.substr (lastIndex));

        Opcodes control, global, master, group;
        std::vector<Opcodes> raw;
        for (const auto& [name, body] : parts)
        {
            if (name == "control")      parseOpcodes (body, control);
            else if (name == "global")  { global.clear(); parseOpcodes (body, global); master.clear(); group.clear(); }
            else if (name == "master")  { master.clear(); parseOpcodes (body, master); group.clear(); }
            else if (name == "group")   { group.clear(); parseOpcodes (body, group); }
            else if (name == "region")
            {
                Opcodes r = global;
                for (const auto& kv : master) r[kv.first] = kv.second;
                for (const auto& kv : group) r[kv.first] = kv.second;
                parseOpcodes (body, r);
                raw.push_back (std::move (r));
            }
            // <curve>, <effect>, <sample>, <midi>...: ignored on purpose
        }

        Instrument inst;
        if (const auto* dp = find (control, "default_path"))
            inst.defaultPath = *dp;
        inst.regions.reserve (raw.size());
        for (const auto& r : raw)
            inst.regions.push_back (normalise (r, control));
        return inst;
    }

    std::string samplePath (const Region& r, const Instrument& inst)
    {
        std::string dir = inst.defaultPath, file = r.sample;
        std::replace (dir.begin(), dir.end(), '\\', '/');
        std::replace (file.begin(), file.end(), '\\', '/');
        if (dir.empty())
            return file;
        if (dir.back() != '/')
            dir += '/';
        return dir + file;
    }

    //==============================================================================
    int SeqState::next (int group, int key) noexcept
    {
        const unsigned h = ((unsigned) group * 2654435761u) ^ ((unsigned) key * 40503u);
        for (int probe = 0; probe < capacity; ++probe)
        {
            Entry& e = table[(h + (unsigned) probe) % capacity];
            if (e.key == -1)
            {
                e.group = group;
                e.key = key;
                e.count = 1;
                return 1;
            }
            if (e.group == group && e.key == key)
                return ++e.count;
        }
        return 1;   // table full (more than 512 (group, key) pairs): no round robin beyond
    }

    void SeqState::reset() noexcept
    {
        for (auto& e : table)
            e = Entry();
        hasKeyswitch = false;
        lastKeyswitch = 0;
    }

    bool isKeyswitch (const Instrument& inst, int note) noexcept
    {
        for (const auto& r : inst.regions)
            if (r.hasSwLokey && r.hasSwHikey && note >= r.swLokey && note <= r.swHikey)
                return true;
        return false;
    }

    double regionGain (const Region& r, int velocity) noexcept
    {
        const double vel = (double) velocity;
        const double v = std::fmax (0.0, std::fmin (127.0, vel)) / 127.0;
        const double track = r.ampVeltrack / 100.0;
        double g = v * v;
        g = std::fabs (track) * (1.0 - g);
        g = track < 0 ? g : 1.0 - g;
        if (r.xfinHivel > r.xfinLovel)
        {
            if (vel <= r.xfinLovel) g = 0;
            else if (vel < r.xfinHivel) g *= std::sqrt ((vel - r.xfinLovel) / (r.xfinHivel - r.xfinLovel));
        }
        if (r.xfoutHivel > r.xfoutLovel)
        {
            if (vel >= r.xfoutHivel) g = 0;
            else if (vel > r.xfoutLovel) g *= std::sqrt (1.0 - (vel - r.xfoutLovel) / (r.xfoutHivel - r.xfoutLovel));
        }
        return g * std::pow (10.0, r.volume / 20.0);
    }

    double pitchRatio (const Region& r, int note) noexcept
    {
        const double cents = r.keytrack * (note - r.keycenter) + r.tune + 100.0 * r.transpose;
        return std::pow (2.0, cents / 1200.0);
    }

    int matchRegions (const Instrument& inst, int note, int velocity, SeqState& seq, bool release,
                      double roll, int* out, int maxOut) noexcept
    {
        int n = 0;
        bool anyRoundRobin = false;
        const int count = (int) inst.regions.size();
        for (int i = 0; i < count && n < maxOut; ++i)
        {
            const Region& r = inst.regions[(size_t) i];
            if (note < r.lokey || note > r.hikey) continue;
            if (velocity < r.lovel || velocity > r.hivel) continue;
            if (roll < r.loRand || roll >= r.hiRand) continue;
            if (r.end == -1) continue;                  // silent region (choke helper)
            if (r.triggerKind != (release ? Region::Trigger::release : Region::Trigger::attack)) continue;
            if (r.hasSwLast)
            {
                bool hasCurrent = seq.hasKeyswitch;
                int current = seq.lastKeyswitch;
                if (! hasCurrent && r.hasSwDefault)
                {
                    hasCurrent = true;
                    current = r.swDefault;
                }
                if (! hasCurrent || current != r.swLast) continue;
            }
            anyRoundRobin = anyRoundRobin || r.seqLength > 1;
            out[n++] = i;
        }
        if (! anyRoundRobin)
            return n;

        // round robin last: a step drawn once per choke group for this note-on
        constexpr int maxGroups = 16;
        int groups[maxGroups], steps[maxGroups], nGroups = 0;
        int kept = 0;
        for (int k = 0; k < n; ++k)
        {
            const Region& r = inst.regions[(size_t) out[k]];
            if (r.seqLength <= 1)
            {
                out[kept++] = out[k];
                continue;
            }
            int step = -1;
            for (int g = 0; g < nGroups; ++g)
                if (groups[g] == r.group) { step = steps[g]; break; }
            if (step < 0)
            {
                step = ((seq.next (r.group, note) - 1) % r.seqLength) + 1;
                if (nGroups < maxGroups) { groups[nGroups] = r.group; steps[nGroups] = step; ++nGroups; }
            }
            if (step == r.seqPosition)
                out[kept++] = out[k];
        }
        return kept;
    }
}
