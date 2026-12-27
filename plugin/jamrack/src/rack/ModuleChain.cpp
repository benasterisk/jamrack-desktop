#include "ModuleChain.h"

namespace jamrack::rack
{
    namespace
    {
        constexpr double pi = 3.14159265358979323846;
    }

    void ModuleChain::prepare (double sampleRate) noexcept
    {
        sr = sampleRate > 0 ? sampleRate : 48000.0;
        coef20 = 1.0 - std::exp (-1.0 / (0.02 * sr));
        coef15 = 1.0 - std::exp (-1.0 / (0.015 * sr));
        coefCtl = 1.0 - std::exp (-(double) controlRate / (0.02 * sr));
        reset (target);
    }

    void ModuleChain::reset (const ChainTargets& t) noexcept
    {
        target = t;
        cut = cutoffHz (t.cutoff);
        qDb = 0.3 + t.reso * t.reso * 17.0;
        gain = t.gain;
        pan = t.pan;
        mute = t.audible ? 1.0 : 0.0;
        rev = t.rev;
        del = t.del;
        ic1L = ic2L = ic1R = ic2R = 0.0;
        ctlLeft = 0;
        updateFilter();
    }

    void ModuleChain::updateFilter() noexcept
    {
        double fc = cut < 20.0 ? 20.0 : (cut > 0.49 * sr ? 0.49 * sr : cut);
        const double g = std::tan (pi * fc / sr);
        const double k = qInvFromDb (qDb);
        a1 = 1.0 / (1.0 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }

    bool ModuleChain::isAtRest() const noexcept
    {
        const double state = std::abs (ic1L) + std::abs (ic2L) + std::abs (ic1R) + std::abs (ic2R);
        return state < 1e-9 || (mute < 1e-6 && ! target.audible) || (gain < 1e-9 && target.gain <= 0.0);
    }

    void ModuleChain::process (float* inL, float* inR, int n,
                               float* dryL, float* dryR, float* revL, float* revR, float* delL, float* delR) noexcept
    {
        const double cutT = cutoffHz (target.cutoff);
        const double qT = 0.3 + target.reso * target.reso * 17.0;
        const double muteT = target.audible ? 1.0 : 0.0;
        for (int i = 0; i < n; ++i)
        {
            if (ctlLeft <= 0)
            {
                cut += (cutT - cut) * coefCtl;
                qDb += (qT - qDb) * coefCtl;
                pan += (target.pan - pan) * coefCtl;
                updateFilter();
                // StereoPannerNode with a stereo input (Web Audio spec): pan <= 0 keeps L
                // and moves R into it, pan > 0 the reverse
                if (pan <= 0.0)
                {
                    const double x = (pan + 1.0) * 0.5 * pi;
                    panLL = 1.0; panRL = std::cos (x); panRR = std::sin (x); panLR = 0.0;
                }
                else
                {
                    const double x = pan * 0.5 * pi;
                    panLL = std::cos (x); panRL = 0.0; panRR = 1.0; panLR = std::sin (x);
                }
                ctlLeft = controlRate;
            }
            --ctlLeft;

            // TPT state-variable low-pass, both channels
            double l, r;
            {
                const double v3 = inL[i] - ic2L;
                const double v1 = a1 * ic1L + a2 * v3;
                const double v2 = ic2L + a2 * ic1L + a3 * v3;
                ic1L = 2.0 * v1 - ic1L;
                ic2L = 2.0 * v2 - ic2L;
                l = v2;
            }
            {
                const double v3 = inR[i] - ic2R;
                const double v1 = a1 * ic1R + a2 * v3;
                const double v2 = ic2R + a2 * ic1R + a3 * v3;
                ic1R = 2.0 * v1 - ic1R;
                ic2R = 2.0 * v2 - ic2R;
                r = v2;
            }

            gain += (target.gain - gain) * coef20;
            mute += (muteT - mute) * coef15;
            rev += (target.rev - rev) * coef20;
            del += (target.del - del) * coef20;

            l *= gain;
            r *= gain;
            const double outL = (l * panLL + r * panRL) * mute;
            const double outR = (r * panRR + l * panLR) * mute;

            dryL[i] += (float) outL;
            dryR[i] += (float) outR;
            revL[i] += (float) (outL * rev);
            revR[i] += (float) (outR * rev);
            delL[i] += (float) (outL * del);
            delR[i] += (float) (outR * del);
        }
    }
}
