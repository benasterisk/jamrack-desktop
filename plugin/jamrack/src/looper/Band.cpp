#include "Band.h"

#include <algorithm>
#include <cmath>

namespace jamrack::looper::band
{
    namespace
    {
        using chords::Chord;
        using chords::Quality;

        /** Deterministic LCG in 0..1 (test/plucks.mjs makeRng, positive half). */
        struct Rng
        {
            unsigned s;
            explicit Rng (unsigned seed) : s (seed * 2654435761u + 1u) {}
            float next() { s = s * 1664525u + 1013904223u; return static_cast<float> (s) / 4294967296.0f; }
            int jitter (int range) { return static_cast<int> (std::floor (next() * static_cast<float> (2 * range + 1))) - range; }
        };

        struct Hit { int key; float beat; int vel; int minIntensity; float lengthBeats; };

        // ---- drum patterns per bar (4 beats, folded onto the meter)
        const Hit rockDrums[] = {
            { drums::kick, 0.0f, 112, 1, 0.25f }, { drums::kick, 2.0f, 104, 1, 0.25f }, { drums::kick, 2.5f, 92, 3, 0.25f },
            { drums::snare, 1.0f, 108, 1, 0.25f }, { drums::snare, 3.0f, 110, 1, 0.25f },
            { drums::hatClosed, 0.0f, 84, 1, 0.2f }, { drums::hatClosed, 1.0f, 76, 1, 0.2f }, { drums::hatClosed, 2.0f, 84, 1, 0.2f }, { drums::hatClosed, 3.0f, 76, 1, 0.2f },
            { drums::hatClosed, 0.5f, 64, 2, 0.2f }, { drums::hatClosed, 1.5f, 64, 2, 0.2f }, { drums::hatClosed, 2.5f, 64, 2, 0.2f }, { drums::hatOpen, 3.5f, 72, 3, 0.4f },
        };
        const Hit popDrums[] = {
            { drums::kick, 0.0f, 110, 1, 0.25f }, { drums::kick, 1.5f, 96, 2, 0.25f }, { drums::kick, 2.0f, 104, 1, 0.25f },
            { drums::snare, 1.0f, 104, 1, 0.25f }, { drums::snare, 3.0f, 106, 1, 0.25f }, { drums::clap, 3.0f, 80, 3, 0.25f },
            { drums::hatClosed, 0.0f, 80, 1, 0.2f }, { drums::hatClosed, 0.5f, 60, 1, 0.2f }, { drums::hatClosed, 1.0f, 74, 1, 0.2f }, { drums::hatClosed, 1.5f, 60, 1, 0.2f },
            { drums::hatClosed, 2.0f, 80, 1, 0.2f }, { drums::hatClosed, 2.5f, 60, 1, 0.2f }, { drums::hatClosed, 3.0f, 74, 1, 0.2f }, { drums::hatClosed, 3.5f, 60, 1, 0.2f },
            { drums::hatClosed, 0.25f, 44, 3, 0.1f }, { drums::hatClosed, 1.25f, 44, 3, 0.1f }, { drums::hatClosed, 2.25f, 44, 3, 0.1f }, { drums::hatClosed, 3.25f, 44, 3, 0.1f },
            { drums::hatClosed, 0.75f, 44, 3, 0.1f }, { drums::hatClosed, 1.75f, 44, 3, 0.1f }, { drums::hatClosed, 2.75f, 44, 3, 0.1f }, { drums::hatClosed, 3.75f, 44, 3, 0.1f },
        };
        const Hit funkDrums[] = {
            { drums::kick, 0.0f, 116, 1, 0.2f }, { drums::kick, 0.75f, 96, 2, 0.2f }, { drums::kick, 2.5f, 104, 1, 0.2f }, { drums::kick, 3.75f, 88, 3, 0.2f },
            { drums::snare, 1.0f, 110, 1, 0.2f }, { drums::snare, 3.0f, 110, 1, 0.2f }, { drums::snare, 1.75f, 46, 2, 0.1f }, { drums::snare, 2.25f, 40, 3, 0.1f },
            { drums::hatClosed, 0.0f, 90, 1, 0.1f }, { drums::hatClosed, 0.25f, 50, 2, 0.1f }, { drums::hatClosed, 0.5f, 70, 1, 0.1f }, { drums::hatClosed, 0.75f, 50, 2, 0.1f },
            { drums::hatClosed, 1.0f, 80, 1, 0.1f }, { drums::hatClosed, 1.25f, 50, 2, 0.1f }, { drums::hatClosed, 1.5f, 70, 1, 0.1f }, { drums::hatOpen, 1.75f, 70, 3, 0.25f },
            { drums::hatClosed, 2.0f, 90, 1, 0.1f }, { drums::hatClosed, 2.25f, 50, 2, 0.1f }, { drums::hatClosed, 2.5f, 70, 1, 0.1f }, { drums::hatClosed, 2.75f, 50, 2, 0.1f },
            { drums::hatClosed, 3.0f, 80, 1, 0.1f }, { drums::hatClosed, 3.25f, 50, 2, 0.1f }, { drums::hatOpen, 3.5f, 76, 1, 0.3f }, { drums::hatClosed, 3.75f, 50, 2, 0.1f },
        };
        // shuffle: swung eighths (the "and" sits at 2/3 of the beat)
        const Hit shuffleDrums[] = {
            { drums::kick, 0.0f, 108, 1, 0.25f }, { drums::kick, 2.0f, 100, 1, 0.25f }, { drums::kick, 2.667f, 84, 3, 0.25f },
            { drums::snare, 1.0f, 100, 1, 0.25f }, { drums::snare, 3.0f, 104, 1, 0.25f },
            { drums::ride, 0.0f, 86, 1, 0.3f }, { drums::ride, 0.667f, 64, 1, 0.2f }, { drums::ride, 1.0f, 80, 1, 0.3f }, { drums::ride, 1.667f, 64, 1, 0.2f },
            { drums::ride, 2.0f, 86, 1, 0.3f }, { drums::ride, 2.667f, 64, 1, 0.2f }, { drums::ride, 3.0f, 80, 1, 0.3f }, { drums::ride, 3.667f, 64, 1, 0.2f },
            { drums::hatPedal, 1.0f, 60, 2, 0.2f }, { drums::hatPedal, 3.0f, 60, 2, 0.2f },
        };
        const Hit balladDrums[] = {
            { drums::kick, 0.0f, 100, 1, 0.3f }, { drums::kick, 2.5f, 80, 2, 0.3f },
            { drums::rim, 1.0f, 84, 1, 0.2f }, { drums::rim, 3.0f, 84, 1, 0.2f }, { drums::snare, 3.0f, 90, 3, 0.25f },
            { drums::hatClosed, 0.0f, 64, 1, 0.2f }, { drums::hatClosed, 1.0f, 56, 1, 0.2f }, { drums::hatClosed, 2.0f, 64, 1, 0.2f }, { drums::hatClosed, 3.0f, 56, 1, 0.2f },
            { drums::hatClosed, 0.5f, 40, 2, 0.2f }, { drums::hatClosed, 1.5f, 40, 2, 0.2f }, { drums::hatClosed, 2.5f, 40, 2, 0.2f }, { drums::hatClosed, 3.5f, 40, 2, 0.2f },
        };
        // bossa nova: the kick / pedal pattern (1, and-of-2, 3, and-of-4), the rim clave, hats on eighths
        const Hit bossaDrums[] = {
            { drums::kick, 0.0f, 96, 1, 0.3f }, { drums::kick, 1.5f, 84, 1, 0.3f }, { drums::kick, 2.0f, 96, 1, 0.3f }, { drums::kick, 3.5f, 84, 1, 0.3f },
            { drums::rim, 0.0f, 80, 1, 0.2f }, { drums::rim, 1.5f, 76, 1, 0.2f }, { drums::rim, 3.0f, 80, 1, 0.2f },
            { drums::hatClosed, 0.0f, 70, 1, 0.2f }, { drums::hatClosed, 0.5f, 54, 1, 0.2f }, { drums::hatClosed, 1.0f, 66, 1, 0.2f }, { drums::hatClosed, 1.5f, 54, 1, 0.2f },
            { drums::hatClosed, 2.0f, 70, 1, 0.2f }, { drums::hatClosed, 2.5f, 54, 1, 0.2f }, { drums::hatClosed, 3.0f, 66, 1, 0.2f }, { drums::hatClosed, 3.5f, 54, 1, 0.2f },
            { drums::hatClosed, 0.25f, 36, 3, 0.1f }, { drums::hatClosed, 1.25f, 36, 3, 0.1f }, { drums::hatClosed, 2.25f, 36, 3, 0.1f }, { drums::hatClosed, 3.25f, 36, 3, 0.1f },
        };
        // the second bar of the bossa clave answers the first
        const Hit bossaDrumsB[] = {
            { drums::kick, 0.0f, 96, 1, 0.3f }, { drums::kick, 1.5f, 84, 1, 0.3f }, { drums::kick, 2.0f, 96, 1, 0.3f }, { drums::kick, 3.5f, 84, 1, 0.3f },
            { drums::rim, 1.0f, 80, 1, 0.2f }, { drums::rim, 2.5f, 76, 1, 0.2f },
            { drums::hatClosed, 0.0f, 70, 1, 0.2f }, { drums::hatClosed, 0.5f, 54, 1, 0.2f }, { drums::hatClosed, 1.0f, 66, 1, 0.2f }, { drums::hatClosed, 1.5f, 54, 1, 0.2f },
            { drums::hatClosed, 2.0f, 70, 1, 0.2f }, { drums::hatClosed, 2.5f, 54, 1, 0.2f }, { drums::hatClosed, 3.0f, 66, 1, 0.2f }, { drums::hatClosed, 3.5f, 54, 1, 0.2f },
        };

