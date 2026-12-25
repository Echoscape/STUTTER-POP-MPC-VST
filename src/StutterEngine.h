// Stutter Pop - ECHOSCAPE (MPC SDK port)
// Gesture engine: live buffer stutter + TVM curves + quantized rate stepping +
// SE2-style release modes, palindrome, jitter, buffer position and effect chain.
// On top sits the MPCe morph layer: each pad's four quadrants are variations of
// the gesture, blended by finger X/Y and scaled by pressure.
#pragma once

#include <atomic>
#include <random>
#include "GestureTypes.h"
#include "Effects.h"

namespace sp
{
// One corner of an MPCe pad
struct Variation
{
    const char* name = "ORIGINAL";
    double rateMul = 1.0, stepMul = 1.0, gateMul = 1.0;
    double pitchJitter = 0.0;   // +/- semitones, random per repeat
    double reverseChance = 0.0; // per repeat
    double panSpread = 0.0;     // random pan per repeat
    double crush = 0.0;         // 0..1
    double tilt = 0.0;          // -1 dark .. +1 bright
    double space = 0.0;         // extra reverb
    double slow = 0.0;          // tape slowdown that builds over the gesture
};

// Corner order: 0 bottom-left, 1 bottom-right, 2 top-left, 3 top-right
inline std::array<Variation, 4> defaultVariations()
{
    std::array<Variation, 4> v;
    v[0].name = "ORIGINAL";
    v[1] = { "TIGHT",   0.5,  0.5, 0.55, 0.0, 0.0,  0.35, 0.0, 0.35, 0.0,  0.0 };
    v[2] = { "MELT",    2.0,  2.0, 1.0,  0.0, 0.15, 0.2,  0.0, -0.6, 0.45, 0.6 };
    v[3] = { "SHATTER", 0.25, 0.5, 0.8,  7.0, 0.35, 0.9,  0.6, 0.15, 0.1,  0.0 };
    return v;
}

class Engine
{
public:
    static constexpr int kRingBits = 19; // ~11.9 s at 44.1 kHz, 4 MB for both channels
    static constexpr int kRing = 1 << kRingBits;
    static constexpr int kRingMask = kRing - 1;
    static constexpr int kControl = 32;

    std::atomic<int>   uiActiveSlot { -1 };
    std::atomic<float> uiPos { 0.0f }, uiRateBeats { 0.0f };
    std::atomic<int>   uiRepeats { 0 };        // counts new stutter repeats (visualizer pulse)
    std::atomic<bool>  uiNoise { false };      // the running gesture is a noise generator
    std::atomic<float> uiX { 0.5f }, uiY { 0.5f }, uiZ { 1.0f };

    std::array<Variation, 4> variations = defaultVariations();

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        ringL.assign (kRing, 0.0f);
        ringR.assign (kRing, 0.0f);
        flanger.prepare (sr); chorus.prepare (sr); comb.prepare (sr); phaser.prepare (sr);
        tape.prepare (sr); reverb.prepare (sr); dist.prepare (sr); delay.prepare (sr); limiter.prepare (sr);
        macroTape.prepare (sr); macroVerb.prepare (sr);
        lowpass.type = dsp::Filter::LP; highpass.type = dsp::Filter::HP;
        macroLP.type = dsp::Filter::LP; macroHP.type = dsp::Filter::HP;
        envCoef = (float) (1.0 - std::exp (-1.0 / (0.004 * sr)));
        rateSetSec.reserve (64);
        now = 0;
        stopNow();
        resetFx();
    }

    // ---- bank: call on the audio thread. Banks are loaded once and live as long as the plugin. ----
    void setBank (const Bank* b)
    {
        if (b == bank) return;
        bank = b;
        stopNow();
    }
    const Bank* currentBank() const { return bank; }

    void setExpression (float x, float y, float z) { ex = std::clamp (x, 0.0f, 1.0f); ey = std::clamp (y, 0.0f, 1.0f); ez = std::clamp (z, 0.0f, 1.0f); }
    void setMorphEnabled (bool on) { morphOn = on; }
    void setSnapToCorners (bool on) { snap = on; }
    void setPressureDepth (float d) { pressureDepth = std::clamp (d, 0.0f, 1.0f); }

