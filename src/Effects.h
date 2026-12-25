// Stutter Pop - compact, allocation-free (after prepare) effect DSP.
// No per-sample transcendental functions: the MPC is a slow ARM device.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sp::dsp
{
constexpr double kPi = 3.14159265358979323846;

inline float lerpf (float a, float b, float t) { return a + (b - a) * t; }

// sin(2*pi*phase), any phase, max error ~0.001 (parabolic approximation)
inline float fastSin01 (double phase)
{
    double q = phase - std::floor (phase);
    float sign = 1.0f;
    if (q >= 0.5) { q -= 0.5; sign = -1.0f; }
    const float x = (float) (q * 2.0);
    float y = 4.0f * x * (1.0f - x);
    y += 0.225f * (y * y - y);
    return sign * y;
}

inline float fastTanh (float x)
{
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

struct DelayLine
{
    std::vector<float> buf;
    int mask = 0, w = 0;

    void prepare (int minSize)
    {
        int n = 1;
        while (n < minSize) n <<= 1;
        buf.assign ((size_t) n, 0.0f);
        mask = n - 1;
        w = 0;
    }
    void clear() { std::fill (buf.begin(), buf.end(), 0.0f); }
    void push (float x) { buf[(size_t) w] = x; w = (w + 1) & mask; }
    // d = samples behind the newest sample (>= 0)
    float read (double d) const
    {
        d = std::clamp (d, 0.0, (double) mask - 2.0);
        const double rp = (double) w - 1.0 - d;
        const double fl = std::floor (rp);
        const int i0 = (int) fl;
        const float t = (float) (rp - fl);
        return lerpf (buf[(size_t) (i0 & mask)], buf[(size_t) ((i0 + 1) & mask)], t);
    }
};

inline float lfoWave (double phase, int type)
{
    phase -= std::floor (phase);
    switch (type)
    {
        case 1:  return (float) (phase < 0.5 ? phase * 4.0 - 1.0 : 3.0 - phase * 4.0); // triangle
        case 2:  return (float) (phase * 2.0 - 1.0);                                   // saw
        case 3:  return phase < 0.5 ? 1.0f : -1.0f;                                    // square
        default: return fastSin01 (phase);
    }
}

struct Svf
{
    double ic1 = 0, ic2 = 0, g = 0, k = 1, a1 = 0, a2 = 0, a3 = 0;
    void set (double fc, double q, double sr)
    {
        fc = std::clamp (fc, 10.0, sr * 0.45);
        g = std::tan (kPi * fc / sr);
        k = 1.0 / std::max (0.1, q);
        a1 = 1.0 / (1.0 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    void reset() { ic1 = ic2 = 0; }
    void tick (double x, double& lp, double& bp, double& hp)
    {
        const double v3 = x - ic2;
        const double v1 = a1 * ic1 + a2 * v3;
        const double v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0 * v1 - ic1;
        ic2 = 2.0 * v2 - ic2;
        lp = v2; bp = v1; hp = x - k * v1 - v2;
    }
};

// ---------------------------------------------------------------- simple effects

struct Crusher
{
    float q = 32768.0f, mix = 1.0f;
    void set (double bits, double m) { q = (float) std::pow (2.0, std::clamp (bits, 1.0, 24.0) - 1.0); mix = (float) std::clamp (m, 0.0, 1.0); }
    void process (float& l, float& r) const
    {
        l = lerpf (l, std::round (l * q) / q, mix);
        r = lerpf (r, std::round (r * q) / q, mix);
    }
};

struct Lofi
{
    double inc = 1.0, ph = 0.0;
    float hl = 0, hr = 0, mix = 1.0f;
    void set (double rate, double m, double sr) { inc = std::clamp (rate, 20.0, sr) / sr; mix = (float) std::clamp (m, 0.0, 1.0); }
    void process (float& l, float& r)
    {
        ph += inc;
        if (ph >= 1.0) { ph -= std::floor (ph); hl = l; hr = r; }
        l = lerpf (l, hl, mix);
        r = lerpf (r, hr, mix);
    }
};

struct Filter
{
    enum Type { LP, HP } type = LP;
    Svf fl, fr;
    float mix = 1.0f;
    void set (double fc, double q, double m, double sr) { fl.set (fc, q, sr); fr.set (fc, q, sr); mix = (float) std::clamp (m, 0.0, 1.0); }
    void reset() { fl.reset(); fr.reset(); }
    void process (float& l, float& r)
    {
        double lp, bp, hp;
        fl.tick (l, lp, bp, hp); const float yl = (float) (type == LP ? lp : hp);
        fr.tick (r, lp, bp, hp); const float yr = (float) (type == LP ? lp : hp);
        l = lerpf (l, yl, mix);
        r = lerpf (r, yr, mix);
    }
};

struct BandEdges
{
    Filter hp, lp;
    BandEdges() { hp.type = Filter::HP; lp.type = Filter::LP; }
    void set (double lowCut, double highCut, double lowQ, double highQ, double sr)
    {
        hp.set (lowCut, lowQ, 1.0, sr);
        lp.set (std::max (lowCut * 1.05, highCut), highQ, 1.0, sr);
    }
    void reset() { hp.reset(); lp.reset(); }
    void process (float& l, float& r) { hp.process (l, r); lp.process (l, r); }
};

// Flanger / chorus: modulated delay with feedback
struct ModDelay
{
    DelayLine dl, dr;
    double sr = 44100, phase = 0, rateHz = 0.5;
    double baseS = 40, widthS = 40, fb = 0, voiceSpread = 0.5, stereoSpread = 0.5;
    int wave = 0, voices = 1;
    float mix = 0.5f, fbl = 0, fbr = 0;

    void prepare (double s) { sr = s; dl.prepare ((int) (s * 0.12)); dr.prepare ((int) (s * 0.12)); }
    void reset() { dl.clear(); dr.clear(); fbl = fbr = 0; }
    void set (double delaySec, double rate, double widthSec, double feedback, double m, double vs, double ss, int waveform, int numVoices)
    {
        baseS = std::clamp (delaySec, 0.0001, 0.05) * sr;
        widthS = std::clamp (widthSec, 0.0, 0.05) * sr;
        rateHz = std::clamp (rate, 0.001, 60.0);
        fb = std::clamp (feedback, -0.95, 0.95);
        mix = (float) std::clamp (m, 0.0, 1.0);
        voiceSpread = std::clamp (vs, 0.0, 1.0);
        stereoSpread = std::clamp (ss, 0.0, 1.0);
        wave = waveform; voices = numVoices;
    }
    void process (float& l, float& r)
    {
        phase += rateHz / sr;
        if (phase >= 1.0) phase -= 1.0;
        dl.push (l + fbl * (float) fb);
        dr.push (r + fbr * (float) fb);
        float wl = 0, wr = 0;
        for (int v = 0; v < voices; ++v)
        {
            const double vp = phase + v * voiceSpread * 0.5;
            const double ml = 0.5 * (1.0 + lfoWave (vp, wave));
            const double mr = 0.5 * (1.0 + lfoWave (vp + stereoSpread * 0.5, wave));
            wl += dl.read (baseS + widthS * ml);
            wr += dr.read (baseS + widthS * mr);
        }
        wl /= (float) voices; wr /= (float) voices;
        fbl = wl; fbr = wr;
        l = lerpf (l, wl, mix);
        r = lerpf (r, wr, mix);
    }
};

struct Comb
{
    DelayLine dl, dr;
    double sr = 44100, dS = 88, dRS = 88, fb = 0.5;
    float mix = 0.5f, sign = 1.0f;
    void prepare (double s) { sr = s; dl.prepare ((int) (s * 0.11)); dr.prepare ((int) (s * 0.11)); }
    void reset() { dl.clear(); dr.clear(); }
    void set (double freq, double spacing, double feedback, double m, bool inverted)
    {
        const double f = std::clamp (freq, 10.0, sr * 0.45);
        dS = sr / f;
        dRS = dS * (1.0 + std::clamp (spacing, -1.0, 1.0) * 0.25);
        fb = std::clamp (feedback, -0.97, 0.97);
        mix = (float) std::clamp (m, 0.0, 1.0);
        sign = inverted ? -1.0f : 1.0f;
    }
    void process (float& l, float& r)
    {
        const float yl = l + sign * (float) fb * dl.read (dS - 1.0);
        const float yr = r + sign * (float) fb * dr.read (dRS - 1.0);
        dl.push (yl); dr.push (yr);
        l = lerpf (l, yl * 0.5f, mix);
        r = lerpf (r, yr * 0.5f, mix);
    }
};

struct Phaser
{
    static constexpr int kMaxPoles = 12;
    std::array<float, kMaxPoles> zl {}, zr {}, al {}, ar {};
    double sr = 44100, phase = 0, rateHz = 0.5, centre = 1000, octaves = 2, fb = 0;
    int poles = 6, counter = 0;
    float mix = 0.5f, lastL = 0, lastR = 0;
    void prepare (double s) { sr = s; reset(); }
    void reset() { zl.fill (0); zr.fill (0); lastL = lastR = 0; }
    void set (double cutoff, double amount, double feedback, double rate, double m, int numPoles)
    {
        centre = std::clamp (cutoff, 40.0, 18000.0);
        octaves = std::clamp (amount, 0.0, 1.0) * 4.0;
        fb = std::clamp (feedback, -0.95, 0.95);
        rateHz = std::clamp (rate, 0.001, 40.0);
        mix = (float) std::clamp (m, 0.0, 1.0);
        poles = std::clamp (numPoles, 2, kMaxPoles);
    }
    void coefficients (std::array<float, kMaxPoles>& a, double fc) const
    {
        for (int i = 0; i < poles; ++i)
        {
            const double f = std::clamp (fc * (1.0 + 0.12 * i), 20.0, sr * 0.45);
            const double t = std::tan (kPi * f / sr);
            a[(size_t) i] = (float) ((t - 1.0) / (t + 1.0));
        }
    }
    static float allpassChain (float x, std::array<float, kMaxPoles>& z, const std::array<float, kMaxPoles>& a, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const float y = a[(size_t) i] * x + z[(size_t) i];
            z[(size_t) i] = x - a[(size_t) i] * y;
            x = y;
        }
        return x;
    }
    void process (float& l, float& r)
    {
        phase += rateHz / sr;
        if (phase >= 1.0) phase -= 1.0;
        if (counter-- <= 0) // sweep coefficients at control rate
        {
            counter = 31;
            coefficients (al, centre * std::pow (2.0, octaves * lfoWave (phase, 0) * 0.5));
            coefficients (ar, centre * std::pow (2.0, octaves * lfoWave (phase + 0.25, 0) * 0.5));
        }
        const float yl = allpassChain (l + lastL * (float) fb, zl, al, poles);
        const float yr = allpassChain (r + lastR * (float) fb, zr, ar, poles);
        lastL = yl; lastR = yr;
        const float m = std::min (1.0f, mix * 2.0f);
        l = lerpf (l, 0.5f * (l + yl), m);
        r = lerpf (r, 0.5f * (r + yr), m);
    }
};

// Varispeed: playback falls behind the input at rate `slowdown` (0 = normal, 1 = stopped)
struct Tapestop
{
    DelayLine dl, dr;
    double sr = 44100, d = 0, slow = 0, maxD = 0;
    float mix = 1.0f;
    void prepare (double s) { sr = s; maxD = s * 2.5; dl.prepare ((int) (s * 3.0)); dr.prepare ((int) (s * 3.0)); }
    void reset() { dl.clear(); dr.clear(); d = 0; }
    void restart() { d = 0; }
    void set (double slowdown, double m) { slow = std::clamp (slowdown, 0.0, 1.0); mix = (float) std::clamp (m, 0.0, 1.0); }
    void process (float& l, float& r)
    {
        dl.push (l); dr.push (r);
        d += slow;
        if (slow < 1e-4) d = std::max (0.0, d - 4.0); // glide back to real time
        if (d > maxD) d = 0.0;
        const float g = (float) std::min (1.0, (1.0 - slow) * 5.0);
        l = lerpf (l, dl.read (d) * g, mix);
        r = lerpf (r, dr.read (d) * g, mix);
    }
};

struct Reverb
{
    static constexpr int kCombs = 4, kAps = 2;
    std::array<DelayLine, kCombs> cl, cr;
    std::array<DelayLine, kAps> al, ar;
    std::array<int, kCombs> combLen {};
    std::array<int, kAps> apLen {};
    std::array<float, kCombs> damp1l {}, damp1r {};
    DelayLine pre;
    double sr = 44100, preS = 0;
    float fb = 0.84f, damp = 0.3f, width = 1.0f, mix = 0.3f, bright = 0.5f, toneL = 0, toneR = 0;

    void prepare (double s)
    {
        sr = s;
        const double k = s / 44100.0;
        const int combs[] = { 1116, 1188, 1277, 1356 }, aps[] = { 556, 441 };
        for (int i = 0; i < kCombs; ++i)
        {
            combLen[(size_t) i] = (int) (combs[i] * k);
            cl[(size_t) i].prepare (combLen[(size_t) i] + 64);
            cr[(size_t) i].prepare (combLen[(size_t) i] + 64);
        }
        for (int i = 0; i < kAps; ++i)
        {
            apLen[(size_t) i] = (int) (aps[i] * k);
            al[(size_t) i].prepare (apLen[(size_t) i] + 64);
            ar[(size_t) i].prepare (apLen[(size_t) i] + 64);
        }
        pre.prepare ((int) (s * 1.1));
        clear();
    }
    void clear()
    {
        for (auto& d : cl) d.clear();
        for (auto& d : cr) d.clear();
        for (auto& d : al) d.clear();
        for (auto& d : ar) d.clear();
        pre.clear();
        damp1l.fill (0); damp1r.fill (0); toneL = toneR = 0;
    }
    void set (double size, double m, double damping, double brightness, double w, double preDelaySec)
    {
        const double sn = std::clamp (std::log (std::max (0.2, size) / 0.2) / std::log (75.0), 0.0, 1.0);
        fb = (float) (0.70 + 0.28 * sn);
        damp = (float) std::clamp (damping, 0.0, 0.95);
        bright = (float) std::clamp (brightness, 0.0, 1.0);
        width = (float) std::clamp (w, 0.0, 1.0);
        mix = (float) std::clamp (m, 0.0, 1.0);
        preS = std::clamp (preDelaySec, 0.0, 1.0) * sr;
    }
    void process (float& l, float& r)
    {
        pre.push (0.5f * (l + r));
        const float in = pre.read (preS) * 0.12f;
        float ol = 0, orr = 0;
        for (int i = 0; i < kCombs; ++i)
        {
            const size_t s = (size_t) i;
            const float yl = cl[s].read (combLen[s] - 1);
            const float yr = cr[s].read (combLen[s] + 22);
            damp1l[s] = yl * (1 - damp) + damp1l[s] * damp;
            damp1r[s] = yr * (1 - damp) + damp1r[s] * damp;
            cl[s].push (in + damp1l[s] * fb);
            cr[s].push (in + damp1r[s] * fb);
            ol += yl; orr += yr;
        }
        for (int i = 0; i < kAps; ++i)
        {
            const size_t s = (size_t) i;
            const float bl = al[s].read (apLen[s] - 1), br = ar[s].read (apLen[s] + 10);
            const float nl = ol + bl * 0.5f, nr = orr + br * 0.5f;
            al[s].push (nl); ar[s].push (nr);
            ol = bl - nl * 0.5f; orr = br - nr * 0.5f;
        }
        const float tc = 0.15f + 0.85f * bright;
        toneL += (ol - toneL) * tc; toneR += (orr - toneR) * tc;
        const float mid = 0.5f * (toneL + toneR), side = 0.5f * (toneL - toneR) * width;
        l = lerpf (l, mid + side, mix);
        r = lerpf (r, mid - side, mix);
    }
};

struct Distortion
{
    double sr = 44100;
    float gLow = 1, gHigh = 1, normLow = 1, normHigh = 1, dc = 0, mix = 1, xoverA = 0.1f, toneA = 0.5f;
    int mode = 0, typeLow = 0, typeHigh = 0;
    float xl = 0, xr = 0, tl = 0, tr = 0, dcl = 0, dcr = 0, dcpl = 0, dcpr = 0;

    void prepare (double s) { sr = s; }
    void reset() { xl = xr = tl = tr = dcl = dcr = dcpl = dcpr = 0; }
    void set (int m, int tLow, int tHigh, double driveLow, double driveHigh, double tone, double dcOffset, double drywet, double xover)
    {
        mode = m; typeLow = tLow; typeHigh = tHigh;
        gLow = (float) (1.0 + std::clamp (driveLow, 0.0, 1.0) * 30.0);
        gHigh = (float) (1.0 + std::clamp (driveHigh, 0.0, 1.0) * 30.0);
        normLow = 1.0f / std::sqrt (gLow);
        normHigh = 1.0f / std::sqrt (gHigh);
        dc = (float) std::clamp (dcOffset, -1.0, 1.0) * 0.5f;
        mix = (float) std::clamp (drywet, 0.0, 1.0);
        xoverA = (float) (1.0 - std::exp (-2.0 * kPi * std::clamp (xover, 40.0, 16000.0) / sr));
        const double toneHz = 400.0 * std::pow (2.0, std::clamp (tone, 0.0, 1.0) * 5.6);
        toneA = (float) (1.0 - std::exp (-2.0 * kPi * toneHz / sr));
    }
    static float shape (float x, int type)
    {
        switch (std::abs (type) % 4)
        {
            case 1:  return std::clamp (x, -1.0f, 1.0f);
            case 2:  return fastSin01 (x * 0.15915494f);                   // sine fold
            case 3:  return x > 0 ? fastTanh (x) : fastTanh (x * 0.4f) * 1.6f;
            default: return fastTanh (x);
        }
    }
    float channel (float x, float& xz, float& tz, float& dz, float& dpz)
    {
        float y;
        if (mode == 1)
        {
            xz += (x - xz) * xoverA;
            const float lo = xz, hi = x - xz;
            y = shape ((lo + dc) * gLow, typeLow) * normLow + shape ((hi + dc) * gHigh, typeHigh) * normHigh;
        }
        else
        {
            y = shape ((x + dc) * gLow, typeLow) * normLow;
        }
        // DC blocker
        const float out = y - dpz + 0.995f * dz;
        dpz = y; dz = out;
        tz += (out - tz) * toneA;
        return tz;
    }
    void process (float& l, float& r)
    {
        l = lerpf (l, channel (l, xl, tl, dcl, dcpl), mix);
        r = lerpf (r, channel (r, xr, tr, dcr, dcpr), mix);
    }
};

struct StereoDelay
{
    DelayLine dl, dr;
    double sr = 44100, tl = 0.25, tr = 0.25;
    float fbl = 0, fbr = 0, ml = 0, mr = 0;
    void prepare (double s) { sr = s; dl.prepare ((int) (s * 4.2)); dr.prepare ((int) (s * 4.2)); }
    void reset() { dl.clear(); dr.clear(); }
    void set (double timeL, double timeR, double fbLPct, double fbRPct, double mixLPct, double mixRPct)
    {
        tl = std::clamp (timeL, 0.001, 4.0) * sr;
        tr = std::clamp (timeR, 0.001, 4.0) * sr;
        fbl = (float) std::clamp (fbLPct / 100.0, 0.0, 0.95);
        fbr = (float) std::clamp (fbRPct / 100.0, 0.0, 0.95);
        ml = (float) std::clamp (mixLPct / 100.0, 0.0, 1.0);
        mr = (float) std::clamp (mixRPct / 100.0, 0.0, 1.0);
    }
    void process (float& l, float& r)
    {
        const float el = dl.read (tl - 1.0), er = dr.read (tr - 1.0);
        dl.push (l + el * fbl);
        dr.push (r + er * fbr);
        l += el * ml;
        r += er * mr;
    }
};

struct Limiter
{
    double sr = 44100;
    float env = 0, thr = 0.94f, outGain = 1, rel = 0.0005f;
    void prepare (double s) { sr = s; rel = (float) (1.0 - std::exp (-1.0 / (0.08 * s))); }
    void set (double thresholdDb, double outDb)
    {
        thr = (float) std::pow (10.0, std::clamp (thresholdDb, -30.0, 0.0) / 20.0);
        outGain = (float) std::pow (10.0, std::clamp (outDb, -30.0, 12.0) / 20.0);
    }
    void process (float& l, float& r)
    {
        const float pk = std::max (std::abs (l), std::abs (r));
        env = pk > env ? pk : env + (pk - env) * rel;
        const float g = env > thr ? thr / env : 1.0f;
        l *= g * outGain; r *= g * outGain;
    }
};

} // namespace sp::dsp