        template <size_t N>
        void drumBar (const Hit (&hits)[N], long long barStart, const chords::Grid& g, const Options& o, Rng& rng, std::vector<GenNote>& out)
        {
            for (const auto& h : hits)
            {
                if (h.minIntensity > o.intensity || h.beat >= static_cast<float> (g.beats))
                    continue;
                GenNote n;
                n.start = barStart + static_cast<long long> (std::llround (h.beat * static_cast<double> (g.beat)));
                n.length = std::max (1LL, static_cast<long long> (std::llround (h.lengthBeats * static_cast<double> (g.beat))));
                n.key = h.key;
                n.velocity = std::clamp (h.vel + rng.jitter (6), 1, 127);
                out.push_back (n);
            }
        }

        // ---- the bass
        int rootKey (const Chord& c, const Options& o)
        {
            if (c.root < 0) return -1;
            int k = o.bassLow + ((c.root - o.bassLow) % 12 + 12) % 12;      // the root in [bassLow, bassLow + 12)
            return k;
        }

        int fifthKey (const Chord& c, const Options& o)
        {
            const int r = rootKey (c, o);
            if (r < 0) return -1;
            const int fifth = c.quality == Quality::dim ? 6 : 7;
            // the fifth below when the root sits high in the range (keeps the line low)
            return r + fifth - (r + fifth >= o.bassLow + 12 ? 12 : 0);
        }

