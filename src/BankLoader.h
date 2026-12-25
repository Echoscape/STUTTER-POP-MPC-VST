// BankLoader.h - reads Stutter Edit 2 banks/gestures, Stutter Edit 1 presets and
// Stutter Pop's own banks (same format as SE2) into sp::Bank.
// Load-time only (allocates, reads files). Never call from process().
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <dirent.h>
#include <sys/stat.h>

#include "GestureTypes.h"
#include "MiniXml.h"

namespace sp
{
namespace load
{
// ------------------------------------------------------------------ shared helpers

inline Value beats (double b) { return { b, Unit::Beats }; }
inline Value plain (double v) { return { v, Unit::Plain }; }
inline Value ms (double v)    { return { v, Unit::Ms }; }
inline Value hz (double v)    { return { v, Unit::Hz }; }

inline std::string lower (std::string s) { for (auto& c : s) c = (char) std::tolower ((unsigned char) c); return s; }

inline std::vector<std::string> split (const std::string& s, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) { if (c == sep) { out.push_back (cur); cur.clear(); } else cur += c; }
    out.push_back (cur);
    return out;
}

inline std::string trim (const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char) s[a] <= ' ') ++a;
    while (b > a && (unsigned char) s[b - 1] <= ' ') --b;
    return s.substr (a, b - a);
}

inline Value parseValue (const std::string& text)
{
    const auto parts = split (trim (text), '|');
    if (parts.empty() || parts[0].empty()) return {};
    const std::string first = trim (parts[0]);
    const size_t slash = first.find ('/');
    if (slash != std::string::npos)
    {
        const double num = std::strtod (first.substr (0, slash).c_str(), nullptr);
        const double den = std::strtod (first.substr (slash + 1).c_str(), nullptr);
        double b = den > 0 ? 4.0 * num / den : 1.0;
        const std::string kind = parts.size() > 1 ? lower (trim (parts[1])) : "n";
        if (kind == "t") b *= 2.0 / 3.0;
        else if (kind == "d") b *= 1.5;
        return beats (b);
    }
    const double v = std::strtod (first.c_str(), nullptr);
    const std::string unit = parts.size() > 1 ? lower (trim (parts[1])) : "";
    if (unit == "ms") return ms (v);
    if (unit == "hz") return hz (v);
    if (unit == "note") return { v, Unit::Note };
    return plain (v);
}

inline Curve twoPoint (Value start, Value end, double alpha, Domain d = Domain::Plain, bool logI = false)
{
    Curve c;
    c.domain = d;
    c.logInterp = logI || d != Domain::Plain;
    c.nodes = { { 0.0, start, alpha }, { 1.0, end, 0.0 } };
    c.specified = true;
    return c;
}

// ------------------------------------------------------------------ Stutter Edit 2 / Stutter Pop

namespace se2
{
    inline const xml::Element* child (const xml::Element* e, const char* n) { return e ? e->child (n) : nullptr; }
    inline bool flag (const xml::Element* e, const char* a, bool def = false) { return e && e->has (a) ? e->num (a, 0) != 0.0 : def; }
    inline int intAttr (const xml::Element* e, const char* a, int def) { return e && e->has (a) ? (int) std::lround (e->num (a, def)) : def; }
    inline double dblAttr (const xml::Element* e, const char* a, double def) { return e && e->has (a) ? e->num (a, def) : def; }

    inline Curve curve (const xml::Element* e, Value def, Domain d = Domain::Plain, bool logI = false)
    {
        if (d != Domain::Plain) logI = true;
        if (e == nullptr) return Curve::constant (def, d, logI);
        Curve c;
        c.domain = d;
        c.logInterp = logI;
        c.speed = std::clamp (dblAttr (e, "speed", 1.0), 0.0625, 16.0);
        const bool hasStart = e->has ("start"), hasEnd = e->has ("end");
        const Value start = hasStart ? parseValue (e->attr ("start")) : def;
        const Value end   = hasEnd   ? parseValue (e->attr ("end"))   : def;
        std::vector<Curve::Node> pts;
        e->forEach ("Point", [&] (const xml::Element& p)
        {
            pts.push_back ({ std::clamp (p.num ("position", 0.0), 0.0, 1.0), parseValue (p.attr ("value")), p.num ("alpha", 0.0) });
        });
        std::stable_sort (pts.begin(), pts.end(), [] (const auto& a, const auto& b) { return a.pos < b.pos; });
        c.nodes.push_back ({ 0.0, start, dblAttr (e, "alpha", 0.0) });
        for (auto& p : pts) c.nodes.push_back (p);
        c.nodes.push_back ({ 1.0, end, 0.0 });
        c.specified = hasStart || hasEnd || ! pts.empty();
        return c;
    }

