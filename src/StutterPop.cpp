// Stutter Pop - an MPC insert effect by ECHOSCAPE
//
// A gesture-based stutter / glitch effect that plays Stutter Edit 1 and Stutter Edit 2
// banks (and its own ECHOSCAPE banks, which use the SE2 format).
//
// Signal flow:
//   input -> 12 s live buffer -> stutter repeats (rate curves, quantize steps, gate,
//   buffer position, jitter) or SE1 noise generator -> gesture effect chain (distortion,
//   lofi, crusher, chorus, comb, reverb, flanger, lowpass, phaser, tapestop, highpass in
//   the gesture's own order) -> bandpass -> delay -> pan -> MPCe morph stage (tape,
//   crush, tilt filter, space) -> wet/dry gain, limiter -> mix with the dry input -> Output
//
// Playing it: effects get no MIDI on the MPC, so gestures are fired from the "Pad"
// parameter (0 = off, 1..16 = a pad on the current page) - from the PADS screen, a Q-Link,
// or automation. Morph X / Morph Y pick the blend of the four corner variations
// (ORIGINAL bottom-left, TIGHT bottom-right, MELT top-left, SHATTER top-right) and
// Intensity scales how far from ORIGINAL it goes. Assign them to Q-Links to drive them
// from the MPCe pads' Q-Link XY mode.
//
// Banks: Content/Banks/*.xml inside the plugin folder, plus any .xml in a folder named
// "Stutter Pop Banks" at the root of the same drive. Loaded once when the plugin opens.

#include "mpc_plugin.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "BankLoader.h"
#include "StutterEngine.h"

namespace {

enum ParamIndex
{
    kOutput = 0,  // dB - parameter 0, harmless when the host nudges it
    kMix,         // % of the processed signal while a gesture plays
    kBank,        // 1..64
    kPage,        // 1..8 (16 pads per page in Morph mode, 64 gestures per page in Quad mode)
    kPad,         // 0 = off, 1..16
    kMorphX,      // %
    kMorphY,      // %
    kIntensity,   // % corner depth (map MPCe pressure here)
    kPadMode,     // Morph / Quad
    kSnap,        // snap the morph to the nearest corner
    kMorph,       // MPCe morph on/off
    kPadName1,    // 16 read-only labels: the gesture on each pad (shown on the PADS screen)
    // 1.1: display-only parameters for the visualizers (radio-button "film strips" on the PADS page)
    kVisBand1 = kPadName1 + 16,       // 10-band output spectrum, 0..11 each
    kVisMeterL = kVisBand1 + 10,      // output meters, 0..15
    kVisMeterR,
    kVisProgress,                     // gesture position, 0 = idle, 1..16
    kVisRepeat,                       // repeat flash, 0..7 (7 on every new stutter repeat, then fades)
    kVisQuadrant,                     // 0 = centre / off, 1..4 = the morph corner that leads
    kVisRate,                         // current repeat length as a note value (text)
    kNumParams
};

constexpr int kMaxBanks = 128;
constexpr int kBands = 10;
constexpr int kBandLevels = 12;
constexpr int kMeterLevels = 16;

// note values for the Rate readout: (label, length in beats)
struct RateName { const char* name; double beats; };
constexpr RateName kRates[] = {
    { "2 BARS", 8.0 }, { "1 BAR", 4.0 }, { "1/2.", 3.0 }, { "1/2", 2.0 }, { "1/4.", 1.5 }, { "1/2T", 4.0 / 3.0 },
    { "1/4", 1.0 }, { "1/8.", 0.75 }, { "1/4T", 2.0 / 3.0 }, { "1/8", 0.5 }, { "1/16.", 0.375 }, { "1/8T", 1.0 / 3.0 },
    { "1/16", 0.25 }, { "1/16T", 1.0 / 6.0 }, { "1/32", 0.125 }, { "1/32T", 1.0 / 12.0 }, { "1/64", 0.0625 },
    { "1/128", 0.03125 }, { "1/256", 0.015625 } };
constexpr int kNumRates = (int) (sizeof (kRates) / sizeof (kRates[0]));

// one band of the spectrum display: a state-variable band-pass and a peak follower
struct Band
{
    float g = 0, k = 1.4f, ic1 = 0, ic2 = 0, env = 0;
    void setup (float hz, double sr) { g = (float) std::tan (3.14159265 * std::min (hz, (float) sr * 0.45f) / sr); }
    float run (float x)
    {
        const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1;
        const float v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + g * v1;
        ic1 = 2.0f * v1 - ic1; ic2 = 2.0f * v2 - ic2;
        if (std::fabs (ic1) < 1e-20f) ic1 = 0.0f;
        if (std::fabs (ic2) < 1e-20f) ic2 = 0.0f;
        return v1;
    }
};

std::string parentDir (const std::string& p)
{
    const size_t i = p.find_last_of ('/');
    return (i == std::string::npos || i == 0) ? std::string() : p.substr (0, i);
}

std::string baseName (const std::string& p)
{
    const size_t i = p.find_last_of ('/');
    return i == std::string::npos ? p : p.substr (i + 1);
}

} // namespace