        int thirdKey (const Chord& c, const Options& o)
        {
            const int r = rootKey (c, o);
            if (r < 0) return -1;
            const bool minor = c.quality == Quality::minor || c.quality == Quality::min7 || c.quality == Quality::dim;
            const int third = c.quality == Quality::sus4 ? 5 : (c.quality == Quality::power ? 7 : (minor ? 3 : 4));
            return r + third - (r + third >= o.bassLow + 12 ? 12 : 0);
        }

        int seventhOrSixth (const Chord& c, const Options& o)
        {
            const int r = rootKey (c, o);
            if (r < 0) return -1;
            const int step = (c.quality == Quality::dom7 || c.quality == Quality::min7) ? 10 : (c.quality == Quality::maj7 ? 11 : 9);
            return r + step - (r + step >= o.bassLow + 12 ? 12 : 0);
        }

        const Chord& chordAt (const std::vector<Chord>& perBeat, int beatIndex)
        {
            static const Chord none;
            if (perBeat.empty()) return none;
            const int n = static_cast<int> (perBeat.size());
            return perBeat[static_cast<size_t> (((beatIndex % n) + n) % n)];
        }

        void bassNote (std::vector<GenNote>& out, long long start, long long length, int key, int vel, Rng& rng)
        {
            if (key < 0) return;
            GenNote n;
            n.start = start;
            n.length = std::max (1LL, length);
            n.key = key;
            n.velocity = std::clamp (vel + rng.jitter (5), 1, 127);
            out.push_back (n);
        }

        /** The note that leads into the next chord's root: a step below (or above) it. */
        int approachKey (const Chord& next, const Chord& current, const Options& o)
        {
            const int target = rootKey (next, o);
            if (target < 0) return -1;
            if (next == current) return fifthKey (current, o);
            const int below = target - 1 >= o.bassLow ? target - 1 : target + 11;   // a half step below, or above the octave
            return below;
        }