    inline void jitter (const xml::Element* e, Jitter& j)
    {
        j.active = flag (e, "active");
        j.type = intAttr (e, "type", 0);
        j.rate = std::clamp (dblAttr (e, "rate", 5.0), 1.0, 9.0);
        j.pitchOffset = curve (child (e, "PitchOffset"), plain (0.0));
        j.posDepth    = curve (child (e, "PitchPositiveDepth"), plain (1.0));
        j.negDepth    = curve (child (e, "PitchNegativeDepth"), plain (-1.0));
        j.maxRhythm   = curve (child (e, "MaximumRhythmOffset"), beats (0.125), Domain::Time);
    }

    inline void filter (const xml::Element* e, FxFilter& f, double defCut)
    {
        f.on = flag (e, "active");
        f.cutoff = curve (child (e, "Cutoff"), plain (defCut), Domain::Plain, true);
        f.res = curve (child (e, "Resonance"), plain (0.707));
        f.mix = curve (child (e, "DryWet"), plain (1.0));
    }

    inline void mod (const xml::Element* e, FxMod& m, double defDelayMs, double defWidthMs)
    {
        m.on = flag (e, "active");
        m.waveform = intAttr (e, "waveform", 0);
        m.delay = curve (child (e, "Delay"), ms (defDelayMs), Domain::Time);
        m.rate = curve (child (e, "SweepRate"), hz (0.5), Domain::Freq);
        m.width = curve (child (e, "SweepWidth"), ms (defWidthMs), Domain::Time);
        m.feedback = curve (child (e, "Feedback"), plain (0.0));
        m.mix = curve (child (e, "DryWet"), plain (0.5));
        m.voiceSpread = curve (child (e, "VoiceSpread"), plain (0.5));
        m.stereoSpread = curve (child (e, "StereoSpread"), plain (0.5));
    }

    inline int chainId (const std::string& n)
    {
        static const char* names[] = { "distort", "lofi", "bitcrush", "chorus", "comb", "reverb", "flanger", "lowpass", "phaser", "tapestop", "highpass" };
        const std::string l = lower (trim (n));
        for (int i = 0; i < CNumChain; ++i) if (l == names[i]) return i;
        return -1;
    }