    // Note on for a bank slot. Starts on the gesture's trigger grid.
    void trigger (int slot, double ppq)
    {
        if (bank == nullptr) return;
        const Gesture* gp = bank->at (slot);
        if (gp == nullptr) return;
        const auto& g = *gp;

        // Latch / Stick: retriggering the running gesture turns it off
        if (active && slot == curSlot && (cur->releaseMode == 2 || cur->releaseMode == 4))
        {
            const double gb = gridBeats (cur->gridIdx);
            endPpq = gb > 0 ? std::ceil (ppq / gb - 1e-6) * gb : ppq;
            pendingSlot = -1;
            return;
        }
        const double gb = gridBeats (g.gridIdx);
        pendingRelease = false;
        pendingSlot = slot;
        pendingPpq = gb > 0 ? std::ceil (ppq / gb - 1e-6) * gb : ppq;
        heldSlot = slot;
    }

    void release (int slot, double ppq)
    {
        if (slot < 0) return;
        if (slot == pendingSlot && ! (active && curSlot == slot))
        {
            // released before it even started: still play it, then release straight away
            pendingRelease = true;
        }
        if (slot != heldSlot) return;
        heldSlot = -1;
        if (active && slot == curSlot) applyRelease (ppq);
    }

    void stopNow()
    {
        active = false; pendingSlot = -1; heldSlot = -1; endPpq = -1; cur = nullptr; curSlot = -1;
        uiActiveSlot = -1;
    }

    void render (const float* inL, const float* inR, float* outL, float* outR, int n,
                 double ppqStart, double bpm, float mix)
    {
        const double beatsPerSample = bpm / 60.0 / sr;
        for (int i = 0; i < n; ++i)
        {
            const double ppq = ppqStart + i * beatsPerSample;
            const float xl = inL[i], xr = inR[i];

            ringL[(size_t) (now & kRingMask)] = xl;
            ringR[(size_t) (now & kRingMask)] = xr;

            if (pendingSlot >= 0 && ppq >= pendingPpq - 1e-9) startGesture (pendingSlot, bpm, ppq);
            if (active && endPpq >= 0 && ppq >= endPpq - 1e-9) beginStop();

            if ((now & (kControl - 1)) == 0) control (bpm);

            // ---- stutter source ----
            float sl = 0, sr_ = 0;
            if (cur != nullptr && (active || env > 1e-4f))
            {
                if (cur->noiseSource) noiseSample (sl, sr_);
                else if (cur->stutterActive) stutterSample (sl, sr_, bpm);
                else { sl = xl; sr_ = xr; }
                elapsed += 1.0 / this->sr;
            }

            env += ((active ? 1.0f : 0.0f) - env) * envCoef;
            if (! active && env < 1e-4f && cur != nullptr && fadingOut) { cur = nullptr; curSlot = -1; fadingOut = false; uiActiveSlot = -1; }

            float wl = sl * env, wr = sr_ * env;
            processChain (wl, wr);

            float extraDry = 0.0f;
            if (dryOn) extraDry = dryLevel * env;
            float ol = wl * wetLevel + xl * extraDry;
            float orr = wr * wetLevel + xr * extraDry;
            if (limiterOn) limiter.process (ol, orr);

            const float dryKeep = 1.0f - env * mix;
            outL[i] = xl * dryKeep + ol * mix;
            outR[i] = xr * dryKeep + orr * mix;
            ++now;
        }
    }

private:
    // ------------------------------------------------------------ gesture lifecycle
    void startGesture (int slot, double bpm, double ppq)
    {
        cur = bank->at (slot);
        if (cur == nullptr) { pendingSlot = -1; return; }
        curSlot = slot;
        pendingSlot = -1;
        active = true;
        fadingOut = false;
        endPpq = -1;
        released = false;
        endCycles = -1;
        elapsed = 0;
        T0 = now;
        repPhase = 0; repLen = 0; // forces a new repeat
        nextStepSec = 0; stepIdx = -1; staggerFlip = false;
        lenSec = gestureLengthBeats (cur->lengthIdx) * 60.0 / bpm;

        // quantize set in seconds (sorted)
        rateSetSec.clear();
        for (const auto& v : cur->rateSet) rateSetSec.push_back (toDomain (v, Domain::Time, bpm));
        if (rateSetSec.empty())
            for (double b : { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125, 0.0625, 0.03125 })
                rateSetSec.push_back (b * 60.0 / bpm);
        std::sort (rateSetSec.begin(), rateSetSec.end());

        tape.restart(); macroTape.restart();
        if (cur->reverb.cutOnRelease) reverb.clear();
        uiActiveSlot = slot;
        uiNoise = cur->noiseSource || ! cur->stutterActive;

        if (pendingRelease) { pendingRelease = false; heldSlot = -1; applyRelease (ppq); }
        control (bpm);
    }