class StutterPop : public mpc::Plugin
{
public:
    StutterPop() : mpc::Plugin (makeInfo())
    {
        addParam (mpc::floatParam ("output", "Output", -24.0f, 12.0f, 0.0f, "dB", 1));
        addParam (mpc::floatParam ("mix", "Mix", 0.0f, 100.0f, 100.0f, "%", 0));
        addParam (mpc::intParam ("bank", "Bank", 1, kMaxBanks, 1));
        addParam (mpc::intParam ("page", "Page", 1, 8, 1));
        addParam (mpc::intParam ("pad", "Pad", 0, 16, 0));
        addParam (mpc::floatParam ("morph_x", "Morph X", 0.0f, 100.0f, 0.0f, "%", 0));
        addParam (mpc::floatParam ("morph_y", "Morph Y", 0.0f, 100.0f, 0.0f, "%", 0));
        addParam (mpc::floatParam ("intensity", "Intensity", 0.0f, 100.0f, 100.0f, "%", 0));
        addParam (mpc::choiceParam ("pad_mode", "Pad Mode", { "Morph", "Quad" }, 0));
        addParam (mpc::boolParam ("snap", "Snap", false));
        addParam (mpc::boolParam ("morph", "Morph", true));
        for (int i = 0; i < 16; ++i)
        {
            const std::string id = "pad_name_" + std::to_string (i + 1), name = "Pad " + std::to_string (i + 1) + " Name";
            auto p = mpc::intParam (id.c_str(), name.c_str(), 0, 1000, 0);
            p.automatable = false;
            addParam (p);
        }
        auto steps = [] (int n) { std::vector<std::string> v; for (int i = 0; i < n; ++i) v.push_back (std::to_string (i)); return v; };
        auto vis = [&] (const std::string& id, const std::string& name, std::vector<std::string> choices)
        {
            auto p = mpc::choiceParam (id.c_str(), name.c_str(), choices, 0);
            p.automatable = false;
            addParam (p);
        };
        for (int b = 0; b < kBands; ++b) vis ("vis_band_" + std::to_string (b + 1), "Vis Band " + std::to_string (b + 1), steps (kBandLevels));
        vis ("vis_meter_l", "Vis Meter L", steps (kMeterLevels));
        vis ("vis_meter_r", "Vis Meter R", steps (kMeterLevels));
        vis ("vis_progress", "Vis Progress", steps (17));
        vis ("vis_repeat", "Vis Repeat", steps (8));
        vis ("vis_quadrant", "Vis Quadrant", { "-", "ORIGINAL", "TIGHT", "MELT", "SHATTER" });
        {
            std::vector<std::string> r { "--" };
            for (const auto& rn : kRates) r.push_back (rn.name);
            r.push_back ("NOISE");
            vis ("vis_rate", "Rate", r);
        }
        if (numParams() != kNumParams) mpc::log ("Stutter Pop: parameter count mismatch");

        //                         out  mix  bank page pad  x    y    int  mode snap morph
        program ("Original",     {  0, 100, 1,   1,   0,   0,   0, 100,  0,   0,   1 });
        program ("Tight",        {  0, 100, 1,   1,   0, 100,   0, 100,  0,   1,   1 });
        program ("Melt",         {  0, 100, 1,   1,   0,   0, 100, 100,  0,   1,   1 });
        program ("Shatter",      {  0, 100, 1,   1,   0, 100, 100, 100,  0,   1,   1 });
        program ("Morph Mid",    {  0, 100, 1,   1,   0,  50,  50,  70,  0,   0,   1 });
        program ("Quad Pads",    {  0, 100, 1,   1,   0,  25,  25, 100,  1,   0,   0 });

        loadBanks();
    }