    inline void gesture (const xml::Element& g, Gesture& out)
    {
        out = Gesture();
        out.name = g.attr ("name", "Gesture");
        out.empty = flag (&g, "empty", false);
        if (out.empty) return;

        if (auto* set = child (&g, "StutterRateValueSet"))
            set->forEach ("PeriodicValue", [&] (const xml::Element& v) { out.rateSet.push_back (parseValue (v.attr ("value"))); });

        auto* fx = child (&g, "Effects");
        auto* gp = child (fx, "GestureProcessor");
        out.stutterActive = flag (gp, "stutterActive", true);
        out.quantize      = flag (gp, "stepActive", false);
        out.palindrome    = flag (gp, "palindromeActive", false);
        out.releaseMode   = std::clamp (intAttr (gp, "releaseMode", 0), 0, 4);
        out.stepMode      = std::clamp (intAttr (gp, "stepMode", 0), 0, 5);
        out.lengthIdx     = std::clamp (intAttr (gp, "gestureLength", 2), 0, 12);
        out.gridIdx       = std::clamp (intAttr (gp, "grid", 4), 0, 8);
        out.stutterRate   = curve (child (gp, "StutterRate"), beats (0.25), Domain::Time);
        out.stepTime      = curve (child (gp, "StepTime"), beats (0.25), Domain::Time);
        jitter (child (gp, "StutterRateJitter"), out.rateJitter);

        if (gp != nullptr && gp->has ("effectChain"))
        {
            std::array<bool, CNumChain> used {};
            int n = 0;
            for (auto& name : split (gp->attr ("effectChain"), ','))
            {
                const int id = chainId (name);
                if (id >= 0 && ! used[(size_t) id] && n < CNumChain) { out.chain[(size_t) n++] = id; used[(size_t) id] = true; }
            }
            for (int id = 0; id < CNumChain && n < CNumChain; ++id) if (! used[(size_t) id]) out.chain[(size_t) n++] = id;
        }

        auto* pos = child (fx, "Position");
        out.posActive = flag (pos, "active");
        out.posMovement = std::clamp (intAttr (pos, "movementMode", 0), 0, 2);
        out.posGrid = std::clamp (intAttr (pos, "gridSize", 0), 0, 4);
        out.lrLocked = flag (pos, "leftRightLocked", true);
        out.reverseLeft = flag (pos, "reverseLeft");
        out.reverseRight = flag (pos, "reverseRight");
        out.posLeft = curve (child (pos, "Left"), plain (0.0));
        out.posRight = curve (child (pos, "Right"), plain (0.0));
        if (! out.posRight.specified) out.lrLocked = true;
        jitter (child (pos, "LeftJitter"), out.leftJitter);
        jitter (child (pos, "RightJitter"), out.rightJitter);

        auto* gate = child (fx, "Gate");
        out.gateOn = flag (gate, "active");
        out.gateTail = std::clamp (dblAttr (gate, "tail", 0.5), 0.0, 1.0);
        out.gateWidth = curve (child (gate, "Width"), plain (1.0));

        auto* cr = child (fx, "Crusher");
        out.crusher.on = flag (cr, "active");
        out.crusher.bits = curve (child (cr, "BitDepth"), plain (16.0));
        out.crusher.mix = curve (child (cr, "DryWet"), plain (1.0));

        auto* lf = child (fx, "Lofi");
        out.lofi.on = flag (lf, "active");
        out.lofi.rate = curve (child (lf, "SampleRate"), plain (44100.0), Domain::Plain, true);
        out.lofi.mix = curve (child (lf, "DryWet"), plain (1.0));

        filter (child (fx, "Lowpass"), out.lowpass, 20000.0);
        filter (child (fx, "Highpass"), out.highpass, 15.0);

        auto* bp = child (fx, "Bandpass");
        out.bandpass.on = flag (bp, "active");
        out.bandpass.lowCut = curve (child (bp, "LeftCutoff"), plain (20.0), Domain::Plain, true);
        out.bandpass.highCut = curve (child (bp, "RightCutoff"), plain (20000.0), Domain::Plain, true);
        out.bandpass.lowRes = curve (child (bp, "LeftResonance"), plain (0.707));
        out.bandpass.highRes = curve (child (bp, "RightResonance"), plain (0.707));

        mod (child (fx, "Flanger"), out.flanger, 1.0, 2.0);
        mod (child (fx, "Chorus"), out.chorus, 15.0, 3.0);

        auto* cb = child (fx, "CombFilter");
        out.comb.on = flag (cb, "active");
        out.comb.inverted = flag (cb, "inverted");
        out.comb.freq = curve (child (cb, "Frequency"), hz (500.0), Domain::Freq);
        out.comb.spacing = curve (child (cb, "Spacing"), plain (0.0));
        out.comb.mix = curve (child (cb, "DryWet"), plain (0.5));
        out.comb.feedback = curve (child (cb, "Feedback"), plain (0.5));

        auto* ph = child (fx, "Phaser");
        out.phaser.on = flag (ph, "active");
        out.phaser.poles = std::clamp (intAttr (ph, "numPoles", 6), 2, 12);
        out.phaser.cutoff = curve (child (ph, "Cutoff"), plain (1000.0), Domain::Plain, true);
        out.phaser.amount = curve (child (ph, "Amount"), plain (0.5));
        out.phaser.feedback = curve (child (ph, "Feedback"), plain (0.0));
        out.phaser.rate = curve (child (ph, "SweepRate"), hz (0.5), Domain::Freq);
        out.phaser.mix = curve (child (ph, "DryWet"), plain (0.5));

        auto* ts = child (fx, "Tapestop");
        out.tapestop.on = flag (ts, "active");
        out.tapestop.slowdown = curve (child (ts, "Slowdown"), plain (0.0));
        out.tapestop.mix = curve (child (ts, "DryWet"), plain (1.0));

        auto* rv = child (fx, "Reverb");
        out.reverb.on = flag (rv, "active");
        out.reverb.cutOnRelease = flag (rv, "cutOnRelease");
        out.reverb.size = curve (child (rv, "Size"), plain (5.0));
        out.reverb.damping = curve (child (rv, "Damping"), plain (0.3));
        out.reverb.brightness = curve (child (rv, "Brightness"), plain (0.5));
        out.reverb.width = curve (child (rv, "Width"), plain (1.0));
        out.reverb.preDelay = curve (child (rv, "PreDelay"), ms (0.0), Domain::Time);
        out.reverb.preDelay.logInterp = false;
        out.reverb.mix = curve (child (rv, "DryWet"), plain (0.3));
        if (! out.reverb.mix.specified)
        {
            auto wet = curve (child (rv, "WetLevel"), plain (0.3));
            if (wet.specified) out.reverb.mix = wet;
        }

        auto* ds = child (fx, "Distortion");
        out.dist.on = flag (ds, "active");
        out.dist.mode = intAttr (ds, "mode", 0);
        out.dist.typeLow = intAttr (ds, "typeLowBand", 0);
        out.dist.typeHigh = intAttr (ds, "typeHighBand", 0);
        out.dist.driveLow = curve (child (ds, "DriveLowBand"), plain (0.3));
        out.dist.driveHigh = curve (child (ds, "DriveHighBand"), plain (0.3));
        out.dist.tone = curve (child (ds, "Tone"), plain (0.5));
        out.dist.dc = curve (child (ds, "DcOffset"), plain (0.0));
        out.dist.mix = curve (child (ds, "DryWet"), plain (1.0));
        out.dist.crossover = curve (child (ds, "BandsCrossover"), plain (1000.0), Domain::Plain, true);

        auto* dl = child (fx, "Delay");
        auto* dlL = child (dl, "Left");
        auto* dlR = child (dl, "Right");
        out.delay.on = flag (dl, "active");
        out.delay.timeL = curve (child (dlL, "Time"), beats (0.5), Domain::Time);
        out.delay.timeR = curve (child (dlR, "Time"), beats (0.5), Domain::Time);
        out.delay.fbL = curve (child (dlL, "Feedback"), plain (0.0));
        out.delay.fbR = curve (child (dlR, "Feedback"), plain (0.0));
        out.delay.mixL = curve (child (dlL, "DryWet"), plain (0.0));
        out.delay.mixR = curve (child (dlR, "DryWet"), plain (0.0));

        auto* pn = child (fx, "Pan");
        out.pan.on = flag (pn, "active");
        out.pan.width = curve (child (pn, "Width"), plain (1.0));
        out.pan.centre = curve (child (pn, "Centre"), plain (0.5));

        auto* wg = child (fx, "WetGain");
        out.wetGain.on = flag (wg, "active");
        out.wetGain.level = curve (child (wg, "Level"), plain (0.0));
        auto* dg = child (fx, "DryGain");
        out.dryGain.on = flag (dg, "active");
        out.dryGain.level = curve (child (dg, "Level"), plain (0.0));

        auto* lm = child (fx, "Limiter");
        out.limiter.on = flag (lm, "active");
        out.limiter.threshold = curve (child (lm, "Threshold"), plain (-0.5));
        out.limiter.output = curve (child (lm, "OutputGain"), plain (0.0));
    }

