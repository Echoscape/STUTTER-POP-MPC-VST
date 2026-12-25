# Stutter Pop (ECHOSCAPE) for MPC standalone

A gesture-based stutter / glitch insert effect in the spirit of Stutter Edit. It plays **Stutter Edit 1 and Stutter Edit 2 banks** and its own ECHOSCAPE banks, which use the SE2 format.

**Version 1.1** has a new glitch / cyberpunk touch UI ("NEON GRID") with live visualizers, room for 128 banks (up from 64), and a Knob FX mapping for the MPC Sample.

Needs **MPC OS 3.10.1 or later**, with **Preferences → Enhancements (Beta) → Enable Enhancements** and **External Plugin Support** turned on. It appears under **External Plugins** as an insert effect.

## Playing it
Insert effects get no MIDI on the MPC (that's Akai's rule), so gestures are played from the plugin's own controls:

| Page | What's there |
|---|---|
| **PADS** (F1) | 16 hold-to-play pads in MPC order (pad 1 bottom-left), with the gesture name under each pad. Hold a pad to play its gesture; lift your finger to release it. The XY pad on the right morphs between the four corners. The visualizers are around it (see below). |
| **PLAY** (F2) | Pad, Bank, Page, Pad Mode / Morph X, Morph Y, Intensity, Mix / Morph, Snap, Output, on the same neon grid. |

### The visualizers (PADS page)
- **Corner glow:** the quadrant of the XY field that leads the morph lights up in its colour, and **CORNER** names it (ORIGINAL, TIGHT, MELT or SHATTER).
- **L / R meters:** output level, cyan → magenta → red near 0 dBFS.
- **REPEAT:** the current stutter repeat length as a note value (1/16, 1/8T, 1/32…). It shows NOISE for SE1 generator gestures.
- **HIT box:** bursts with glitch blocks on every new stutter repeat, then fades, so you can see the stutter rhythm.
- **SPECTRUM.OUT:** a 10-band analyser of the output, 45 Hz to 14 kHz.
- **Progress bar:** 16 segments that show where the running gesture is in its length (its rate curves and effects follow this).

They update about 33 times a second, from display-only parameters that aren't automatable and don't affect the sound.

- **Morph mode** (default): one gesture per pad. The corners are variations of it: bottom-left **ORIGINAL**, bottom-right **TIGHT** (faster, choppier, brighter), top-left **MELT** (slower, darker, reverb, a tape slowdown that builds), top-right **SHATTER** (very fast, random pitch jumps, crush, scattered pan). **Intensity** sets how far from ORIGINAL the morph goes. **Snap** locks to the nearest corner.
- **Quad mode:** four gestures per pad, one per quadrant of the XY position (64 per page). Moving to another quadrant while holding switches gesture on the next grid point.
- **MPCe pads:** on the PADS page, Q-Links 1–3 are Morph X, Morph Y and Intensity. If you set your MPC Live III's MPCe pads to Q-Link XY mode, a pad's position and pressure can drive the morph, and you'll see the reticle and corner glow follow your finger. Q-Links 4–11 are Pad, Bank, Page, Mix, Output, Snap, Morph and Pad Mode. I couldn't test this without the hardware.
- **MPC Sample (Knob FX):** knobs 1–3 are Gesture (Pad), Morph X and Morph Y. With SHIFT held they're Bank, Intensity and Mix. The MPC Sample shows no plugin screen, so turn Gesture up to hold a gesture and back to Off to release it.
- Everything is automatable, so you can record pad presses and morph moves.

## Banks
- `Content/Banks/` inside the plugin folder ships the original **ECHOSCAPE Factory** bank (16 gestures).
- Put your own banks in a folder named **`Stutter Pop Banks`** at the root of the same drive as `VST2 Plugins`. Subfolders are fine. Banks are read when the plugin loads, so after adding banks, reload the plugin or restart the MPC.
  - **SE2:** `Documents/iZotope/Stutter Edit 2` (your own) or the factory folder; banks (`<Bank>`) and single exported gestures.
  - **SE1:** the `[E1].xml` preset banks, including the noise-generator gestures.
- Projects remember a bank by name, so adding banks doesn't shift your projects to the wrong one.
- Don't ship iZotope's banks with the plugin; only the ECHOSCAPE bank is yours to share.

### How faithful is it?
The engine is ECHOSCAPE's own, so gestures will sound related to Stutter Edit, not identical.
- **SE2** files have named settings, and everything is mapped: rate curves, the 6 quantize step modes, step time, gesture length, the 5 release modes, palindrome, buffer position, jitter, gate, and all effects in the gesture's own chain order.
- **SE1** files store unnamed numbered settings, so I decoded them from the factory banks:
  - **Confirmed by the gesture names:** stutter length lists, gesture length, gate, pan, filters, crusher, sample-rate reducer and amp envelope.
  - **Best guesses:** the delay-time menu order, the bandpass width scale and some release modes.

**Tested with the full Stutter Edit preset set (1.1):** all 54 SE1 banks in your archive load, 1,385 gestures. Each was rendered at all four corners and the centre, with no NaNs or crashes. That's the 11 SE1 banks from before plus 43 new ones: BT Signature Banks, Chips & Modems, Crushers, Cuts and Jumps, Filters & Modulators, Generators, Glitch, Instruments, Resonators, Space and Delay, Stereo Tricks and Time Warp.

About 2% of the test renders barely changed the test tone. Those are gestures that only sweep a filter or pan, or that need busier audio than a test tone to be heard. On desktop, loading all 57 banks takes under 0.1 s and uses about 6 MB.

## Files
- `src/StutterPop.cpp`: the plugin (settings, pads, banks, visualizer analysis)
- `src/StutterEngine.h`, `src/Effects.h`: DSP, with no per-sample trig functions (the MPC is a slow ARM CPU)
- `src/BankLoader.h`, `src/MiniXml.h`: SE1 / SE2 readers, no dependencies
- `skins/`: the touch UI that `build.py` copies, built by `skin/build_skins.py`
- `skin/basic/`: the same UI without the PADS page, a fallback (see below)
- `skin/build_skins.py`: draws every image (pads, XY field, meters, spectrum, HIT box, progress bar and the backgrounds) and writes `TUI.json` and `Q-Links.json`. The text in the images uses Anonymous Pro and Anton, both SIL Open Font License.
- `tests/bank_test.cpp`: loads every bank in a folder and renders every gesture

## If the PADS page doesn't load
The PADS page uses two skin widgets Akai marks as "less tested": the XY pad, and momentary buttons. Its visualizers are stacks of radio buttons (one per value), the same technique as the other ECHOSCAPE plugins. If the plugin shows no pages at all, replace `skins/` with the contents of `skin/basic/` and rebuild. If it works but the XY pad feels upside down, change `Parameter 6` to `Invert/Parameter 6` in the XYPad entry of `skins/TUI.json`.

## CPU / memory
- About 4 MB for the 12-second live buffer, plus around 6 MB for all 57 banks.
- The visualizers add ten band-pass filters on the output, which costs very little.
- On a desktop CPU the host simulator measures about 0.1% of one core per block. I haven't measured it on an MPC yet.