        void bassBar (const std::vector<Chord>& perBeat, int bar, const chords::Grid& g, const Options& o, Rng& rng, std::vector<GenNote>& out)
        {
            const long long b0 = static_cast<long long> (bar) * g.bar;
            const double beat = static_cast<double> (g.beat);
            const int firstBeat = bar * g.beats;
            const auto at = [&] (float beatPos) { return b0 + static_cast<long long> (std::llround (beatPos * beat)); };
            const auto chordOn = [&] (float beatPos) -> const Chord& { return chordAt (perBeat, firstBeat + static_cast<int> (std::floor (beatPos))); };
            const auto changesAt = [&] (int beatInBar) { return beatInBar + 1 < g.beats ? chordAt (perBeat, firstBeat + beatInBar + 1) != chordAt (perBeat, firstBeat + beatInBar)
                                                                                      : chordAt (perBeat, firstBeat + g.beats) != chordAt (perBeat, firstBeat + beatInBar); };
            const long long eighth = g.beat / 2, quarter = g.beat, sixteenth = g.beat / 4;
            switch (o.style)
            {
                case Style::rock:
                    for (int b = 0; b < g.beats; ++b)
                    {
                        const Chord& c = chordOn (static_cast<float> (b));
                        if (o.intensity == 1)
                            bassNote (out, at ((float) b), quarter - sixteenth, rootKey (c, o), 100, rng);
                        else
                        {
                            bassNote (out, at ((float) b), eighth - sixteenth / 2, rootKey (c, o), 104, rng);
                            const bool last = b == g.beats - 1;
                            const int key = last && o.intensity == 3 ? approachKey (chordAt (perBeat, firstBeat + g.beats), c, o)
                                          : (b == g.beats - 1 && o.intensity >= 2 ? fifthKey (c, o) : rootKey (c, o));
                            bassNote (out, at ((float) b + 0.5f), eighth - sixteenth / 2, key, 88, rng);
                        }
                    }
                    break;
                case Style::pop:
                    for (int b = 0; b < g.beats; ++b)
                    {
                        const Chord& c = chordOn (static_cast<float> (b));
                        if (b % 2 == 0)
                            bassNote (out, at ((float) b), quarter + eighth - sixteenth, rootKey (c, o), 102, rng);
                        else
                        {
                            bassNote (out, at ((float) b + 0.5f), eighth - sixteenth / 2, o.intensity >= 2 ? fifthKey (c, o) : rootKey (c, o), 86, rng);
                            if (o.intensity == 3 && changesAt (b))
                                bassNote (out, at ((float) b + 0.75f), sixteenth, approachKey (chordAt (perBeat, firstBeat + b + 1), c, o), 80, rng);
                        }
                    }
                    break;
                case Style::funk:
                    for (int b = 0; b < g.beats; ++b)
                    {
                        const Chord& c = chordOn (static_cast<float> (b));
                        const int r = rootKey (c, o);
                        if (b % 2 == 0)
                        {
                            bassNote (out, at ((float) b), sixteenth, r, 112, rng);
                            if (o.intensity >= 2) bassNote (out, at ((float) b + 0.75f), sixteenth, r >= 0 ? r + 12 - (r + 12 >= o.bassLow + 17 ? 12 : 0) : -1, 84, rng);
                        }
                        else
                        {
                            bassNote (out, at ((float) b + 0.5f), sixteenth, r, 96, rng);
                            if (o.intensity >= 2) bassNote (out, at ((float) b + 0.75f), sixteenth, fifthKey (c, o), 78, rng);
                            if (o.intensity == 3) bassNote (out, at ((float) b + 0.25f), sixteenth / 2, seventhOrSixth (c, o), 60, rng);
                        }
                    }
                    break;
                case Style::shuffle:
                {
                    // a walking line: root, third, fifth, sixth / seventh, up one bar, down the next on the same chord
                    const Chord& c0 = chordOn (0.0f);
                    const bool same = bar > 0 && chordAt (perBeat, firstBeat - 1) == c0;
                    const int up[4] = { rootKey (c0, o), thirdKey (c0, o), fifthKey (c0, o), seventhOrSixth (c0, o) };
                    for (int b = 0; b < g.beats; ++b)
                    {
                        const Chord& c = chordOn (static_cast<float> (b));
                        int key = up[b % 4];
                        if (same && (bar % 2) == 1) key = up[(3 - b % 4)];
                        if (c != c0) key = b % 2 == 0 ? rootKey (c, o) : fifthKey (c, o);
                        if (b == g.beats - 1 && changesAt (b)) key = approachKey (chordAt (perBeat, firstBeat + g.beats), c, o);
                        bassNote (out, at ((float) b), o.intensity >= 2 ? quarter - sixteenth / 2 : quarter - sixteenth, key, 98, rng);
                        if (o.intensity == 3 && b % 2 == 1)
                            bassNote (out, at ((float) b + 0.667f), g.beat / 3, key, 70, rng);
                    }
                    break;
                }
                case Style::ballad:
                {
                    const Chord& c0 = chordOn (0.0f);
                    int b = 0;
                    while (b < g.beats)
                    {
                        const Chord& c = chordOn (static_cast<float> (b));
                        int end = b + 1;
                        while (end < g.beats && chordOn (static_cast<float> (end)) == c) ++end;
                        const long long len = static_cast<long long> (end - b) * g.beat;
                        if (o.intensity >= 2 && end - b >= 2)
                        {
                            bassNote (out, at ((float) b), len / 2 - sixteenth, rootKey (c, o), 92, rng);
                            bassNote (out, at ((float) b + (end - b) / 2.0f), len - len / 2 - sixteenth, o.intensity == 3 ? thirdKey (c, o) : fifthKey (c, o), 80, rng);
                        }
                        else
                            bassNote (out, at ((float) b), len - sixteenth, rootKey (c, o), 92, rng);
                        b = end;
                    }
                    (void) c0;
                    break;
                }
                case Style::bossa:
                default:
                    for (int b = 0; b < g.beats; b += 2)
                    {
                        const Chord& c = chordOn (static_cast<float> (b));
                        bassNote (out, at ((float) b), quarter + eighth - sixteenth, rootKey (c, o), 98, rng);
                        if (b + 1 < g.beats)
                        {
                            const Chord& c2 = chordOn (static_cast<float> (b + 1));
                            bassNote (out, at ((float) b + 1.5f), eighth - sixteenth / 2, o.intensity >= 2 ? fifthKey (c2, o) : rootKey (c2, o), 84, rng);
                        }
                    }
                    break;
            }
        }
    }