    inline bool bank (const xml::Element& root, Bank& b)
    {
        std::vector<const xml::Element*> gs;
        if (root.tag == "Gesture") gs.push_back (&root);
        else root.forEach ("Gesture", [&] (const xml::Element& g) { gs.push_back (&g); });
        if (gs.empty()) return false;
        const int offset = root.tag == "Gesture" ? 48 : 0; // a single gesture lands on C3 like SE2 banks
        for (size_t i = 0; i < gs.size() && (int) i + offset < kNumSlots; ++i)
        {
            Gesture g;
            gesture (*gs[i], g);
            b.put ((int) i + offset, std::move (g));
        }
        b.format = 2;
        return true;
    }
} // namespace se2

// ------------------------------------------------------------------ Stutter Edit 1
//
// SE1 presets store each module as a numbered element holding numbered parameters
// ("Float"/"Bool"/"UInt" + ParamID). Tag names are not reliable (several modules are
// all called "JumpPan"), so modules are identified by their position. The layout below
// was decoded from the factory banks; parameters are mostly start / end / curve triples.

namespace se1
{
    struct Params
    {
        std::map<int, double> f, u;
        std::map<int, bool> b;
        bool hasF (int i) const { return f.count (i) != 0; }
        double F (int i, double d) const { auto it = f.find (i); return it == f.end() ? d : it->second; }
        int U (int i, int d) const { auto it = u.find (i); return it == u.end() ? d : (int) it->second; }
        bool B (int i, bool d = false) const { auto it = b.find (i); return it == b.end() ? d : it->second; }
        bool any() const { return ! f.empty() || ! u.empty() || ! b.empty(); }
    };

