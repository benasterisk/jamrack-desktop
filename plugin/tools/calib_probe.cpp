// calib_probe: the C++ side of the calibration oracle (test/poly-calibrate-oracle.mjs).
//
//   calib_probe <dir> <out.json>
//
// Reads <dir>/cases.txt ("<name> <midi> <role>" per line, role = open<s> | fret<s> | -),
// runs PluckCapture (dsp/poly/calibrate) on <dir>/<name>.wav in blocks of 128 samples
// exactly as the JS does, then makeProfile() from the open<s> / fret<s> results, and writes
// the same JSON as the JS (numbers with 17 significant digits: exact round trip).
#include "dump_common.h"
#include "midpluck/poly/calibrate.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace midpluck;
using namespace midpluck::poly;

// dump_common.cpp's JSON writer refers to the POLY dump's rule text (dump_poly.cpp, not linked here)
std::string midpluck::dump::polyRuleJson (const Options&) { return "{}"; }

namespace
{
    constexpr int BLOCK = 128;

    std::string num (double x)
    {
        if (x != x) return "NaN";
        char b[64];
        std::snprintf (b, sizeof (b), "%.17g", x);
        return b;
    }

    const char* errorName (PluckError e)
    {
        switch (e)
        {
            case PluckError::tooQuiet:   return "tooQuiet";
            case PluckError::noPartials: return "noPartials";
            case PluckError::wrongNote:  return "wrongNote";
            case PluckError::timeout:    return "timeout";
            default:                     return "none";
        }
    }

    const char* stateName (PluckCapture::State s)
    {
        switch (s)
        {
            case PluckCapture::State::armed:    return "armed";
            case PluckCapture::State::captured: return "captured";
            default:                            return "quiet";
        }
    }

    struct Case { std::string name; int midi = 0; std::string role; };

    std::vector<Case> readCases (const std::string& path)
    {
        std::ifstream in (path);
        if (! in) throw std::runtime_error ("cannot read " + path);
        std::vector<Case> out;
        std::string line;
        while (std::getline (in, line))
        {
            std::istringstream ss (line);
            Case c;
            if (ss >> c.name >> c.midi >> c.role) out.push_back (c);
        }
        return out;
    }

    void writeCase (std::ostringstream& o, const PluckCapture& cap)
    {
        o << "{\"state\":\"" << stateName (cap.state()) << "\",\"onset\":" << cap.onset()
          << ",\"levelDb\":" << num (cap.levelDb()) << ",\"peakDb\":" << num (cap.peakDb())
          << ",\"done\":" << (cap.done() ? "true" : "false");
        if (cap.done())
        {
            const PluckResult& r = cap.result();
            o << ",\"ok\":" << (r.ok ? "true" : "false") << ",\"error\":\"" << errorName (r.error) << "\"";
            if (r.ok)
            {
                o << ",\"B\":" << num (r.B) << ",\"f0\":" << num (r.f0) << ",\"cents\":" << num (r.cents) << ",\"n\":" << r.n << ",\"amps\":[";
                for (int i = 0; i < CAL_N_MAX; i++) o << (i ? "," : "") << num (r.amps[i]);
                o << "],\"resLevelDb\":" << num (r.levelDb);
            }
            else
            {
                if (r.error != PluckError::timeout) o << ",\"resLevelDb\":" << num (r.levelDb);
                if (r.error == PluckError::wrongNote) o << ",\"heardMidi\":" << r.heardMidi << ",\"cents\":" << num (r.cents);
            }
        }
        o << "}";
    }
}

int main (int argc, char** argv)
{
    if (argc != 3)
    {
        std::fprintf (stderr, "usage: calib_probe <dir> <out.json>\n");
        return 2;
    }
    try
    {
        const std::string dir = argv[1];
        const auto cases = readCases (dir + "/cases.txt");
        PluckResult open[6] = {}, fret12[6] = {};
        std::ostringstream o;
        o << "{\"label\":\"calibrate\",\"cases\":{";
        bool first = true;
        for (const auto& c : cases)
        {
            const dump::Wav wav = dump::readWav (dir + "/" + c.name + ".wav");
            PluckCapture cap (wav.rate, c.midi);
            const int total = static_cast<int> (wav.samples.size());
            for (int at = 0; at < total && ! cap.done(); at += BLOCK)
                cap.push (wav.samples.data() + at, std::min (BLOCK, total - at));
            o << (first ? "" : ",") << "\"" << c.name << "\":";
            writeCase (o, cap);
            first = false;
            if (c.role.size() == 5 && c.role[4] >= '0' && c.role[4] <= '5' && cap.done())
            {
                const int s = c.role[4] - '0';
                if (c.role.rfind ("open", 0) == 0) open[s] = cap.result();
                else if (c.role.rfind ("fret", 0) == 0) fret12[s] = cap.result();
            }
        }
        const CalibratedProfile p = makeProfile (open, fret12);
        o << "},\"profile\":{\"bLaw\":[";
        for (int s = 0; s < 6; s++) o << (s ? "," : "") << "[" << num (p.profile.bLaw[s][0]) << "," << num (p.profile.bLaw[s][1]) << "]";
        o << "],\"prof\":[";
        for (int s = 0; s < 6; s++)
        {
            o << (s ? "," : "") << "[";
            for (int i = 0; i < PROFILE_PARTIALS; i++) o << (i ? "," : "") << num (p.profile.prof[s][i]);
            o << "]";
        }
        o << "],\"tuning\":[";
        for (int s = 0; s < 6; s++) o << (s ? "," : "") << (p.measured[s] ? num (p.tuning[s]) : std::string ("\"generic\""));
        o << "],\"measured\":[";
        for (int s = 0; s < 6; s++) o << (s ? "," : "") << (p.measured[s] ? "true" : "false");
        o << "],\"valid\":" << (validProfile (p.profile) ? "true" : "false") << "}}\n";
        std::ofstream out (argv[2]);
        if (! out) throw std::runtime_error (std::string ("cannot write ") + argv[2]);
        out << o.str();
        std::printf ("calib_probe: %zu cases -> %s\n", cases.size(), argv[2]);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf (stderr, "calib_probe: %s\n", e.what());
        return 1;
    }
}
