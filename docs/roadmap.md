# SidMeister Implementation Roadmap

## Near-Term Tasks
- Implement the shared memory bus with proper I/O mapping and hook points for SID/CIAs.
- Build the 6510 CPU core with verified opcode coverage and cycle timing.
- Introduce CIA timer emulation sufficient for common SID player interrupt schemes.
- Replace the tone generator with SID synthesis driven by the new execution context loop.

## Emulation Milestones
1. Verified 6510 core: all opcodes, addressing modes, and cycle counts (including page-cross penalties).
2. Complete C64 memory map with bank switching and mirrored I/O regions.
3. CIA 6526 emulation covering timers A/B, TOD clock, and interrupt routing.
4. SID voice + filter model with cycle-stepped synthesiser and resampler.
5. Execution scheduler tying CPU, CIAs, and SID together under PAL/NTSC clocks.

## Tooling & Quality
- Establish unit tests for CPU opcodes and SID envelope/oscillator behaviour.
- Introduce logging/tracing flags for debugging player routines.
- Add continuous integration configuration once the repository is hosted.

## Assumptions
- Linux is the primary target for first release; macOS/Windows backends will follow once ALSA path is stable.
- SID playback prioritises PSID/RSID versions 1–3; PRG support is deferred.
- All third-party code (if needed) must be compatible with MIT licensing; custom implementations are preferred.