    inline Params read (const xml::Element& e)
    {
        Params p;
        e.forEach ("Param", [&] (const xml::Element& x)
        {
            const std::string t = x.attr ("Type");
            const int id = (int) x.num ("ParamID", -1);
            const double v = x.num ("Value", 0.0);
            if (t == "Float") p.f[id] = v;
            else if (t == "UInt") p.u[id] = v;
            else if (t == "Bool") p.b[id] = v != 0.0;
        });
        return p;
    }

    // start/end/curve triple; a missing end repeats the start
    inline Curve triple (const Params& p, int s, int e, int a, double def, Domain d = Domain::Plain, bool logI = false, Unit unit = Unit::Plain)
    {
        const double sv = p.F (s, def);
        const double ev = p.F (e, sv);
        return twoPoint ({ sv, unit }, { ev, unit }, p.F (a, 0.0), d, logI);
    }

    // SE1 rhythm notes: type n = 1 / 2^(n-2) of a whole note (6 = 1/16); modifier 1 dotted, 2 triplet
    inline Value lengthValue (const xml::Element& L)
    {
        if ((int) L.num ("StutterLengthType", 0) == 1) return { L.num ("StutterLengthMIDINote", 60), Unit::Note };
        const int n = std::clamp ((int) L.num ("StutterLengthRhythmNoteType", 6), 0, 16);
        double b = 4.0 / std::pow (2.0, n - 2);
        const int mod = (int) L.num ("StutterLengthRhythmNoteModifier", 0);
        if (mod == 1) b *= 1.5;
        else if (mod == 2) b *= 2.0 / 3.0;
        return beats (b);
    }

    // Delay time menu (28 entries, longest first)
    inline Value delayTime (int idx)
    {
        static std::vector<double> t;
        if (t.empty())
        {
            t.push_back (8.0);
            for (double base : { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125, 0.0625, 0.03125, 0.015625 })
            { t.push_back (base * 1.5); t.push_back (base); t.push_back (base * 2.0 / 3.0); }
        }
        return beats (t[(size_t) std::clamp (idx, 0, (int) t.size() - 1)]);
    }

    inline void bandpassFrom (const Params& p, FxBand& band)
    {
        band.on = p.B (0);
        const double f0 = p.F (0, 1000.0), f1 = p.F (1, f0), fa = p.F (2, 0.0);
        const double w0 = p.F (6, 0.5), w1 = p.F (7, w0);
        const double h0 = 0.25 + 2.0 * std::clamp (w0, 0.0, 1.0), h1 = 0.25 + 2.0 * std::clamp (w1, 0.0, 1.0);
        band.lowCut  = twoPoint (plain (std::max (15.0, f0 / std::pow (2.0, h0))), plain (std::max (15.0, f1 / std::pow (2.0, h1))), fa, Domain::Plain, true);
        band.highCut = twoPoint (plain (std::min (20000.0, f0 * std::pow (2.0, h0))), plain (std::min (20000.0, f1 * std::pow (2.0, h1))), fa, Domain::Plain, true);
        band.lowRes = Curve::constant (plain (0.707), Domain::Plain, false);
        band.highRes = band.lowRes;
    }

    inline void delayFrom (const Params& p, FxDelay& d)
    {
        d.on = p.B (0);
        d.timeL = twoPoint (delayTime (p.U (0, 10)), delayTime (p.U (1, p.U (0, 10))), 0.0, Domain::Time);
        d.timeR = twoPoint (delayTime (p.U (2, p.U (0, 10))), delayTime (p.U (3, p.U (2, p.U (0, 10)))), 0.0, Domain::Time);
        const double fb0 = p.F (2, 0.3) * 100.0, fb1 = p.F (3, p.F (2, 0.3)) * 100.0;
        const double m0 = p.F (8, 0.3) * 100.0, m1 = p.F (9, p.F (8, 0.3)) * 100.0;
        d.fbL = twoPoint (plain (fb0), plain (fb1), p.F (4, 0.0));
        d.fbR = d.fbL;
        d.mixL = twoPoint (plain (m0), plain (m1), p.F (10, 0.0));
        d.mixR = d.mixL;
    }