    void applyRelease (double ppq)
    {
        if (cur == nullptr) return;
        released = true;
        switch (cur->releaseMode)
        {
            case 0: { const double gb = std::max (0.0625, gridBeats (cur->gridIdx)); endPpq = std::ceil (ppq / gb - 1e-6) * gb; break; }
            case 1: endCycles = std::floor (elapsed / std::max (1e-3, lenSec)) + 1.0; break;
            case 3: endPpq = ppq; break;
            default: break; // Latch / Stick keep going until retriggered
        }
    }

    void beginStop()
    {
        active = false;
        fadingOut = true;
        endPpq = -1;
        if (cur != nullptr && cur->reverb.cutOnRelease) reverbCutPending = true;
    }

    double gesturePosition() const
    {
        const double cycles = elapsed / std::max (1e-3, lenSec);
        if (cur->releaseMode == 4) return std::min (cycles, 1.0);                  // Stick
        if (cur->palindrome) { const double c = std::fmod (cycles, 2.0); return c <= 1.0 ? c : 2.0 - c; }
        return cycles - std::floor (cycles);
    }

    // ------------------------------------------------------------ control rate
    void control (double bpm)
    {
        if (cur == nullptr) return;
        if (reverbCutPending) { reverb.clear(); reverbCutPending = false; }

        if (active && cur->releaseMode == 1 && endCycles > 0 && elapsed / std::max (1e-3, lenSec) >= endCycles)
            beginStop();

        pos = gesturePosition();
        const auto& g = *cur;
        computeVariation();

        // quantized rate stepping
        if (g.quantize && active)
        {
            int guard = 0;
            while (elapsed >= nextStepSec && guard++ < 64)
            {
                chooseStepRate (g.stutterRate.eval (pos, bpm));
                nextStepSec += std::max (0.002, g.stepTime.eval (pos, bpm) * var.stepMul);
            }
        }

        if (g.noiseSource) noiseGain = (float) std::pow (10.0, std::clamp (g.noiseLevel.eval (pos, bpm), -60.0, 6.0) / 20.0);

        gateOn = g.gateOn || var.gateMul < 0.999;
        gateWidth = (g.gateOn ? g.gateWidth.eval (pos, bpm) : 1.0) * var.gateMul;
        gateTail = g.gateOn ? g.gateTail : 0.3;

        // effects
        crusherOn = g.crusher.on;   if (crusherOn) crusher.set (g.crusher.bits.eval (pos, bpm), g.crusher.mix.eval (pos, bpm));
        lofiOn = g.lofi.on;         if (lofiOn) lofi.set (g.lofi.rate.eval (pos, bpm), g.lofi.mix.eval (pos, bpm), sr);
        lowpassOn = g.lowpass.on;   if (lowpassOn) lowpass.set (g.lowpass.cutoff.eval (pos, bpm), g.lowpass.res.eval (pos, bpm), g.lowpass.mix.eval (pos, bpm), sr);
        highpassOn = g.highpass.on; if (highpassOn) highpass.set (g.highpass.cutoff.eval (pos, bpm), g.highpass.res.eval (pos, bpm), g.highpass.mix.eval (pos, bpm), sr);
        bandOn = g.bandpass.on;     if (bandOn) band.set (g.bandpass.lowCut.eval (pos, bpm), g.bandpass.highCut.eval (pos, bpm), g.bandpass.lowRes.eval (pos, bpm), g.bandpass.highRes.eval (pos, bpm), sr);
        flangerOn = g.flanger.on;
        if (flangerOn) flanger.set (g.flanger.delay.eval (pos, bpm), g.flanger.rate.eval (pos, bpm), g.flanger.width.eval (pos, bpm),
                                    g.flanger.feedback.eval (pos, bpm), g.flanger.mix.eval (pos, bpm), 0.5, 0.25, g.flanger.waveform, 1);
        chorusOn = g.chorus.on;
        if (chorusOn) chorus.set (g.chorus.delay.eval (pos, bpm), g.chorus.rate.eval (pos, bpm), g.chorus.width.eval (pos, bpm),
                                  g.chorus.feedback.eval (pos, bpm), g.chorus.mix.eval (pos, bpm), g.chorus.voiceSpread.eval (pos, bpm),
                                  g.chorus.stereoSpread.eval (pos, bpm), g.chorus.waveform, 2);
        combOn = g.comb.on;
        if (combOn) comb.set (g.comb.freq.eval (pos, bpm), g.comb.spacing.eval (pos, bpm), g.comb.feedback.eval (pos, bpm), g.comb.mix.eval (pos, bpm), g.comb.inverted);
        phaserOn = g.phaser.on;
        if (phaserOn) phaser.set (g.phaser.cutoff.eval (pos, bpm), g.phaser.amount.eval (pos, bpm), g.phaser.feedback.eval (pos, bpm),
                                  g.phaser.rate.eval (pos, bpm), g.phaser.mix.eval (pos, bpm), g.phaser.poles);
        tapeOn = g.tapestop.on;     if (tapeOn) tape.set (g.tapestop.slowdown.eval (pos, bpm), g.tapestop.mix.eval (pos, bpm));
        reverbOn = g.reverb.on;
        if (reverbOn) reverb.set (g.reverb.size.eval (pos, bpm), g.reverb.mix.eval (pos, bpm), g.reverb.damping.eval (pos, bpm),
                                  g.reverb.brightness.eval (pos, bpm), g.reverb.width.eval (pos, bpm), g.reverb.preDelay.eval (pos, bpm));
        distOn = g.dist.on;
        if (distOn) dist.set (g.dist.mode, g.dist.typeLow, g.dist.typeHigh, g.dist.driveLow.eval (pos, bpm), g.dist.driveHigh.eval (pos, bpm),
                              g.dist.tone.eval (pos, bpm), g.dist.dc.eval (pos, bpm), g.dist.mix.eval (pos, bpm), g.dist.crossover.eval (pos, bpm));
        delayOn = g.delay.on;
        if (delayOn) delay.set (g.delay.timeL.eval (pos, bpm), g.delay.timeR.eval (pos, bpm), g.delay.fbL.eval (pos, bpm),
                                g.delay.fbR.eval (pos, bpm), g.delay.mixL.eval (pos, bpm), g.delay.mixR.eval (pos, bpm));
        panOn = g.pan.on;
        if (panOn) { panWidth = (float) std::clamp (g.pan.width.eval (pos, bpm), 0.0, 1.0); panCentre = (float) std::clamp (g.pan.centre.eval (pos, bpm), 0.0, 1.0); }
        wetLevel = g.wetGain.on ? (float) std::pow (10.0, g.wetGain.level.eval (pos, bpm) / 20.0) : 1.0f;
        dryOn = g.dryGain.on;
        dryLevel = dryOn ? (float) std::pow (10.0, g.dryGain.level.eval (pos, bpm) / 20.0) : 0.0f;
        limiterOn = g.limiter.on;
        if (limiterOn) limiter.set (g.limiter.threshold.eval (pos, bpm), g.limiter.output.eval (pos, bpm));

        // MPCe macro stage
        macroCrushOn = var.crush > 0.01;
        if (macroCrushOn) macroCrush.set (16.0 - var.crush * 12.0, std::min (1.0, var.crush * 1.5));
        macroTiltOn = std::abs (var.tilt) > 0.01;
        if (macroTiltOn)
        {
            if (var.tilt < 0) macroLP.set (20000.0 * std::pow (2.0, var.tilt * 7.0), 0.9, 1.0, sr);
            else              macroHP.set (20.0 * std::pow (2.0, var.tilt * 8.0), 0.8, 1.0, sr);
        }
        macroVerbOn = var.space > 0.01;
        if (macroVerbOn) macroVerb.set (9.0, var.space, 0.35, 0.6, 1.0, 0.02);
        macroTapeOn = var.slow > 0.01;
        if (macroTapeOn) macroTape.set (var.slow * pos * pos * 0.9, 1.0);

        uiPos = (float) pos;
        uiRateBeats = (float) (lastRateSec * bpm / 60.0);
    }

