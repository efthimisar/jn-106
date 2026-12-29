# JN-106 (Prisma Audio)
Six-voice Juno-60 / Juno-106 synth, VST3 for macOS. One-window panel with a scope, 256 factory patches.

- `Contents/Resources/S88/` inside the plugin holds the same pages for a host to show on two 480 px screens (`s88.json`).
- Every push to `main` builds the plugin with GitHub Actions (artifact `JN-106-mac`).

## Credits
- Engine and presets: [Ultramaster KR-106](https://github.com/kayrockscreenprinting/ultramaster_kr106) by Karl LaRocca.
- MPC port (engine wrapper): [sd88me/mpc-vst-jn106](https://github.com/sd88me/mpc-vst-jn106).
- Panel artwork and page layout: CreativeCave, [maschine-vst-jn-106](https://github.com/photogeen/maschine-vst-jn-106).
- Modified on 29 December 2026 for a macOS VST3 (new JUCE host interface and editor).

GPL-3.0-only (`LICENSE`). Independent project, not affiliated with any manufacturer.