    inline void lofiFrom (const Params& p, FxLofi& l)
    {
        l.on = p.B (0);
        l.rate = triple (p, 0, 1, 2, 44100.0, Domain::Plain, true);
        l.mix = Curve::constant (plain (1.0), Domain::Plain, false);
    }

    inline void filterFrom (const Params& p, FxFilter& f, double defCut)
    {
        f.on = p.B (0);
        f.cutoff = triple (p, 0, 1, 2, defCut, Domain::Plain, true);
        const double r0 = p.F (3, 0.0), r1 = p.F (4, r0);
        f.res = twoPoint (plain (0.707 + 0.5 * r0), plain (0.707 + 0.5 * r1), p.F (5, 0.0));
        f.mix = Curve::constant (plain (1.0), Domain::Plain, false);
    }

    inline void gesture (const xml::Element& g, Gesture& out)
    {
        out = Gesture();
        out.name = g.attr ("Name", "Gesture");
        out.empty = false;
        out.gridIdx = 5;                     // 1/16 trigger grid
        const int type = (int) g.num ("Type", 1);

        // stutter lengths: a list, swept from StartIndex to EndIndex
        std::vector<Value> lengths;
        int si = 0, ei = 0;
        if (auto* ll = g.child ("LengthList"))
        {
            ll->forEach ("Length", [&] (const xml::Element& L) { lengths.push_back (lengthValue (L)); });
            si = (int) ll->num ("StartIndex", 0);
            ei = (int) ll->num ("EndIndex", 0);
        }
        if (lengths.empty()) lengths.push_back (beats (0.25));
        si = std::clamp (si, 0, (int) lengths.size() - 1);
        ei = std::clamp (ei, 0, (int) lengths.size() - 1);

        std::vector<const xml::Element*> el;
        if (auto* e = g.child ("Elements")) for (auto& c : e->children) el.push_back (c.get());
        auto P = [&] (size_t i) { return i < el.size() ? read (*el[i]) : Params(); };

        const Params gp = P (0);
        out.stutterRate = twoPoint (lengths[(size_t) si], lengths[(size_t) ei], type == 1 ? gp.F (1, 0.0) : 0.0, Domain::Time);
        for (int i = std::min (si, ei); i <= std::max (si, ei); ++i) out.rateSet.push_back (lengths[(size_t) i]);
        out.quantize = true;                 // SE1 steps through its length list
        out.stepMode = 1;                    // Closest
        {
            double shortest = 1e9;
            for (auto& v : out.rateSet) shortest = std::min (shortest, toDomain (v, Domain::Time, 120.0) * 2.0); // in beats at 120 bpm
            out.stepTime = Curve::constant (beats (std::clamp (shortest, 0.0625, 1.0)), Domain::Time, true);
        }

        if (type == 2)
        {
            // generator gesture: shaped noise through bandpass / lofi / delay
            out.noiseSource = true;
            out.stutterActive = false;
            out.releaseMode = 0;
            out.noiseLevel = triple (gp, 0, 1, 2, -6.0);
            lofiFrom (P (2), out.lofi);
            bandpassFrom (P (3), out.bandpass);
            delayFrom (P (4), out.delay);
            return;
        }

        out.lengthIdx = std::clamp (gp.U (2, 2), 0, 12);
        out.releaseMode = std::clamp (gp.U (5, 0), 0, 4);

        const Params gate = P (1);
        out.gateOn = gate.B (0);
        out.gateWidth = triple (gate, 0, 1, 2, 1.0);
        out.gateTail = std::clamp (gate.F (3, 0.5), 0.0, 1.0);

        const Params pan = P (2);
        out.pan.on = pan.B (0);
        out.pan.width = twoPoint (plain (pan.F (0, 0.0)), plain (pan.F (1, 1.0)), pan.F (2, 0.0));
        out.pan.centre = Curve::constant (plain (pan.F (3, 0.5)), Domain::Plain, false);

        delayFrom (P (3), out.delay);
        bandpassFrom (P (4), out.bandpass);

        const Params pos = P (5);
        out.posActive = pos.B (0);
        out.posLeft = triple (pos, 13, 12, 14, 0.0);
        const bool hasRight = pos.hasF (15) || pos.hasF (16);
        out.lrLocked = ! hasRight;
        out.posRight = hasRight ? triple (pos, 16, 15, 17, 0.0) : out.posLeft;
        out.posMovement = pos.U (0, 0) == 2 ? 2 : 0;
        out.posGrid = std::clamp (pos.U (1, 1) - 1, 0, 4);
        out.reverseLeft = pos.B (1);
        out.reverseRight = pos.B (2);

        filterFrom (P (6), out.lowpass, 20000.0);
        filterFrom (P (7), out.highpass, 15.0);

        const Params dry = P (8);
        out.dryGain.on = dry.hasF (0) || dry.B (1);
        out.dryGain.level = triple (dry, 0, 1, 2, 0.0);

        lofiFrom (P (9), out.lofi);

        const Params cr = P (10);
        out.crusher.on = cr.B (0);
        out.crusher.bits = triple (cr, 0, 1, 2, 16.0);
        out.crusher.mix = Curve::constant (plain (1.0), Domain::Plain, false);

        const Params amp = P (11);
        out.wetGain.on = amp.B (0);
        out.wetGain.level = triple (amp, 0, 1, 2, 0.0);
    }