    const char* styleName (Style s) noexcept
    {
        switch (s)
        {
            case Style::rock:    return "ROCK";
            case Style::pop:     return "POP";
            case Style::funk:    return "FUNK";
            case Style::shuffle: return "SHUFFLE";
            case Style::ballad:  return "BALLAD";
            case Style::bossa:   return "BOSSA";
            default:             return "?";
        }
    }

    void generate (const std::vector<Chord>& perBeat, const chords::Grid& g, const Options& o,
                   std::vector<GenNote>& bass, std::vector<GenNote>& drumsOut)
    {
        bass.clear();
        drumsOut.clear();
        const int bars = g.bars();
        if (bars <= 0 || g.beat <= 0 || perBeat.empty())
            return;
        Rng rng (o.seed);
        for (int bar = 0; bar < bars; ++bar)
        {
            const long long b0 = static_cast<long long> (bar) * g.bar;
            switch (o.style)
            {
                case Style::rock:    drumBar (rockDrums, b0, g, o, rng, drumsOut); break;
                case Style::pop:     drumBar (popDrums, b0, g, o, rng, drumsOut); break;
                case Style::funk:    drumBar (funkDrums, b0, g, o, rng, drumsOut); break;
                case Style::shuffle: drumBar (shuffleDrums, b0, g, o, rng, drumsOut); break;
                case Style::ballad:  drumBar (balladDrums, b0, g, o, rng, drumsOut); break;
                case Style::bossa:
                default:             if (bar % 2 == 0) drumBar (bossaDrums, b0, g, o, rng, drumsOut); else drumBar (bossaDrumsB, b0, g, o, rng, drumsOut); break;
            }
            if (bar == 0 && o.intensity == 3 && o.style != Style::ballad && o.style != Style::bossa)
            {
                GenNote crash;
                crash.start = 0;
                crash.length = g.beat;
                crash.key = drums::crash;
                crash.velocity = 96;
                drumsOut.push_back (crash);
            }
            bassBar (perBeat, bar, g, o, rng, bass);
        }
        const auto byStart = [] (const GenNote& a, const GenNote& b) { return a.start < b.start || (a.start == b.start && a.key < b.key); };
        std::stable_sort (bass.begin(), bass.end(), byStart);
        std::stable_sort (drumsOut.begin(), drumsOut.end(), byStart);
        // nothing may start beyond the loop
        const auto inside = [&g] (const GenNote& n) { return n.start >= 0 && n.start < g.length; };
        bass.erase (std::remove_if (bass.begin(), bass.end(), [&] (const GenNote& n) { return ! inside (n); }), bass.end());
        drumsOut.erase (std::remove_if (drumsOut.begin(), drumsOut.end(), [&] (const GenNote& n) { return ! inside (n); }), drumsOut.end());
    }
}