    void computeVariation()
    {
        float x = ex, y = ey;
        const float z = ez;
        uiX = x; uiY = y; uiZ = z;
        if (! morphOn) { var = Variation(); return; }
        if (snap) { x = x < 0.5f ? 0.0f : 1.0f; y = y < 0.5f ? 0.0f : 1.0f; }

        const double w[4] = { (1 - x) * (1 - y), x * (1 - y), (1 - x) * y, x * y };
        const double depth = 1.0 - pressureDepth * (1.0 - z);
        auto blendLog = [&] (double Variation::* m)
        {
            double s = 0;
            for (int i = 0; i < 4; ++i) s += w[i] * std::log (variations[(size_t) i].*m);
            return std::exp (s * depth);
        };
        auto blendLin = [&] (double Variation::* m)
        {
            double s = 0;
            for (int i = 0; i < 4; ++i) s += w[i] * (variations[(size_t) i].*m);
            return s * depth;
        };
        var.rateMul = blendLog (&Variation::rateMul);
        var.stepMul = blendLog (&Variation::stepMul);
        var.gateMul = std::min (1.0, blendLog (&Variation::gateMul));
        var.pitchJitter = blendLin (&Variation::pitchJitter);
        var.reverseChance = blendLin (&Variation::reverseChance);
        var.panSpread = blendLin (&Variation::panSpread);
        var.crush = blendLin (&Variation::crush);
        var.tilt = blendLin (&Variation::tilt);
        var.space = blendLin (&Variation::space);
        var.slow = blendLin (&Variation::slow);
    }

