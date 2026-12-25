# Stutter Pop by ECHOSCAPE

Stutter Pop: gesture stutter/glitch effect that plays Stutter Edit 1 and 2 banks, with 16 hold-to-play pads, an MPCe XY morph between four variations of each gesture, and a neon glitch UI with live spectrum, meters and gesture visualizers.

![Stutter Pop](previews/StutterPop_PADS.png)

| | |
|---|---|
| ![PLAY](previews/StutterPop_PLAY.png) |   |

## Downloads (version 1.1.0)

- [`ECHOSCAPE-Stutter-Pop-v1.1.0-MPC-Gen1.zip`](dist/ECHOSCAPE-Stutter-Pop-v1.1.0-MPC-Gen1.zip): MPC Live, Live II, One, One+, X, X SE, Key 61/37, Force (32-bit)
- [`ECHOSCAPE-Stutter-Pop-v1.1.0-MPC-Gen2.zip`](dist/ECHOSCAPE-Stutter-Pop-v1.1.0-MPC-Gen2.zip): MPC Live III, MPC XL and later (64-bit); effects also load on the MPC Sample
- [`ECHOSCAPE-Stutter-Pop-v1.1.0-Windows-CLAP.zip`](dist/ECHOSCAPE-Stutter-Pop-v1.1.0-Windows-CLAP.zip): Windows 64-bit CLAP
- [`ECHOSCAPE-Stutter-Pop-v1.1.0-Windows-VST3.zip`](dist/ECHOSCAPE-Stutter-Pop-v1.1.0-Windows-VST3.zip): Windows 64-bit VST3

The same zips can be attached to a GitHub release.

## Install on the MPC

Needs MPC OS 3.10.1 or later with External Plugin Support turned on:
Preferences > Enhancements (Beta) > Enable Enhancements and External Plugin Support.

  1. Unzip.
  2. Copy the folder "ECHOSCAPE - VST - Stutter Pop" into a folder named "VST2 Plugins"
     at the top of your MPC's drive (internal drive, SD card or USB stick). Create the folder if needed.
  3. Restart the MPC, then load Stutter Pop as an insert effect.

Each zip also has an INSTALL.txt.

## Source

Full MPC Plugin SDK project: `src/` (engine and plugin), `skin/` (skin builder), `skins/` (built skin), `ui.json`, `plugin.json`, plus the original notes in `PLUGIN-NOTES.md`. Build with `python3 tools/build.py "plugins/Stutter Pop" --target all` from the SDK.

*Screens above are rendered with the MPC Plugin SDK previewer; XY pads and live meters are drawn by the MPC itself.*

---
ECHOSCAPE · [thumpermusic.us](https://www.thumpermusic.us) · [Bandcamp](https://thumper1.bandcamp.com/) · [Ko-fi](https://ko-fi.com/jamiestarrmusic)
