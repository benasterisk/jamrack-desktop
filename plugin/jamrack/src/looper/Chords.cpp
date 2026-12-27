#include "Chords.h"

#include <algorithm>
#include <cmath>

namespace jamrack::looper::chords
{
    namespace
    {
        struct Template { Quality q; int tones[4]; int n; float simplicity; };
        // simplicity: a small bonus for the plain triads, so that a 7th needs its 7th to win
        const Template templates[] = {
            { Quality::major, { 0, 4, 7, 0 }, 3, 0.04f },
            { Quality::minor, { 0, 3, 7, 0 }, 3, 0.04f },
            { Quality::dom7,  { 0, 4, 7, 10 }, 4, 0.0f },
            { Quality::min7,  { 0, 3, 7, 10 }, 4, 0.0f },
            { Quality::maj7,  { 0, 4, 7, 11 }, 4, 0.0f },
            { Quality::dim,   { 0, 3, 6, 0 }, 3, -0.02f },
            { Quality::sus4,  { 0, 5, 7, 0 }, 3, -0.03f },
            { Quality::power, { 0, 7, 0, 0 }, 2, -0.08f },
        };
        const char* const pcNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

        void addProfiles (const BeatProfile* from, int n, float (&w)[12], float& total)
        {
            for (int b = 0; b < n; ++b)
            {
                for (int pc = 0; pc < 12; ++pc) w[pc] += from[b].weight[pc];
                total += from[b].total;
            }
        }

        /** The bass of a span: the lowest bass hint that appears, weighted by how often. */
        int spanBass (const BeatProfile* from, int n)
        {
            int count[12] = {};
            int best = -1;
            for (int b = 0; b < n; ++b)
                if (from[b].bass >= 0) ++count[from[b].bass];
            for (int pc = 0; pc < 12; ++pc)
                if (count[pc] > 0 && (best < 0 || count[pc] > count[best])) best = pc;
            return best;
        }
    }

    std::vector<BeatProfile> beatProfiles (const std::vector<Note>& notes, const Grid& g)
    {
        std::vector<BeatProfile> out (static_cast<size_t> (std::max (0, g.totalBeats())));
        if (g.beat <= 0 || g.length <= 0 || out.empty())
            return out;
        std::vector<int> lowest (out.size(), 128);
        for (const auto& n : notes)
        {
            if (n.length <= 0 || n.velocity <= 0 || n.key < 0 || n.key > 127)
                continue;
            const float vel = static_cast<float> (n.velocity) / 127.0f;
            // the note may wrap around the loop's end
            for (long long off = 0; off < n.length;)
            {
                const long long pos = (n.start + off) % g.length;
                const long long b = pos / g.beat;
                const long long beatEnd = (b + 1) * g.beat;
                const long long span = std::min (beatEnd - pos, n.length - off);
                if (b >= 0 && b < static_cast<long long> (out.size()))
                {
                    const float share = static_cast<float> (span) / static_cast<float> (g.beat);
                    auto& p = out[static_cast<size_t> (b)];
                    p.weight[n.key % 12] += vel * share;
                    p.total += vel * share;
                    // the bass hint: the lowest note covering at least a third of the beat
                    if (share >= 0.33f && n.key < lowest[static_cast<size_t> (b)])
                    {
                        lowest[static_cast<size_t> (b)] = n.key;
                        p.bass = n.key % 12;
                    }
                }
                off += std::max (1LL, span);
            }
        }
        return out;
    }