    void chooseStepRate (double target)
    {
        const int n = (int) rateSetSec.size();
        auto closest = [&]
        {
            int best = 0; double bestD = 1e9;
            for (int i = 0; i < n; ++i)
            {
                const double d = std::abs (std::log (rateSetSec[(size_t) i] / std::max (1e-6, target)));
                if (d < bestD) { bestD = d; best = i; }
            }
            return best;
        };
        switch (cur->stepMode)
        {
            case 0: stepRate = target; return;                                   // Free
            case 1: stepIdx = closest(); break;                                  // Closest
            case 2: case 3:                                                      // Walk / Skip
            {
                const int c = closest(), jump = cur->stepMode == 2 ? 1 : 2;
                if (stepIdx < 0) stepIdx = c;
                else if (c > stepIdx) stepIdx = std::min (c, stepIdx + jump);
                else if (c < stepIdx) stepIdx = std::max (c, stepIdx - jump);
                break;
            }
            case 4: stepIdx = std::min (n - 1, closest() + (staggerFlip ? 1 : 0)); staggerFlip = ! staggerFlip; break; // Stagger
            default: stepIdx = (int) (rng() % (unsigned) n); break;              // Random
        }
        stepRate = rateSetSec[(size_t) std::clamp (stepIdx, 0, n - 1)];
    }

    double jitterSemis (const Jitter& j, double bpm)
    {
        if (! j.active || j.type != 0) return 0.0;
        if (uni (rng) > j.rate / 9.0) return 0.0;
        const double off = j.pitchOffset.eval (pos, bpm);
        const double lo = j.negDepth.eval (pos, bpm), hi = j.posDepth.eval (pos, bpm);
        return std::clamp (off * (lo + (hi - lo) * uni (rng)), -24.0, 24.0);
    }