    void prepare (double sampleRate, int) override
    {
        engine.prepare (sampleRate);
        outGain = dbToGain (get (kOutput));
        sampleRate_ = sampleRate;
        for (int b = 0; b < kBands; ++b)                    // 45 Hz .. 14 kHz, log spaced
            bands[b].setup (45.0f * std::pow (14000.0f / 45.0f, b / (float) (kBands - 1)), sampleRate);
        bandRelease = (float) std::exp (-1.0 / (0.12 * sampleRate));
        meterRelease = (float) std::exp (-1.0 / (0.25 * sampleRate));
    }

    void reset() override
    {
        engine.stopNow();
        engine.setBank (nullptr);
        lastPad = 0;
        activeSlot = -1;
        // reset() follows every state load and program change: keep the restored display values for
        // a moment, then redraw everything
        holdVis.store ((int) (sampleRate_ * 3.0), std::memory_order_relaxed);
        for (auto& b : lastBand) b = -1;
        lastMeterL = lastMeterR = lastProgress = lastRepeatVis = lastQuad = lastRate = -1;
    }

    void process (mpc::ProcessContext& ctx) override
    {
        const int n = ctx.numFrames;
        if (ctx.numInputs < 2 || ctx.numOutputs < 2 || ctx.inputs == nullptr) return;
        const float* inL = ctx.inputs[0];
        const float* inR = ctx.inputs[1];
        float* outL = ctx.outputs[0];
        float* outR = ctx.outputs[1];

        // transport: host position while playing, our own clock otherwise
        const auto& t = ctx.transport;
        const double bpm = (t.valid && t.tempoValid) ? mpc::clamp (t.bpm, 20.0, 400.0) : 120.0;
        const bool hostClock = t.valid && t.playing && t.ppqValid;
        const double ppq = hostClock ? t.ppqPos : freePpq;
        freePpq = ppq + n * bpm / 60.0 / ctx.sampleRate;

        const sp::Bank* bank = currentBank();
        if (bank != engine.currentBank()) { engine.setBank (bank); lastPad = 0; activeSlot = -1; }

        const bool quad = getInt (kPadMode) == 1;
        engine.setMorphEnabled (! quad && getBool (kMorph));
        engine.setSnapToCorners (getBool (kSnap));
        engine.setPressureDepth (1.0f);
        const float x = get (kMorphX) * 0.01f, y = get (kMorphY) * 0.01f;
        engine.setExpression (x, y, get (kIntensity) * 0.01f);

        // pads: Pad > 0 holds a gesture, back to 0 releases it
        const int pad = getInt (kPad);
        const int quadrant = (x >= 0.5f ? 1 : 0) + (y >= 0.5f ? 2 : 0);
        if (pad != lastPad)
        {
            if (lastPad > 0 && activeSlot >= 0) engine.release (activeSlot, ppq);
            activeSlot = -1;
            if (pad > 0)
            {
                activeSlot = slotFor (bank, quad, pad, quadrant);
                if (activeSlot >= 0) engine.trigger (activeSlot, ppq);
            }
            lastPad = pad;
            lastQuadrant = quadrant;
        }
        else if (quad && pad > 0 && quadrant != lastQuadrant)
        {
            // Quad mode: sliding into another quadrant switches gesture on the next grid point
            const int slot = slotFor (bank, true, pad, quadrant);
            if (slot >= 0 && slot != activeSlot) { activeSlot = slot; engine.trigger (slot, ppq); }
            lastQuadrant = quadrant;
        }

        // Pad name labels: change their values whenever bank / page / mode changes, so the
        // MPC re-reads their display text (the gesture names).
        const int labelKey = (getInt (kBank) * 8 + getInt (kPage)) * 2 + (quad ? 1 : 0);
        if (labelKey != lastLabelKey)
        {
            lastLabelKey = labelKey;
            for (int i = 0; i < 16; ++i) set (kPadName1 + i, (float) (labelKey % 1000));
        }

        engine.render (inL, inR, outL, outR, n, ppq, bpm, get (kMix) * 0.01f);

        // output gain, smoothed per block
        const float target = dbToGain (get (kOutput));
        const float step = (target - outGain) / (float) (n > 0 ? n : 1);
        for (int i = 0; i < n; ++i)
        {
            outGain += step;
            outL[i] *= outGain;
            outR[i] *= outGain;
        }
        outGain = target;

        analyse (outL, outR, n);
        updateVisuals (n, x, y);
    }

