# SidMeister Architecture Overview

## Goals
- Cycle-accurate playback of PSID/RSID tracks without external runtime dependencies.
- Modular design so additional loaders, audio backends, and UI features can be slotted in.
- Initial Linux support with a clear path for macOS/Windows audio integration.

## High-Level Components

### 1. Front Controller (`src/sidmeister.c`)
Entry point that wires together configuration, subsystem initialization, main loop, and shutdown.

### 2. File & Metadata Subsystem
**Purpose:** Discover SID files, parse PSID/RSID headers, and expose song metadata.

- `loader/psid_loader.[ch]`: Header parsing, sanity checks, multi-song handling.
- Future loaders (e.g., PRG) implement the `sid_loader` interface.
- Catalog component caches metadata for the TUI list.

### 3. Emulation Core
Cycle-accurate emulation of the C64 environment needed to execute SID player routines.

- `emu/cpu_6510.[ch]`: 6502/6510 core with accurate timing, barrel shifter, illegal opcodes optionally stubbed.
- `emu/memory.[ch]`: Unified RAM/ROM map with IO hooks.
  - Provides layered region mapping so ROM overlays and I/O callbacks can coexist above the base 64 KiB RAM buffer.
- `emu/cia.[ch]`: Minimal CIA timer emulation for precise IRQ-driven playback.
  - Provides register-level emulation with timer A/B underflow interrupts, attachable to the memory bus at $DC00/$DD00 for I/O callbacks.
- `emu/sid_chip.[ch]`: Model of the MOS 6581/8580 voices, envelope, filters, and audio mixing.
- `emu/execution_context.[ch]`: Orchestrates CPU cycles, handles frame scheduling, exposes audio frames to the mixer.
- Strict time-keeping uses a master clock (approx. 985248 Hz PAL / 1022727 Hz NTSC) selectable from SID header.

### 4. Audio Backend
Delivers mixed PCM samples to the OS.

- `audio/audio_backend.h`: Describes abstract API (`audio_backend_open`, `audio_backend_write`, etc.).
- `audio/linux_alsa.c`: Initial implementation using ALSA in blocking mode with double buffering.
- Placeholders for CoreAudio / WASAPI can be added without touching the caller.

### 5. Terminal UI
Character-based UI with the following regions:
1. File browser list + incremental search.
2. Now playing details (title, author, song length, subtune).
3. Visualization area (VU meters / rudimentary spectrum).
4. Footer with key bindings and playback state.

Implementation plan:
- Use `ncurses` for layout, keyboard handling, and color pairs.
- TUI runs in its own thread-safe loop; it pushes control events to a dispatcher consumed by the playback engine.
- Rendering stays decoupled from emulation by observing state snapshots.

### 6. Control & Scheduling
Bridges UI events, playback state, and audio streaming.

- `core/player.[ch]`: Controls tune init/play routines, handles song transitions, manages pause/resume.
- `core/playlist.[ch]`: Wraps directory listing, sort/filter, current index tracking.
- Uses producer/consumer queues for emulation -> audio sample flow to avoid blocking UI.

## Threading Model
- **Main thread:** Initializes systems, runs TUI event loop.
- **Emulation thread:** Runs 6510/SID cycle loop, produces PCM blocks.
- **Audio thread:** ALSA callback/write loop; consumes PCM from lock-free ring buffer.

Synchronization primitives provided by a small `util/lock.h` abstraction that maps to pthreads on Linux.

## Build System
- CMake-based project producing `sidmeister` executable.
- Top-level options: `SIDMEISTER_BUILD_TESTS`, `SIDMEISTER_USE_SANITIZERS`.
- Organized under `src/`, `include/`, `tests/`.

## Next Steps
1. Implement build scaffolding and subsystem headers.
2. Flesh out CPU and SID chip emulation incrementally with unit tests and reference vectors.
3. Integrate ALSA backend and confirm basic audio pipeline with synthetic tone before tying in SID playback.
4. Develop TUI navigation and state rendering.