    void newRepeat (double bpm)
    {
        const auto& g = *cur;
        double rate = g.quantize ? stepRate : g.stutterRate.eval (pos, bpm);
        if (rate <= 0) rate = g.stutterRate.eval (pos, bpm);
        rate *= var.rateMul;
        if (g.rateJitter.active && g.rateJitter.type == 1 && uni (rng) < g.rateJitter.rate / 9.0)
            rate += uni (rng) * g.rateJitter.maxRhythm.eval (pos, bpm);
        lastRateSec = rate;
        uiRepeats.fetch_add (1, std::memory_order_relaxed);
        repLen = std::clamp (rate * sr, 16.0, (double) kRing / 4.0);
        repPhase = 0;

        double semis = jitterSemis (g.rateJitter, bpm);
        if (var.pitchJitter > 0.05) semis += std::round ((uni (rng) * 2.0 - 1.0) * var.pitchJitter);
        const double sl = semis + jitterSemis (g.leftJitter, bpm);
        const double sR = g.lrLocked ? sl : semis + jitterSemis (g.rightJitter, bpm);
        pitchL = std::pow (2.0, sl / 12.0);
        pitchR = std::pow (2.0, sR / 12.0);

        const bool flip = uni (rng) < var.reverseChance;
        revL = g.reverseLeft != flip;
        revR = (g.lrLocked ? g.reverseLeft : g.reverseRight) != flip;

        const double lenSamples = lenSec * sr;
        auto positionFor = [&] (const Curve& c)
        {
            double p = std::clamp (c.eval (pos, bpm), 0.0, 1.0);
            if (g.posMovement == 1) { const int d = positionGridDivisions (g.posGrid); p = std::floor (p * d) / d; }
            else if (g.posMovement == 2) p *= uni (rng);
            return p;
        };
        double startL = (double) T0, startR = (double) T0;
        if (g.posActive)
        {
            startL = (double) T0 + positionFor (g.posLeft) * lenSamples;
            startR = g.lrLocked ? startL : (double) T0 + positionFor (g.posRight) * lenSamples;
        }
        readL = std::min (startL, (double) now);
        readR = std::min (startR, (double) now);
        // A reversed repeat needs the whole segment to exist already: play the most recent
        // full segment backwards instead of reading audio that hasn't arrived yet.
        if (revL) readL = std::min (readL, (double) now - repLen * pitchL);
        if (revR) readR = std::min (readR, (double) now - repLen * pitchR);

        // random pan per repeat (SHATTER etc.)
        const double pn = var.panSpread > 0.01 ? (uni (rng) * 2.0 - 1.0) * var.panSpread : 0.0;
        const double a = (pn + 1.0) * dsp::kPi * 0.25;
        repPanL = (float) (std::cos (a) * 1.41421356);
        repPanR = (float) (std::sin (a) * 1.41421356);
    }

    void noiseSample (float& l, float& r)
    {
        noiseState = noiseState * 1664525u + 1013904223u;
        const float a = (float) (noiseState >> 9) * (1.0f / 4194304.0f) - 1.0f;
        noiseState = noiseState * 1664525u + 1013904223u;
        const float b = (float) (noiseState >> 9) * (1.0f / 4194304.0f) - 1.0f;
        l = a * noiseGain * 0.5f;
        r = b * noiseGain * 0.5f;
    }

    float readRing (const std::vector<float>& ring, double p) const
    {
        p = std::clamp (p, (double) (now - kRing + 4), (double) now);
        const double fl = std::floor (p);
        const long long i0 = (long long) fl;
        const float t = (float) (p - fl);
        return dsp::lerpf (ring[(size_t) (i0 & kRingMask)], ring[(size_t) ((i0 + 1) & kRingMask)], t);
    }

    void stutterSample (float& l, float& r, double bpm)
    {
        if (repPhase >= repLen) newRepeat (bpm);

        const double ph = repPhase;
        const double pl = revL ? readL + (repLen - 1.0 - ph) * pitchL : readL + ph * pitchL;
        const double pr = revR ? readR + (repLen - 1.0 - ph) * pitchR : readR + ph * pitchR;
        l = readRing (ringL, pl);
        r = readRing (ringR, pr);

        // de-click at repeat edges
        const double fade = std::max (1.0, std::min (0.0015 * sr, repLen / 8.0));
        float e = (float) std::min ({ 1.0, ph / fade, (repLen - ph) / fade });

        if (gateOn && gateWidth < 0.999)
        {
            const double f = ph / repLen, w = std::clamp (gateWidth, 0.0, 1.0);
            if (f > w)
            {
                const double rel = std::max (0.01, gateTail * (1.0 - w) * 0.8);
                e *= (float) std::max (0.0, 1.0 - (f - w) / rel);
            }
        }
        l *= e * repPanL;
        r *= e * repPanR;
        repPhase += 1.0;
    }

    // ------------------------------------------------------------ effects
    void resetFx()
    {
        lowpass.reset(); highpass.reset(); band.reset(); flanger.reset(); chorus.reset(); comb.reset();
        phaser.reset(); tape.reset(); reverb.clear(); dist.reset(); delay.reset(); macroTape.reset(); macroVerb.clear();
        macroLP.reset(); macroHP.reset();
    }