    inline bool bank (const xml::Element& root, Bank& b)
    {
        bool any = false;
        int nextFree = 0;
        root.forEach ("Gesture", [&] (const xml::Element& g)
        {
            int slot = (int) g.num ("Note", -1);
            if (slot < 0 || slot >= kNumSlots || b.occupied (slot))
            {
                while (nextFree < kNumSlots && b.occupied (nextFree)) ++nextFree;
                slot = nextFree;
            }
            if (slot >= kNumSlots) return;
            Gesture ge;
            gesture (g, ge);
            b.put (slot, std::move (ge));
            any = true;
        });
        b.format = 1;
        return any;
    }
} // namespace se1

// ------------------------------------------------------------------ files

inline bool readText (const std::string& path, std::string& out)
{
    out.clear();
    std::FILE* f = std::fopen (path.c_str(), "rb");
    if (f == nullptr) return false;
    char buf[16384];
    size_t n;
    while ((n = std::fread (buf, 1, sizeof (buf), f)) > 0) out.append (buf, n);
    std::fclose (f);
    return ! out.empty();
}

inline std::string displayName (const std::string& path)
{
    std::string n = path.substr (path.find_last_of ('/') + 1);
    const size_t dot = n.find_last_of ('.');
    if (dot != std::string::npos) n = n.substr (0, dot);
    const size_t tag = n.find (" [E1]");
    if (tag != std::string::npos) n.erase (tag, 5);
    return n;
}

inline std::unique_ptr<Bank> bankFromText (const std::string& text, const std::string& name)
{
    auto root = xml::parse (text);
    if (root == nullptr) return nullptr;
    auto b = std::make_unique<Bank>();
    b->name = name;
    bool ok = false;
    if (root->tag == "StutterEditPreset") ok = se1::bank (*root, *b);
    else ok = se2::bank (*root, *b);
    if (! ok) return nullptr;
    for (int s = 0; s < kNumSlots; ++s) if (b->occupied (s)) b->nonEmpty.push_back (s);
    if (b->nonEmpty.empty()) return nullptr;
    return b;
}

inline std::unique_ptr<Bank> bankFromFile (const std::string& path)
{
    std::string text;
    if (! readText (path, text)) return nullptr;
    return bankFromText (text, displayName (path));
}

// All .xml files under a folder (recursing a few levels), sorted by path.
inline void findXml (const std::string& dir, std::vector<std::string>& out, int depth = 0)
{
    if (depth > 3) return;
    DIR* d = opendir (dir.c_str());
    if (d == nullptr) return;
    std::vector<std::string> found;
    while (dirent* e = readdir (d))
    {
        const std::string n = e->d_name;
        if (n.empty() || n[0] == '.') continue;
        const std::string full = dir + "/" + n;
        struct stat st {};
        if (stat (full.c_str(), &st) != 0) continue;
        if (S_ISDIR (st.st_mode)) findXml (full, out, depth + 1);
        else if (n.size() > 4 && lower (n.substr (n.size() - 4)) == ".xml") found.push_back (full);
    }
    closedir (d);
    std::sort (found.begin(), found.end());
    out.insert (out.end(), found.begin(), found.end());
}
} // namespace load
} // namespace sp
