# Validation Notes (interim)

- `psid_loader` and `playlist` now compile with the project’s default warning-as-error settings.
- To manually validate:
  1. `cmake -S . -B build`
  2. `cmake --build build`
  3. Run `build/src/sidmeister --test-tone` (requires ALSA playback). A 440 Hz sine wave plays for ~3 seconds, confirming the audio backend. Set `SIDMEISTER_SKIP_AUDIO=1` to bypass audio when testing on hosts without ALSA.
  4. Launch the TUI with `build/src/sidmeister --music music` (interactive; use arrow keys to browse, type to filter, `space` to toggle play/pause, `<`/`>` to change subtunes, `q` to quit). Without `--music`, the default `./music` directory is used. SID playback routes through the execution context: PSID data loads into RAM, init/play stubs run on the emulated CPU, CIAs drive tempo, and the SID core produces audio that is mixed in the ALSA callback (set `SIDMEISTER_SKIP_AUDIO=1` on hosts without ALSA to mute output). The info pane shows active subtune, clock mode, and elapsed play time.
- Sample metadata extraction was spot-checked against `music/000-036_The_Game_of_Life.sid` ensuring title/author fields populate as expected.

Automated unit coverage will be introduced once the CPU/SID emulation scaffolding is in place.