    void processChain (float& l, float& r)
    {
        if (cur != nullptr)
        {
            for (int id : cur->chain)
            {
                switch (id)
                {
                    case CDistort:  if (distOn) dist.process (l, r); break;
                    case CLofi:     if (lofiOn) lofi.process (l, r); break;
                    case CBitCrush: if (crusherOn) crusher.process (l, r); break;
                    case CChorus:   if (chorusOn) chorus.process (l, r); break;
                    case CComb:     if (combOn) comb.process (l, r); break;
                    case CReverb:   if (reverbOn) reverb.process (l, r); break;
                    case CFlanger:  if (flangerOn) flanger.process (l, r); break;
                    case CLowpass:  if (lowpassOn) lowpass.process (l, r); break;
                    case CPhaser:   if (phaserOn) phaser.process (l, r); break;
                    case CTapestop: if (tapeOn) tape.process (l, r); break;
                    case CHighpass: if (highpassOn) highpass.process (l, r); break;
                    default: break;
                }
            }
            if (bandOn) band.process (l, r);
            if (delayOn) delay.process (l, r);
            if (panOn)
            {
                const float mid = 0.5f * (l + r), side = 0.5f * (l - r) * panWidth;
                const float a = panCentre * (float) dsp::kPi * 0.5f;
                l = (mid + side) * std::cos (a) * 1.41421356f;
                r = (mid - side) * std::sin (a) * 1.41421356f;
            }
        }
        else
        {
            // keep tails ringing after the gesture is gone
            if (reverbOn) reverb.process (l, r);
            if (delayOn) delay.process (l, r);
        }

        if (macroTapeOn) macroTape.process (l, r);
        if (macroCrushOn) macroCrush.process (l, r);
        if (macroTiltOn) { if (var.tilt < 0) macroLP.process (l, r); else macroHP.process (l, r); }
        if (macroVerbOn) macroVerb.process (l, r);
    }

    // state
    double sr = 44100.0;
    std::vector<float> ringL, ringR;
    long long now = 0, T0 = 0;

    const Bank* bank = nullptr;
    uint32_t noiseState = 0x1234567u;
    float noiseGain = 0.5f;
    const Gesture* cur = nullptr;
    int curSlot = -1, pendingSlot = -1, heldSlot = -1;
    double pendingPpq = 0, endPpq = -1, endCycles = -1;
    bool active = false, released = false, fadingOut = false, pendingRelease = false, reverbCutPending = false;
    double elapsed = 0, lenSec = 2, pos = 0;

    double repPhase = 0, repLen = 0, readL = 0, readR = 0, pitchL = 1, pitchR = 1, lastRateSec = 0.125;
    bool revL = false, revR = false;
    float repPanL = 1, repPanR = 1;

    std::vector<double> rateSetSec;
    double nextStepSec = 0, stepRate = 0;
    int stepIdx = -1;
    bool staggerFlip = false;

    bool gateOn = false;
    double gateWidth = 1.0, gateTail = 0.5;
    float env = 0, envCoef = 0.005f;

    // MPCe
    float ex = 0.0f, ey = 0.0f, ez = 1.0f, pressureDepth = 0.5f;
    bool morphOn = true, snap = false;
    Variation var;

    std::minstd_rand rng { 0x5EED };
    std::uniform_real_distribution<double> uni { 0.0, 1.0 };

    // fx
    dsp::Crusher crusher, macroCrush;
    dsp::Lofi lofi;
    dsp::Filter lowpass, highpass, macroLP, macroHP;
    dsp::BandEdges band;
    dsp::ModDelay flanger, chorus;
    dsp::Comb comb;
    dsp::Phaser phaser;
    dsp::Tapestop tape, macroTape;
    dsp::Reverb reverb, macroVerb;
    dsp::Distortion dist;
    dsp::StereoDelay delay;
    dsp::Limiter limiter;
    bool crusherOn = false, lofiOn = false, lowpassOn = false, highpassOn = false, bandOn = false, flangerOn = false,
         chorusOn = false, combOn = false, phaserOn = false, tapeOn = false, reverbOn = false, distOn = false,
         delayOn = false, panOn = false, dryOn = false, limiterOn = false;
    bool macroCrushOn = false, macroTiltOn = false, macroVerbOn = false, macroTapeOn = false;
    float panWidth = 1, panCentre = 0.5f, wetLevel = 1, dryLevel = 0;
};

} // namespace sp