    bool formatValue (int index, float plain, std::string& out) override
    {
        const int v = (int) std::lround (plain);
        if (index == kBank)
        {
            if (v < 1 || v > (int) banks.size()) { out = banks.empty() ? "No banks" : "-"; return true; }
            out = std::to_string (v) + " " + banks[(size_t) (v - 1)]->name;
            return true;
        }
        if (index >= kPadName1 && index < kPadName1 + 16)
        {
            const int pad = index - kPadName1 + 1;
            const bool quad = getInt (kPadMode) == 1;
            const sp::Bank* bank = currentBank();
            const sp::Gesture* g = bank ? bank->at (slotFor (bank, quad, pad, 0)) : nullptr;
            out = g ? g->name : std::string ("-");
            if (g && quad)
            {
                int more = 0;
                for (int q = 1; q < 4; ++q) more += bank->at (slotFor (bank, true, pad, q)) != nullptr;
                if (more > 0) out += " +" + std::to_string (more);
            }
            return true;
        }
        if (index == kPad)
        {
            if (v <= 0) { out = "Off"; return true; }
            const bool quad = getInt (kPadMode) == 1;
            const sp::Bank* bank = currentBank();
            const int slot = slotFor (bank, quad, v, 0);
            const sp::Gesture* g = bank ? bank->at (slot) : nullptr;
            out = std::to_string (v) + (g ? " " + g->name : std::string (" -"));
            return true;
        }
        return false;
    }

    // Remember the bank by name, so projects survive banks being added to the folder
    void saveExtraState (std::vector<uint8_t>& out) override
    {
        const sp::Bank* b = currentBank();
        const std::string name = b ? b->name : std::string();
        out.assign (name.begin(), name.end());
    }

    void loadExtraState (const uint8_t* data, size_t size) override
    {
        holdVis.store ((int) (sampleRate_ * 3.0), std::memory_order_relaxed);   // keep the restored display values for a moment
        const std::string name (reinterpret_cast<const char*> (data), size);
        for (size_t i = 0; i < banks.size(); ++i)
            if (banks[i]->name == name) { set (kBank, (float) (i + 1)); break; }
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "Stutter Pop";
        info.vendor = "ECHOSCAPE";
        info.uniqueId = MPC_FOURCC ('E', 'u', 'V', 'e');
        info.version = 1100;
        info.isInstrument = false;
        info.numInputs = 2;
        info.numOutputs = 2;
        info.tailSamples = 44100 * 4; // reverb / delay tails after a gesture
        return info;
    }

    static float dbToGain (float db) { return std::pow (10.0f, db / 20.0f); }

    void program (const char* name, std::vector<float> values)
    {
        values.resize ((size_t) kNumParams, 0.0f);
        addProgram (name, std::move (values));
    }

    const sp::Bank* currentBank() const
    {
        const int idx = getInt (kBank) - 1;
        return (idx >= 0 && idx < (int) banks.size()) ? banks[(size_t) idx].get() : nullptr;
    }

    int slotFor (const sp::Bank* bank, bool quad, int pad, int quadrant) const
    {
        if (bank == nullptr || pad < 1) return -1;
        const int page = getInt (kPage) - 1;
        const int idx = quad ? page * 64 + (pad - 1) * 4 + quadrant : page * 16 + (pad - 1);
        return (idx >= 0 && idx < (int) bank->nonEmpty.size()) ? bank->nonEmpty[(size_t) idx] : -1;
    }

    void loadBanks()
    {
        std::vector<std::string> files;
        sp::load::findXml (mpc::contentPath ("Banks"), files);

        // "<drive>/VST2 Plugins/<this plugin>"  ->  "<drive>/Stutter Pop Banks"
        const std::string vstFolder = parentDir (mpc::pluginFolder());
        if (baseName (vstFolder) == "VST2 Plugins")
            sp::load::findXml (parentDir (vstFolder) + "/Stutter Pop Banks", files);

        for (const auto& f : files)
        {
            if ((int) banks.size() >= kMaxBanks) break;
            if (auto b = sp::load::bankFromFile (f)) banks.push_back (std::move (b));
            else mpc::log ("Stutter Pop: skipped %s (not a Stutter Edit bank)", f.c_str());
        }
        mpc::log ("Stutter Pop: %d banks loaded", (int) banks.size());
    }