    Chord bestChord (const float (&weight)[12], int bassPc)
    {
        float total = 0.0f;
        int present = 0;
        for (float w : weight) { total += w; present += w > 0.0f ? 1 : 0; }
        Chord best;
        if (total <= 0.0f)
            return best;
        for (int root = 0; root < 12; ++root)
        {
            for (const auto& t : templates)
            {
                if (t.q == Quality::power && present > 2)
                    continue;                                   // a power chord only names two tones
                float in = 0.0f;
                int missing = 0;
                bool rootThere = weight[root] > 0.0f;
                for (int i = 0; i < t.n; ++i)
                {
                    const float w = weight[(root + t.tones[i]) % 12];
                    in += w;
                    missing += w > 0.0f ? 0 : 1;
                }
                const float out = total - in;
                float score = (in - 0.6f * out) / total + t.simplicity - 0.12f * static_cast<float> (missing);   // every chord tone should sound
                if (rootThere) score += 0.15f * weight[root] / total;
                if (bassPc >= 0 && bassPc == root) score += 0.2f;
                if (t.n >= 4 && weight[(root + t.tones[3]) % 12] <= 0.0f) score -= 0.5f;   // a 7th chord needs its 7th
                if ((t.q == Quality::major || t.q == Quality::minor || t.q == Quality::dom7 || t.q == Quality::min7 || t.q == Quality::maj7)
                    && weight[(root + t.tones[1]) % 12] <= 0.0f)
                    score -= 0.1f;                              // no third: a sus / power chord explains it better
                if (score > best.score || best.root < 0)
                {
                    best.root = root;
                    best.quality = t.q;
                    best.score = score;
                }
            }
        }
        return best;
    }

    std::vector<Chord> detect (const std::vector<Note>& notes, const Grid& g)
    {
        const auto profiles = beatProfiles (notes, g);
        std::vector<Chord> out (profiles.size());
        const int bars = g.bars();
        Chord previous;
        for (int bar = 0; bar < bars; ++bar)
        {
            const BeatProfile* from = profiles.data() + static_cast<size_t> (bar * g.beats);
            float w[12] = {};
            float total = 0.0f;
            addProfiles (from, g.beats, w, total);
            Chord whole = total > 0.0f ? bestChord (w, spanBass (from, g.beats)) : Chord {};
            // two halves? only when both halves sound and name different chords with conviction
            const int half = g.beats / 2;
            Chord first = whole, second = whole;
            if (g.beats >= 4 && total > 0.0f)
            {
                float w1[12] = {}, w2[12] = {};
                float t1 = 0.0f, t2 = 0.0f;
                addProfiles (from, half, w1, t1);
                addProfiles (from + half, g.beats - half, w2, t2);
                if (t1 > 0.0f && t2 > 0.0f)
                {
                    const Chord c1 = bestChord (w1, spanBass (from, half));
                    const Chord c2 = bestChord (w2, spanBass (from + half, g.beats - half));
                    if (c1 != c2 && c1.root != c2.root && c1.score > whole.score - 0.05f && c2.score > whole.score - 0.05f)
                    {
                        first = c1;
                        second = c2;
                    }
                }
            }
            for (int b = 0; b < g.beats; ++b)
            {
                Chord c = b < half || half == 0 ? first : second;
                if (c.root < 0) c = previous;                   // nothing sounding: the chord goes on
                out[static_cast<size_t> (bar * g.beats + b)] = c;
                if (c.root >= 0) previous = c;
            }
        }
        // a silence at the very start takes the chord that follows (a loop has no "before")
        if (! out.empty() && out[0].root < 0)
        {
            Chord firstNamed;
            for (const auto& c : out) if (c.root >= 0) { firstNamed = c; break; }
            for (auto& c : out) if (c.root < 0) c = firstNamed; else break;
        }
        return out;
    }

    const char* qualitySuffix (Quality q) noexcept
    {
        switch (q)
        {
            case Quality::minor: return "m";
            case Quality::dom7:  return "7";
            case Quality::min7:  return "m7";
            case Quality::maj7:  return "maj7";
            case Quality::dim:   return "dim";
            case Quality::sus4:  return "sus4";
            case Quality::power: return "5";
            default:             return "";
        }
    }

    std::string chordName (const Chord& c)
    {
        if (c.root < 0 || c.root > 11)
            return "N.C.";
        return std::string (pcNames[c.root]) + qualitySuffix (c.quality);
    }

    std::vector<int> chordTones (const Chord& c)
    {
        std::vector<int> out;
        if (c.root < 0)
            return out;
        for (const auto& t : templates)
            if (t.q == c.quality)
            {
                for (int i = 0; i < t.n; ++i) out.push_back ((c.root + t.tones[i]) % 12);
                return out;
            }
        out.push_back (c.root);
        return out;
    }
}
