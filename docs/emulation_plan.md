# SID Emulation Implementation Plan

This document tracks the concrete work items required to replace the temporary tone generator with a cycle-accurate MOS 6510 + SID audio pipeline.

## Phase 1 – Execution Environment Foundations

1. **Memory Map & Bus**
   - Implement banked RAM/ROM layout with shadowing for I/O regions ($D000–$DFFF), color RAM, and optional BASIC/KERNAL ROMs.
   - Current status: BASIC/KERNAL/CHAR ROM loading (from ./roms or env overrides) and banking via the 6510 CPU port are implemented; colour RAM mirroring and cartridge banking remain.
   - Provide callback hooks for SID and CIA registers; mirror read/write behaviour as per C64 schematics.
   - Unit-test address decoding to ensure writes land in the correct regions.

2. **CPU 6510 Core**
   - Implement full 6502/6510 instruction set with documented cycle counts, including page-cross penalties and unofficial opcodes (flagged for logging until needed).
   - Current status: load/store, logical, arithmetic (including decimal-mode ADC/SBC), compare, shift, branch, stack, and transfer instructions execute with cycle accounting; common unofficial NOP variants are mapped. Remaining work: full illegal opcode coverage and regression tests.
   - 6510 I/O port ($0000/$0001) emulated with callbacks for memory banking; integration with full C64 memory map is pending.
   - Develop opcode regression tests using known vectors (e.g., Klaus Dormann suite).

3. **CIAs & Timer Events**
   - Emulate both CIA chips with timer A/B, time-of-day, and interrupt lines.
   - Status: timer cascade, TOD clocking, and IRQ routing implemented; serial shift logic remains pending.
   - Support standard raster IRQ patterns used by SID players (timer-driven or IRQ hooking).

## Phase 2 – SID Chip Synthesis

4. **SID Voice Model**
   - Implement oscillator waveforms, ADSR envelope generator (addressing bug handling), and voice mixing.
   - Provide both 6581 and 8580 characteristics with configurable parameters.
   - Validate with reference tables and compare against captured waveforms.

5. **Filters & Analog Path**
   - Model the multimode filter (LP/BP/HP) using established approximations.
   - Include non-linear mixing quirks (e.g., 6581 distortion) toggleable per model.

6. **Sample Output & Resampling**
   - Integrate a sample accumulator that advances the SID in lockstep with CPU cycles, producing PCM at the configured sample rate via band-limited resampling.
   - Current status: per-sample accumulation and averaging are in place with FIFO hand-off to ALSA; further improvements (band-limited interpolation) remain a future enhancement.

## Phase 3 – Integration & Control

7. **Execution Scheduler**
   - Build the `sid_execution_context` loop to run CPU cycles, service CIA events, and step the SID until enough samples are produced.
   - Respect PAL/NTSC clock selection derived from PSID header flags.
   - Status: cycle-accurate stepping, frame-rate control, NMI helpers, and trace callbacks are implemented; breakpoint management/debug CLI integration remains.

8. **PSID Driver Glue**
   - Load PSID data into RAM, call init routine with subtune index, and repeatedly invoke play routine every frame/raster IRQ as specified by speed flags.
   - Ensure multi-song switching re-runs init with proper zero-page state reset.

9. **Player Wiring**
   - Replace the synthetic tone callback with execution context stepping and audio buffer fills.
   - Update status displays to show real-time registers (optional) and playback duration estimates.

## Phase 4 – Validation & Tooling

10. **Automated Testing**
    - Add unit tests for CPU instructions, SID ADSR envelopes, and known SID tunes (checksum/snapshot comparisons).
    - Integrate CI runs with sanitized builds when feasible.

11. **Debug Facilities**
    - Introduce tracing/logging (CPU instruction trace, SID register dumps) gated behind CLI flags.
    - Add a headless mode for automated playback verification.

12. **Performance Tuning**
    - Profile CPU usage; ensure real-time playback margin on target platforms.
    - Implement fast-forward / skip support as quality-of-life improvements.

## References & Resources

- Official MOS 6502/6510 programming manual.
- CIA 6526 datasheet for timer behaviour.
- SID chip documentation (6581/8580) and analyses by Dag Lem, resid docs.
- Klaus Dormann functional tests for 6502 CPU.
- SIDPlay2 / reSID architecture for comparison (licensing review pending if code borrowing becomes necessary).

> Milestones should be tackled sequentially when possible, but Phase 2 and 3 tasks can overlap once the CPU and basic memory model are stable. Update this document as components land to keep the roadmap accurate.