    // ------------------------------------------------------------ visualizers (audio thread)
    void analyse (const float* l, const float* r, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const float al = std::fabs (l[i]), ar = std::fabs (r[i]);
            meterL = al > meterL ? al : meterL * meterRelease;
            meterR = ar > meterR ? ar : meterR * meterRelease;
            const float m = 0.5f * (l[i] + r[i]);
            for (int b = 0; b < kBands; ++b)
            {
                const float v = std::fabs (bands[b].run (m));
                bands[b].env = v > bands[b].env ? v : bands[b].env * bandRelease;
            }
        }
        if (meterL < 1e-20f) meterL = 0.0f;
        if (meterR < 1e-20f) meterR = 0.0f;
        for (auto& b : bands) if (b.env < 1e-20f) b.env = 0.0f;
    }

    void show (int index, int value, int& last)
    {
        if (value != last) { last = value; set (index, (float) value); }
    }

    void updateVisuals (int n, float x, float y)
    {
        int hold = holdVis.load (std::memory_order_relaxed);
        if (hold > 0) { holdVis.store (std::max (0, hold - n), std::memory_order_relaxed); return; }
        visClock += n;
        if (visClock < (int) (sampleRate_ * 0.03)) return;      // about 33 frames a second
        visClock = 0;

        auto level = [] (float a, float floorDb, int steps)
        {
            const float db = 20.0f * std::log10 (std::max (1.0e-6f, a));
            return std::clamp ((int) std::floor ((db - floorDb) / -floorDb * (steps - 1) + 0.5f), 0, steps - 1);
        };
        for (int b = 0; b < kBands; ++b)              // +1.5 dB per band of tilt so music reads level
            show (kVisBand1 + b, level (bands[b].env * std::pow (1.19f, (float) b), -48.0f, kBandLevels), lastBand[b]);
        show (kVisMeterL, level (meterL, -48.0f, kMeterLevels), lastMeterL);
        show (kVisMeterR, level (meterR, -48.0f, kMeterLevels), lastMeterR);

        const bool active = engine.uiActiveSlot.load (std::memory_order_relaxed) >= 0;
        const int prog = active ? 1 + std::clamp ((int) (engine.uiPos.load (std::memory_order_relaxed) * 16.0f), 0, 15) : 0;
        show (kVisProgress, prog, lastProgress);

        const int reps = engine.uiRepeats.load (std::memory_order_relaxed);
        if (active && reps != lastRepeats) repeatFlash = 7;
        else if (repeatFlash > 0) --repeatFlash;
        lastRepeats = reps;
        show (kVisRepeat, repeatFlash, lastRepeatVis);

        int quad = 0;
        if (getInt (kPadMode) == 1 || getBool (kMorph))
        {
            const float dx = x - 0.5f, dy = y - 0.5f;
            if (std::fabs (dx) > 0.08f || std::fabs (dy) > 0.08f) quad = 1 + (dx >= 0 ? 1 : 0) + (dy >= 0 ? 2 : 0);
        }
        show (kVisQuadrant, quad, lastQuad);

        int rate = 0;
        if (active)
        {
            if (engine.uiNoise.load (std::memory_order_relaxed)) rate = kNumRates + 1;
            else
            {
                const double beats = engine.uiRateBeats.load (std::memory_order_relaxed);
                double best = 1e9;
                for (int i = 0; i < kNumRates; ++i)
                {
                    const double d = std::fabs (std::log (std::max (1e-6, beats) / kRates[i].beats));
                    if (d < best) { best = d; rate = i + 1; }
                }
            }
        }
        show (kVisRate, rate, lastRate);
    }

    double sampleRate_ = 44100.0;
    Band bands[kBands];
    float bandRelease = 0.999f, meterRelease = 0.999f, meterL = 0, meterR = 0;
    std::atomic<int> holdVis { 0 };
    int visClock = 0, repeatFlash = 0, lastRepeats = 0;
    int lastBand[kBands] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    int lastMeterL = -1, lastMeterR = -1, lastProgress = -1, lastRepeatVis = -1, lastQuad = -1, lastRate = -1;

    std::vector<std::unique_ptr<sp::Bank>> banks; // fixed after construction
    sp::Engine engine;
    double freePpq = 0.0;
    float outGain = 1.0f;
    int lastPad = 0, lastQuadrant = 0, activeSlot = -1, lastLabelKey = -1;
};

MPC_PLUGIN_ENTRY (StutterPop)
