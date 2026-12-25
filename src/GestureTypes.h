// Stutter Pop - ECHOSCAPE (MPC SDK port)
// Gesture data model. Mirrors the Stutter Edit 2 bank XML: every parameter is a
// TVM-style curve (start, end, breakpoints with curvature, speed) over the gesture.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace sp
{
enum class Unit { Plain, Ms, Hz, Beats, Note };
enum class Domain { Plain, Time, Freq }; // Time -> seconds, Freq -> Hz

struct Value
{
    double v = 0.0;
    Unit unit = Unit::Plain;
};

inline double noteToHz (double note) { return 440.0 * std::pow (2.0, (note - 69.0) / 12.0); }

inline double toDomain (const Value& x, Domain d, double bpm)
{
    const double spb = 60.0 / std::max (20.0, bpm);
    switch (d)
    {
        case Domain::Time:
            switch (x.unit)
            {
                case Unit::Beats: return x.v * spb;
                case Unit::Ms:    return x.v * 0.001;
                case Unit::Note:  return 1.0 / noteToHz (x.v);
                case Unit::Hz:    return x.v > 0 ? 1.0 / x.v : 0.1;
                default:          return x.v;
            }
        case Domain::Freq:
            switch (x.unit)
            {
                case Unit::Beats: return x.v > 0 ? 1.0 / (x.v * spb) : 1.0;
                case Unit::Ms:    return x.v > 0 ? 1000.0 / x.v : 1.0;
                case Unit::Note:  return noteToHz (x.v);
                default:          return x.v;
            }
        default:
            return x.v;
    }
}

// Curvature: alpha 0 = linear, +/- bends the segment (range -20..20 in SE2 files).
inline double shapeSegment (double t, double alpha)
{
    if (std::abs (alpha) < 1e-3) return t;
    const double k = alpha * 0.35;
    return (std::exp (k * t) - 1.0) / (std::exp (k) - 1.0);
}

struct Curve
{
    struct Node { double pos; Value val; double alpha; };

    std::vector<Node> nodes; // always >= 2 once resolved (pos 0 ... pos 1)
    Domain domain = Domain::Plain;
    bool logInterp = false;
    double speed = 1.0;
    bool specified = false;  // the file set something for it

    static Curve constant (Value v, Domain d, bool logI)
    {
        Curve c;
        c.domain = d; c.logInterp = logI;
        c.nodes = { { 0.0, v, 0.0 }, { 1.0, v, 0.0 } };
        return c;
    }

    double eval (double gesturePos, double bpm) const
    {
        if (nodes.empty()) return 0.0;
        double p = gesturePos * speed;
        if (p > 1.0) { p = p - std::floor (p); }
        p = std::clamp (p, 0.0, 1.0);

        // last node with pos <= p (equal positions make steps)
        size_t i = 0;
        while (i + 1 < nodes.size() && nodes[i + 1].pos <= p) ++i;
        if (i + 1 >= nodes.size()) return toDomain (nodes.back().val, domain, bpm);

        const auto& a = nodes[i];
        const auto& b = nodes[i + 1];
        const double span = b.pos - a.pos;
        const double t = span > 1e-9 ? shapeSegment ((p - a.pos) / span, a.alpha) : 1.0;
        const double va = toDomain (a.val, domain, bpm), vb = toDomain (b.val, domain, bpm);
        if (logInterp && va > 0 && vb > 0)
            return std::exp (std::log (va) + (std::log (vb) - std::log (va)) * t);
        return va + (vb - va) * t;
    }
};

struct Jitter
{
    bool active = false;
    int type = 0;        // 0 pitch, 1 rhythm
    double rate = 5.0;   // 1..9
    Curve pitchOffset, posDepth, negDepth, maxRhythm;
};

struct FxCrusher { bool on = false; Curve bits, mix; };
struct FxLofi    { bool on = false; Curve rate, mix; };
struct FxFilter  { bool on = false; Curve cutoff, res, mix; };
struct FxBand    { bool on = false; Curve lowCut, highCut, lowRes, highRes; };
struct FxMod     { bool on = false; int waveform = 0; Curve delay, rate, width, feedback, mix, voiceSpread, stereoSpread; };
struct FxComb    { bool on = false, inverted = false; Curve freq, spacing, mix, feedback; };
struct FxPhaser  { bool on = false; int poles = 6; Curve cutoff, amount, feedback, rate, mix; };
struct FxTape    { bool on = false; Curve slowdown, mix; };
struct FxReverb  { bool on = false, cutOnRelease = false; Curve size, mix, damping, brightness, width, preDelay; };
struct FxDist    { bool on = false; int mode = 0, typeLow = 0, typeHigh = 0; Curve driveLow, driveHigh, tone, dc, mix, crossover; };
struct FxDelay   { bool on = false; Curve timeL, timeR, fbL, fbR, mixL, mixR; };
struct FxPan     { bool on = false; Curve width, centre; };
struct FxGain    { bool on = false; Curve level; };
struct FxLimit   { bool on = false; Curve threshold, output; };

// Effect chain slot ids (SE2 "effectChain" names)
enum ChainFx { CDistort = 0, CLofi, CBitCrush, CChorus, CComb, CReverb, CFlanger, CLowpass, CPhaser, CTapestop, CHighpass, CNumChain };

struct Gesture
{
    std::string name = "Empty";
    bool empty = true;

    // Stutter Edit 1 "generator" gestures play shaped noise instead of the stutter buffer
    bool noiseSource = false;
    Curve noiseLevel; // dB

    // GestureProcessor
    bool stutterActive = true, quantize = false, palindrome = false;
    int releaseMode = 0;  // 0 On Grid, 1 Full Gesture, 2 Latch, 3 Instant, 4 Stick
    int stepMode = 0;     // 0 Free, 1 Closest, 2 Walk, 3 Skip, 4 Stagger, 5 Random
    int lengthIdx = 2;
    int gridIdx = 4;
    Curve stutterRate, stepTime;
    std::vector<Value> rateSet;
    Jitter rateJitter, leftJitter, rightJitter;

    // Buffer position
    bool posActive = false, lrLocked = true, reverseLeft = false, reverseRight = false;
    int posMovement = 0, posGrid = 0;
    Curve posLeft, posRight;

    // Gate
    bool gateOn = false;
    double gateTail = 0.5;
    Curve gateWidth;

    FxCrusher crusher; FxLofi lofi; FxFilter lowpass, highpass; FxBand bandpass;
    FxMod flanger, chorus; FxComb comb; FxPhaser phaser; FxTape tapestop; FxReverb reverb;
    FxDist dist; FxDelay delay; FxPan pan; FxGain wetGain, dryGain; FxLimit limiter;

    std::array<int, CNumChain> chain { CDistort, CLofi, CBitCrush, CChorus, CComb, CReverb, CFlanger, CLowpass, CPhaser, CTapestop, CHighpass };
};

constexpr int kNumSlots = 128;

// Only the gestures that exist are stored (memory is tight on the MPC).
struct Bank
{
    std::string name;
    int format = 2; // 1 = Stutter Edit 1, 2 = Stutter Edit 2 / Stutter Pop
    std::vector<Gesture> gestures;
    std::array<int, kNumSlots> index; // slot -> gestures[] or -1
    std::vector<int> nonEmpty;        // occupied slots, in order

    Bank() { index.fill (-1); }

    const Gesture* at (int slot) const
    {
        if (slot < 0 || slot >= kNumSlots || index[(size_t) slot] < 0) return nullptr;
        return &gestures[(size_t) index[(size_t) slot]];
    }
    bool occupied (int slot) const { return at (slot) != nullptr; }
    void put (int slot, Gesture&& g)
    {
        if (slot < 0 || slot >= kNumSlots || g.empty) return;
        if (index[(size_t) slot] >= 0) { gestures[(size_t) index[(size_t) slot]] = std::move (g); return; }
        index[(size_t) slot] = (int) gestures.size();
        gestures.push_back (std::move (g));
    }
};

// --- index tables (Stutter Edit stores menu indices) ---
inline double gestureLengthBeats (int idx)
{
    // Calibrated against the gesture names in the Stutter Edit 1 factory banks
    // (2 = 1 bar, 4 = 1/2 bar, 5 = 1/4 dotted, 6 = 1/4 bar, 8 = 1/8 dotted, 9 = 1/8 bar, 11 = 1/16).
    static const double t[] = { 8.0, 6.0, 4.0, 3.0, 2.0, 1.5, 1.0, 2.0 / 3.0, 0.75, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0 };
    return t[std::clamp (idx, 0, 12)];
}

// Trigger quantize grid (9 values). 0 = immediate.
inline double gridBeats (int idx)
{
    static const double t[] = { 0.0, 4.0, 2.0, 1.0, 0.5, 0.25, 0.125, 0.0625, 0.03125 };
    return t[std::clamp (idx, 0, 8)];
}

// Buffer position grid divisions per gesture
inline int positionGridDivisions (int idx)
{
    static const int t[] = { 4, 8, 16, 32, 64 };
    return t[std::clamp (idx, 0, 4)];
}

inline const char* releaseModeName (int m)
{
    static const char* n[] = { "On Grid", "Full Gesture", "Latch", "Instant", "Stick" };
    return n[std::clamp (m, 0, 4)];
}

inline const char* stepModeName (int m)
{
    static const char* n[] = { "Free", "Closest", "Walk", "Skip", "Stagger", "Random" };
    return n[std::clamp (m, 0, 5)];
}

} // namespace sp
