#define _POSIX_C_SOURCE 199309L

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <inttypes.h>

#include "sidmeister/audio_backend.h"
#include "sidmeister/cia.h"
#include "sidmeister/cpu_6510.h"
#include "sidmeister/execution_context.h"
#include "sidmeister/memory.h"
#include "sidmeister/memory_map.h"
#include "sidmeister/player.h"
#include "sidmeister/psid_loader.h"
#include "sidmeister/sid_chip.h"

struct sid_player {
    struct sid_player_config config;
    enum sid_player_state state;
    char *current_path;
    size_t current_subtune;
    bool loaded;

    struct audio_backend *backend;
    bool backend_started;

    struct sid_memory_bus *memory;
    struct sid_cpu6510 *cpu;
    struct sid_cia *cia1;
    struct sid_cia *cia2;
    struct sid_execution_context *execution;
    struct sid_sidchip *sid;
    struct sid_memory_map *memory_map;
    uint8_t *basic_rom;
    size_t basic_rom_size;
    uint8_t *kernal_rom;
    size_t kernal_rom_size;
    uint8_t *char_rom;
    size_t char_rom_size;
    struct sid_tune_metadata metadata;
    uint8_t *tune_buffer;
    size_t tune_size;
    size_t tune_data_offset;
    size_t tune_data_length;
    uint32_t clock_hz;
    double cycles_per_sample;
    double cycle_accumulator;
    double play_interval_cycles;
    double play_cycle_accumulator;
    double play_speed;
    bool fast_forward;
    bool init_ran;
    bool play_ready;
    bool is_ntsc;
    uint64_t elapsed_cycles;
    enum sid_player_timing_mode timing_mode;
    double timing_rate_hz;
    enum sid_player_clock_mode clock_mode;
    bool clock_forced;
    bool trace_enabled;
    bool trace_available;
    FILE *trace_file;
    bool trace_close;
    char *trace_destination;
    void (*trace_callback)(uint16_t pc,
                           uint8_t opcode,
                           const struct sid_cpu_state *state,
                           uint32_t cycles,
                           void *context);
    void *trace_context;
    double voice_levels[SID_SID_VOICE_COUNT];
    double mix_level;
    double last_frame_cycles;
    uint16_t init_stub_start;
    uint16_t init_stub_end;
    uint16_t play_stub_start;
    uint16_t play_stub_end;
    uint8_t active_subtune;
    bool rsid_via_cia;
    uint64_t last_poll_ns;
    uint64_t monitor_cycles_accumulated;
    uint64_t monitor_last_ns;
    double monitor_cycles_per_second;
};

#define SID_PLAYER_CLOCK_HZ_PAL 985248u
/* Stubs live in the "tape buffer" area ($CF00–$CF1F), which is always RAM
   regardless of the banking state.  The kernal-ROM region ($E000–$FFFF) must
   not be used: once kernal ROM is mapped our writes go to underlying RAM but
   CPU instruction fetches return ROM bytes, making the stubs invisible. */
#define SID_PLAYER_INIT_STUB_ADDR 0xCF00u
#define SID_PLAYER_PLAY_STUB_ADDR 0xCF10u
/* Parking address ($CF1D–$CF1F): a 3-byte JMP-to-itself placed just past
   the largest possible play stub ($CF10–$CF1C).  The CPU idles here between
   stub calls so it cannot execute garbage or corrupt memory. */
#define SID_PLAYER_PARK_ADDR      0xCF1Du
#define SID_PLAYER_INIT_MAX_CYCLES 200000u
#define SID_PLAYER_PLAY_MAX_CYCLES 60000u

static uint64_t sid_player_monotonic_time_ns(void);
static void sid_player_run_cycles(struct sid_player *player, uint32_t cycles);
static void sid_player_load_rom_assets(struct sid_player *player);
static void sid_player_refresh_levels(struct sid_player *player);
static void sid_player_trace_adapter(void *context,
                                     uint16_t pc,
                                     uint8_t opcode,
                                     const struct sid_cpu_state *state,
                                     uint32_t cycles);
static void sid_player_trace_file(uint16_t pc,
                                  uint8_t opcode,
                                  const struct sid_cpu_state *state,
                                  uint32_t cycles,
                                  void *context);

static inline void sid_player_mem_write(struct sid_player *player, uint16_t address, uint8_t value)
{
    sid_memory_write(player->memory, address, value);
}

static inline uint8_t sid_player_mem_read(struct sid_player *player, uint16_t address)
{
    return sid_memory_read(player->memory, address);
}

static double sid_player_subtune_speed_hz(const struct sid_player *player, size_t subtune, bool *out_use_cia)
{
    bool cia_clock = false;
    if (player) {
        if (subtune < 32) {
            cia_clock = ((player->metadata.speed_flags >> subtune) & 0x1u) != 0;
        } else if (player->metadata.songs > 0) {
            cia_clock = ((player->metadata.speed_flags >> 31) & 0x1u) != 0;
        }
    }

    if (out_use_cia) {
        *out_use_cia = cia_clock;
    }

    if (cia_clock) {
        return 60.0;
    }
    if (player && player->is_ntsc) {
        return 60.0;
    }
    return 50.0;
}

static void sid_player_clear_memory(struct sid_player *player)
{
    uint8_t *mem = sid_memory_data(player->memory);
    if (!mem) {
        return;
    }
    memset(mem, 0, sid_memory_size(player->memory));
}

static uint64_t sid_player_monotonic_time_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void sid_player_trace_file(uint16_t pc,
                                  uint8_t opcode,
                                  const struct sid_cpu_state *state,
                                  uint32_t cycles,
                                  void *context)
{
    FILE *fp = context;
    if (!fp) {
        return;
    }

    if (!state) {
        fprintf(fp, "%04X  %02X  cycles=%" PRIu32 " (no state)\n", pc, opcode, cycles);
    } else {
        fprintf(fp,
                "%04X  %02X  A:%02X X:%02X Y:%02X SP:%02X P:%02X  CYC:%" PRIu64 " (+%" PRIu32 ")\n",
                pc,
                opcode,
                state->a,
                state->x,
                state->y,
                state->sp,
                state->status,
                (uint64_t)state->cycles,
                cycles);
    }
    fflush(fp);
}

static void sid_player_trace_adapter(void *context,
                                     uint16_t pc,
                                     uint8_t opcode,
                                     const struct sid_cpu_state *state,
                                     uint32_t cycles)
{
    struct sid_player *player = context;
    if (!player || !player->trace_enabled) {
        return;
    }

    if (player->trace_callback) {
        player->trace_callback(pc, opcode, state, cycles, player->trace_context);
    }

    if (player->trace_file) {
        sid_player_trace_file(pc, opcode, state, cycles, player->trace_file);
    }
}

static uint8_t *sid_player_load_rom_file(const char *path, size_t expected_size, size_t *out_size)
{
    if (!path) {
        return NULL;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return NULL;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long length = ftell(fp);
    if (length < 0) {
        fclose(fp);
        return NULL;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }

    if (expected_size > 0 && (size_t)length < expected_size) {
        fclose(fp);
        return NULL;
    }

    size_t alloc_size = expected_size > 0 ? expected_size : (size_t)length;
    uint8_t *buffer = malloc(alloc_size);
    if (!buffer) {
        fclose(fp);
        return NULL;
    }

    size_t read = fread(buffer, 1, alloc_size, fp);
    fclose(fp);
    if (read < alloc_size) {
        free(buffer);
        return NULL;
    }

    if (out_size) {
        *out_size = alloc_size;
    }
    return buffer;
}

static void sid_player_load_rom_assets(struct sid_player *player)
{
    if (!player) {
        return;
    }

    const char *basic_path = getenv("SIDMEISTER_BASIC_ROM");
    if (!basic_path || basic_path[0] == '\0') {
        basic_path = "./roms/basic.bin";
    }
    player->basic_rom = sid_player_load_rom_file(basic_path, 0x2000u, &player->basic_rom_size);

    const char *kernal_path = getenv("SIDMEISTER_KERNAL_ROM");
    if (!kernal_path || kernal_path[0] == '\0') {
        kernal_path = "./roms/kernal.bin";
    }
    player->kernal_rom = sid_player_load_rom_file(kernal_path, 0x2000u, &player->kernal_rom_size);

    const char *char_path = getenv("SIDMEISTER_CHAR_ROM");
    if (!char_path || char_path[0] == '\0') {
        char_path = "./roms/chargen.bin";
    }
    player->char_rom = sid_player_load_rom_file(char_path, 0x1000u, &player->char_rom_size);
}

static void sid_player_recalculate_interval(struct sid_player *player)
{
    if (!player || player->timing_rate_hz <= 0.0 || player->clock_hz == 0) {
        return;
    }
    double effective = player->timing_rate_hz * (player->play_speed > 0.0 ? player->play_speed : 1.0);
    if (effective <= 0.0) {
        effective = player->timing_rate_hz;
    }
    player->play_interval_cycles = (double)player->clock_hz / effective;
}

static void sid_player_record_cycles(struct sid_player *player, uint32_t cycles)
{
    if (!player || cycles == 0) {
        return;
    }

    player->monitor_cycles_accumulated += cycles;
    uint64_t now = sid_player_monotonic_time_ns();
    if (now == 0) {
        return;
    }
    if (player->monitor_last_ns == 0) {
        player->monitor_last_ns = now;
        return;
    }

    uint64_t delta_ns = now - player->monitor_last_ns;
    if (delta_ns < 50000000ull) { /* update roughly every 50ms */
        return;
    }

    double delta_seconds = (double)delta_ns / 1000000000.0;
    if (delta_seconds <= 0.0) {
        player->monitor_last_ns = now;
        player->monitor_cycles_accumulated = 0;
        return;
    }

    double cps = (double)player->monitor_cycles_accumulated / delta_seconds;
    player->monitor_cycles_per_second = cps;
    player->monitor_cycles_accumulated = 0;
    player->monitor_last_ns = now;
}

static void sid_player_refresh_levels(struct sid_player *player)
{
    if (!player || !player->sid) {
        return;
    }
    sid_sidchip_levels(player->sid, player->voice_levels, SID_SID_VOICE_COUNT, &player->mix_level);
}

static uint16_t sid_player_write_init_stub(struct sid_player *player, uint8_t subtune)
{
    uint16_t addr = SID_PLAYER_INIT_STUB_ADDR;
    sid_player_mem_write(player, addr++, 0xA2); /* LDX #0 */
    sid_player_mem_write(player, addr++, 0x00);
    sid_player_mem_write(player, addr++, 0xA0); /* LDY #0 */
    sid_player_mem_write(player, addr++, 0x00);
    sid_player_mem_write(player, addr++, 0xA9); /* LDA #subtune */
    sid_player_mem_write(player, addr++, subtune);
    sid_player_mem_write(player, addr++, 0x20); /* JSR init */
    sid_player_mem_write(player, addr++, (uint8_t)(player->metadata.init_address & 0xFFu));
    sid_player_mem_write(player, addr++, (uint8_t)(player->metadata.init_address >> 8));
    sid_player_mem_write(player, addr++, 0x58); /* CLI */
    sid_player_mem_write(player, addr++, 0x60); /* RTS */
    return addr;
}

static uint16_t sid_player_write_play_stub(struct sid_player *player)
{
    uint16_t addr = SID_PLAYER_PLAY_STUB_ADDR;
    uint16_t play_addr = player->metadata.play_address;

    if (player->metadata.type == SID_TUNE_TYPE_RSID) {
        /* When the kernal is loaded ($FFFF reads into $E000-$FFFF), simulate
           a hardware IRQ: push a 3-byte fake frame (PCH, PCL, P) then jump
           through the kernal's own IRQ vector at $FFFE/$FFFF.  The kernal
           entry saves A/X/Y, dispatches to $0314/$0315, and its cleanup path
           ($EA7E: PLA×3 + RTI) correctly unwinds back to our done sentinel
           regardless of how the play routine returns (JMP $EA31, JMP $EA7E,
           or RTI through kernal restore code).
           Without kernal (IRQ vector not in $E000-$FFFF range), fall back to
           the old direct-call path using whatever address init installed at
           $0314/$0315. */
        uint8_t irq_hi = sid_player_mem_read(player, 0xFFFFu);
        bool have_kernal = (irq_hi >= 0xE0u);

        if (have_kernal && play_addr == 0) {
            /* Hardware IRQ frame simulation (13 bytes total):
                 LDA #hi(done) / PHA
                 LDA #lo(done) / PHA
                 LDA #$04      / PHA   ; P_fake: I=1, no BRK
                 JMP ($FFFE)           ; enter kernal IRQ handler
                 RTS                   ; done sentinel
            */
            uint16_t done_addr = (uint16_t)(SID_PLAYER_PLAY_STUB_ADDR + 12u);
            sid_player_mem_write(player, addr++, 0xA9u);
            sid_player_mem_write(player, addr++, (uint8_t)(done_addr >> 8));
            sid_player_mem_write(player, addr++, 0x48u);
            sid_player_mem_write(player, addr++, 0xA9u);
            sid_player_mem_write(player, addr++, (uint8_t)(done_addr & 0xFFu));
            sid_player_mem_write(player, addr++, 0x48u);
            sid_player_mem_write(player, addr++, 0xA9u);
            sid_player_mem_write(player, addr++, 0x04u); /* P_fake */
            sid_player_mem_write(player, addr++, 0x48u);
            sid_player_mem_write(player, addr++, 0x6Cu); /* JMP ($FFFE) */
            sid_player_mem_write(player, addr++, 0xFEu);
            sid_player_mem_write(player, addr++, 0xFFu);
            sid_player_mem_write(player, addr++, 0x60u); /* RTS (done) */
        } else {
            /* No kernal: read play address from $0314/$0315, push a direct
               RTI frame, and jump there. */
            if (play_addr == 0) {
                play_addr = (uint16_t)(sid_player_mem_read(player, 0x0314u) |
                                       ((uint16_t)sid_player_mem_read(player, 0x0315u) << 8));
            }
            if (play_addr == 0) {
                const uint8_t *ram = sid_memory_data(player->memory);
                if (ram) {
                    play_addr = (uint16_t)(ram[0xFFFEu] | ((uint16_t)ram[0xFFFFu] << 8));
                }
            }
            uint16_t done_addr = (uint16_t)(addr + 11u);
            sid_player_mem_write(player, addr++, 0xA9u);
            sid_player_mem_write(player, addr++, (uint8_t)(done_addr >> 8));
            sid_player_mem_write(player, addr++, 0x48u);
            sid_player_mem_write(player, addr++, 0xA9u);
            sid_player_mem_write(player, addr++, (uint8_t)(done_addr & 0xFFu));
            sid_player_mem_write(player, addr++, 0x48u);
            sid_player_mem_write(player, addr++, 0x08u); /* PHP */
            sid_player_mem_write(player, addr++, 0x78u); /* SEI */
            sid_player_mem_write(player, addr++, 0x4Cu);
            sid_player_mem_write(player, addr++, (uint8_t)(play_addr & 0xFFu));
            sid_player_mem_write(player, addr++, (uint8_t)(play_addr >> 8));
            sid_player_mem_write(player, addr++, 0x60u);
        }
    } else {
        sid_player_mem_write(player, addr++, 0x20); /* JSR play */
        sid_player_mem_write(player, addr++, (uint8_t)(play_addr & 0xFFu));
        sid_player_mem_write(player, addr++, (uint8_t)(play_addr >> 8));
        sid_player_mem_write(player, addr++, 0x60); /* RTS */
    }

    return addr;
}

static int sid_player_run_stub(struct sid_player *player,
                               uint16_t start,
                               uint16_t end,
                               uint32_t max_cycles)
{
    struct sid_cpu_state state;
    sid_cpu_get_state(player->cpu, &state);
    state.pc = start;
    state.sp = 0xFD;
    sid_cpu_set_state(player->cpu, &state);

    uint32_t elapsed = 0;

    while (elapsed < max_cycles) {
        uint32_t consumed = sid_execution_step_instruction(player->execution);
        if (consumed == 0) {
            break;
        }
        elapsed += consumed;
        sid_cpu_get_state(player->cpu, &state);
        uint16_t end_minus_one = (uint16_t)(end - 1u);
        if (state.pc == end_minus_one) {
            /* Run the trailing RTS so the stub unwinds cleanly, then park
               the CPU at a JMP-to-itself loop.  Without parking, the CPU
               starts executing random RAM bytes (often BRK, which pushes
               to the stack repeatedly and corrupts music data). */
            sid_execution_step_instruction(player->execution);
            sid_player_mem_write(player, SID_PLAYER_PARK_ADDR, 0x4Cu);
            sid_player_mem_write(player, SID_PLAYER_PARK_ADDR + 1u,
                                 (uint8_t)(SID_PLAYER_PARK_ADDR & 0xFFu));
            sid_player_mem_write(player, SID_PLAYER_PARK_ADDR + 2u,
                                 (uint8_t)(SID_PLAYER_PARK_ADDR >> 8));
            sid_cpu_get_state(player->cpu, &state);
            state.pc = SID_PLAYER_PARK_ADDR;
            sid_cpu_set_state(player->cpu, &state);
            return 0;
        }
        if (state.pc == end) {
            return 0;
        }
    }

    return -1;
}

static int sid_player_call_init(struct sid_player *player, size_t subtune)
{
    uint8_t tune = (uint8_t)subtune;
    player->init_stub_start = SID_PLAYER_INIT_STUB_ADDR;
    player->init_stub_end = sid_player_write_init_stub(player, tune);

    int rc = sid_player_run_stub(player,
                                 player->init_stub_start,
                                 player->init_stub_end,
                                 SID_PLAYER_INIT_MAX_CYCLES);

    if (rc != 0 && player->metadata.type == SID_TUNE_TYPE_RSID) {
        /* RSID init routines often call kernal ROM functions.  Without ROM
           loaded the CPU runs off into uninitialized RAM and never returns
           to the stub.  Recover if the init wrote either the kernal user-IRQ
           vector ($0314/$0315) or the hardware IRQ vector ($FFFE/$FFFF)
           directly — the play routine will be found at whichever is non-zero.
           Read $FFFE/$FFFF from underlying RAM so this works even when kernal
           ROM is mapped over those addresses. */
        uint16_t irq_vec = (uint16_t)(sid_player_mem_read(player, 0x0314u) |
                                      ((uint16_t)sid_player_mem_read(player, 0x0315u) << 8));
        if (irq_vec == 0) {
            const uint8_t *ram = sid_memory_data(player->memory);
            if (ram) {
                irq_vec = (uint16_t)(ram[0xFFFEu] | ((uint16_t)ram[0xFFFFu] << 8));
            }
        }
        if (irq_vec != 0) {
            rc = 0;
        }
    }

    if (rc != 0) {
        return -1;
    }

    player->init_ran = true;
    player->active_subtune = tune;
    player->play_stub_end = sid_player_write_play_stub(player);
    player->play_ready = true;

    /* RSID tunes are always driven by CIA hardware IRQs: the init routine
       configures CIA Timer A and sets either $0314/$0315 (via kernal) or
       $FFFE/$FFFF in base RAM.  The CPU handles those IRQs automatically
       inside sid_execution_step_cycles.  Calling the play stub manually
       here would double every note. */
    player->rsid_via_cia = (player->metadata.type == SID_TUNE_TYPE_RSID);

    return 0;
}

static uint32_t sid_player_call_play(struct sid_player *player)
{
    if (!player->play_ready) {
        return 0;
    }

    player->play_stub_start = SID_PLAYER_PLAY_STUB_ADDR;
    player->play_stub_end = sid_player_write_play_stub(player);

    struct sid_cpu_state before;
    sid_cpu_get_state(player->cpu, &before);

    if (sid_player_run_stub(player,
                            player->play_stub_start,
                            player->play_stub_end,
                            SID_PLAYER_PLAY_MAX_CYCLES) != 0) {
        player->play_ready = false;
        return 0;
    }

    struct sid_cpu_state after;
    sid_cpu_get_state(player->cpu, &after);

    if (after.cycles >= before.cycles) {
        uint32_t consumed = (uint32_t)(after.cycles - before.cycles);
        player->elapsed_cycles += consumed;
        sid_player_record_cycles(player, consumed);
        player->last_frame_cycles = consumed;
        sid_player_refresh_levels(player);
        return consumed;
    }
    sid_player_refresh_levels(player);
    return 0;
}

static void sid_player_run_cycles(struct sid_player *player, uint32_t cycles)
{
    if (!player || !player->execution || cycles == 0) {
        return;
    }

    sid_execution_step_cycles(player->execution, cycles);
    player->play_cycle_accumulator += cycles;
    player->elapsed_cycles += cycles;

    /* RSID tunes are always CIA-driven: init set up the CIA timer and the
       hardware IRQ handler.  sid_execution_step_cycles already triggered
       those IRQs above, so calling the play stub again would double speed.
       PSID tunes have no CIA timer; drive them manually from the header. */
    if (!player->rsid_via_cia) {
        while (player->play_ready && player->play_interval_cycles > 0.0 &&
               player->play_cycle_accumulator >= player->play_interval_cycles) {
            uint32_t consumed = sid_player_call_play(player);
            if (consumed == 0) {
                break;
            }
            player->play_cycle_accumulator -= player->play_interval_cycles;
            if (player->play_cycle_accumulator < 0.0) {
                player->play_cycle_accumulator = 0.0;
            }
            player->play_cycle_accumulator += consumed;
        }
    }

    sid_player_record_cycles(player, cycles);
    sid_player_refresh_levels(player);
}

static char *sid_player_strdup(const char *src)
{
    if (!src) {
        return NULL;
    }
    size_t len = strlen(src) + 1;
    char *copy = malloc(len);
    if (!copy) {
        return NULL;
    }
    memcpy(copy, src, len);
    return copy;
}

static int sid_player_audio_callback(void *user_data, float *output, size_t frames)
{
    struct sid_player *player = user_data;
    if (!player || !output) {
        return 0;
    }

    size_t channels = player->config.channels ? player->config.channels : 1;
    size_t sample_count = frames * channels;
    memset(output, 0, sample_count * sizeof(float));

    if (!player->execution || !player->loaded || player->state != SID_PLAYER_STATE_PLAYING) {
        return (int)frames;
    }

    if (player->cycles_per_sample <= 0.0) {
        return (int)frames;
    }

    double cycles_needed = player->cycles_per_sample * (double)frames;
    player->cycle_accumulator += cycles_needed;
   uint32_t cycles_to_run = (uint32_t)player->cycle_accumulator;
   player->cycle_accumulator -= cycles_to_run;

    sid_player_run_cycles(player, cycles_to_run);

    if (player->sid) {
        sid_sidchip_render(player->sid, output, frames, channels);
    }

    return (int)frames;
}

int sid_player_create(const struct sid_player_config *config, struct sid_player **out_player)
{
    if (!config || !out_player) {
        return -1;
    }

    struct sid_player *player = calloc(1, sizeof(*player));
    if (!player) {
        return -1;
    }

    player->config = *config;
    if (player->config.channels == 0) {
        player->config.channels = 2;
    }
    if (player->config.sample_rate == 0) {
        player->config.sample_rate = 44100;
    }
    if (player->config.buffer_frames == 0) {
        player->config.buffer_frames = 1024;
    }
    if (player->config.clock_mode > SID_PLAYER_CLOCK_FORCE_NTSC) {
        player->config.clock_mode = SID_PLAYER_CLOCK_AUTO;
    }
    player->state = SID_PLAYER_STATE_STOPPED;
    player->current_path = NULL;
    player->current_subtune = 0;
    player->loaded = false;
    player->backend = NULL;
    player->backend_started = false;
    player->memory = NULL;
    player->cpu = NULL;
    player->cia1 = NULL;
    player->cia2 = NULL;
    player->execution = NULL;
    player->sid = NULL;
    player->tune_buffer = NULL;
    player->tune_size = 0;
    player->tune_data_offset = 0;
    player->tune_data_length = 0;
    player->clock_hz = SID_PLAYER_CLOCK_HZ_PAL;
    player->cycles_per_sample = 0.0;
    player->cycle_accumulator = 0.0;
    player->play_interval_cycles = 0.0;
    player->play_cycle_accumulator = 0.0;
    player->play_speed = 1.0;
    player->fast_forward = false;
    player->trace_callback = config->trace_callback;
    player->trace_context = config->trace_context;
    player->trace_close = config->trace_close;
    player->trace_file = NULL;
    player->trace_destination = NULL;
    player->trace_enabled = false;
    player->trace_available = false;
    if (player->trace_callback) {
        player->trace_available = true;
        player->trace_enabled = true;
    } else if (config->trace_context) {
        player->trace_file = (FILE *)config->trace_context;
        player->trace_available = true;
        player->trace_enabled = true;
    }
    player->init_ran = false;
    player->play_ready = false;
    player->is_ntsc = false;
    player->elapsed_cycles = 0;
    player->timing_mode = SID_PLAYER_TIMING_VBLANK;
    player->timing_rate_hz = 0.0;
    player->clock_mode = player->config.clock_mode;
    player->clock_forced = false;
    for (size_t i = 0; i < SID_SID_VOICE_COUNT; ++i) {
        player->voice_levels[i] = 0.0;
    }
    player->mix_level = 0.0;
    player->last_frame_cycles = 0.0;
    player->init_stub_start = SID_PLAYER_INIT_STUB_ADDR;
    player->init_stub_end = SID_PLAYER_INIT_STUB_ADDR;
    player->play_stub_start = SID_PLAYER_PLAY_STUB_ADDR;
    player->play_stub_end = SID_PLAYER_PLAY_STUB_ADDR;
    player->active_subtune = 0;
    player->rsid_via_cia = false;
    player->last_poll_ns = 0;
    player->monitor_cycles_accumulated = 0;
    player->monitor_last_ns = 0;
    player->monitor_cycles_per_second = 0.0;

    if (sid_memory_bus_create(&player->memory) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    sid_player_clear_memory(player);
    sid_player_load_rom_assets(player);

    struct sid_memory_map_config map_config = {
        .bus = player->memory,
        .basic_rom = player->basic_rom,
        .basic_size = player->basic_rom_size,
        .kernal_rom = player->kernal_rom,
        .kernal_size = player->kernal_rom_size,
        .char_rom = player->char_rom,
        .char_size = player->char_rom_size,
    };

    if (sid_memory_map_create(&map_config, &player->memory_map) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    free(player->basic_rom);
    player->basic_rom = NULL;
    player->basic_rom_size = 0;
    free(player->kernal_rom);
    player->kernal_rom = NULL;
    player->kernal_rom_size = 0;
    free(player->char_rom);
    player->char_rom = NULL;
    player->char_rom_size = 0;

    struct sid_cpu_config cpu_config = {
        .memory = player->memory,
        .clock_hz = player->clock_hz,
        .port_interface = sid_memory_map_port_interface(player->memory_map),
    };

    if (sid_cpu_create(&cpu_config, &player->cpu) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    struct sid_cia_config cia_config = {
        .clock_hz = player->clock_hz,
    };

    if (sid_cia_create(&cia_config, &player->cia1) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    if (sid_cia_create(&cia_config, &player->cia2) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    if (sid_cia_attach(player->cia1, player->memory, 0xDC00u) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    if (sid_cia_attach(player->cia2, player->memory, 0xDD00u) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    struct sid_sidchip_config sid_config = {
        .memory = player->memory,
        .clock_hz = player->clock_hz,
        .sample_rate = player->config.sample_rate,
        .model = 0,
        .base_address = 0xD400u,
    };

    if (sid_sidchip_create(&sid_config, &player->sid) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    struct sid_execution_config exec_config = {
        .memory = player->memory,
        .cpu = player->cpu,
        .cia1 = player->cia1,
        .cia2 = player->cia2,
        .sid = player->sid,
        .clock_hz = player->clock_hz,
        .sample_rate = player->config.sample_rate ? player->config.sample_rate : 44100,
        .trace_callback = NULL,
        .trace_context = NULL,
    };

    if (player->trace_enabled) {
        exec_config.trace_callback = sid_player_trace_adapter;
        exec_config.trace_context = player;
    }

    if (sid_execution_create(&exec_config, &player->execution) != 0) {
        sid_player_destroy(player);
        return -1;
    }

    if (player->config.sample_rate > 0) {
        player->cycles_per_sample = (double)player->clock_hz / (double)player->config.sample_rate;
    }

    if (player->config.enable_audio) {
        struct audio_backend_params params = {
            .sample_rate = player->config.sample_rate,
            .channels = player->config.channels,
            .buffer_frames = player->config.buffer_frames,
        };

        if (audio_backend_create_linux(&params, sid_player_audio_callback, player, &player->backend) != 0) {
            sid_player_destroy(player);
            return -1;
        }
    }

    *out_player = player;
    return 0;
}

void sid_player_destroy(struct sid_player *player)
{
    if (!player) {
        return;
    }
    if (player->backend) {
        if (player->backend_started) {
            audio_backend_stop(player->backend);
        }
        audio_backend_destroy(player->backend);
    }
    if (player->execution) {
        sid_execution_destroy(player->execution);
    }
    if (player->cia1) {
        sid_cia_destroy(player->cia1);
    }
    if (player->cia2) {
        sid_cia_destroy(player->cia2);
    }
    if (player->sid) {
        sid_sidchip_destroy(player->sid);
    }
    if (player->cpu) {
        sid_cpu_destroy(player->cpu);
    }
    if (player->memory_map) {
        sid_memory_map_destroy(player->memory_map);
    }
    if (player->memory) {
        sid_memory_bus_destroy(player->memory);
    }
    free(player->basic_rom);
    free(player->kernal_rom);
    free(player->char_rom);
    free(player->current_path);
    free(player->tune_buffer);
    if (player->trace_file && player->trace_close) {
        fclose(player->trace_file);
    }
    free(player->trace_destination);
    free(player);
}

static int sid_player_prepare_loaded_subtune(struct sid_player *player, size_t subtune)
{
    if (!player || !player->tune_buffer || player->tune_data_length == 0) {
        return -1;
    }

    if (player->metadata.songs > 0 && subtune >= player->metadata.songs) {
        return -1;
    }

    sid_player_clear_memory(player);

    if (sid_memory_write_block(player->memory,
                               player->metadata.load_address,
                               player->tune_buffer + player->tune_data_offset,
                               player->tune_data_length) != 0) {
        return -1;
    }

    sid_execution_reset(player->execution);
    if (player->sid) {
        sid_sidchip_reset(player->sid);
    }

    bool use_cia = false;
    double speed_hz = sid_player_subtune_speed_hz(player, subtune, &use_cia);

    /* RSID tunes rely on CIA1 being pre-configured at the VBL rate, exactly
       as the C64 kernal's IOINIT does before any game code runs.  The tune's
       own init routine normally only hooks $0314/$0315 (and possibly $0318)
       without touching CIA1 registers.  Without this, CIA1 never fires and
       the IRQ-driven play routine at $0314 is never called. */
    if (player->metadata.type == SID_TUNE_TYPE_RSID && player->cia1
            && player->clock_hz > 0) {
        double fps = speed_hz > 0.0 ? speed_hz : 50.0;
        uint16_t latch = (uint16_t)((double)player->clock_hz / fps);
        if (latch == 0) { latch = 1; }
        sid_cia_write(player->cia1, 0x04u, (uint8_t)(latch & 0xFFu));
        sid_cia_write(player->cia1, 0x05u, (uint8_t)(latch >> 8));
        sid_cia_write(player->cia1, 0x0Eu, 0x11u); /* CRA: force-load + start, continuous */
        sid_cia_write(player->cia1, 0x0Du, 0x81u); /* ICR: enable Timer A interrupt */
    }
    if (speed_hz <= 0.0) {
        speed_hz = 50.0;
    }

    player->timing_mode = use_cia ? SID_PLAYER_TIMING_CIA : SID_PLAYER_TIMING_VBLANK;
    player->timing_rate_hz = speed_hz;
    player->play_speed = player->fast_forward ? 2.0 : 1.0;
    sid_player_recalculate_interval(player);
    if (player->execution && player->timing_rate_hz > 0.0) {
        sid_execution_set_frame_rate(player->execution, player->timing_rate_hz);
    }
    player->cycle_accumulator = 0.0;
    player->play_cycle_accumulator = 0.0;
    player->init_ran = false;
    player->play_ready = false;
    player->elapsed_cycles = 0;
    player->current_subtune = subtune;
    player->active_subtune = (uint8_t)subtune;
    player->last_poll_ns = 0;
    player->monitor_cycles_accumulated = 0;
    player->monitor_last_ns = 0;
    player->monitor_cycles_per_second = 0.0;
    player->last_frame_cycles = 0.0;
    player->rsid_via_cia = false;
    for (size_t i = 0; i < SID_SID_VOICE_COUNT; ++i) {
        player->voice_levels[i] = 0.0;
    }
    player->mix_level = 0.0;

    if (sid_player_call_init(player, subtune) != 0) {
        return -1;
    }

    player->state = SID_PLAYER_STATE_STOPPED;
    sid_player_refresh_levels(player);
    return 0;
}

int sid_player_load(struct sid_player *player, const char *path, size_t subtune_index)
{
    if (!player || !path) {
        return -1;
    }

    struct sid_tune_metadata metadata;
    if (psid_load_metadata(path, &metadata) != 0) {
        return -1;
    }

    size_t subtune = subtune_index;
    if (metadata.songs == 0) {
        metadata.songs = 1;
    }
    if (subtune >= metadata.songs) {
        subtune = metadata.start_song > 0 ? (metadata.start_song - 1u) : 0u;
        if (subtune >= metadata.songs) {
            subtune = 0;
        }
    }

    bool use_ntsc = (metadata.flags & 0x02u) != 0;
    player->clock_forced = false;
    switch (player->config.clock_mode) {
    case SID_PLAYER_CLOCK_FORCE_PAL:
        use_ntsc = false;
        player->clock_forced = true;
        break;
    case SID_PLAYER_CLOCK_FORCE_NTSC:
        use_ntsc = true;
        player->clock_forced = true;
        break;
    case SID_PLAYER_CLOCK_AUTO:
    default:
        break;
    }
    player->clock_mode = player->config.clock_mode;
    player->is_ntsc = use_ntsc;
    player->clock_hz = use_ntsc ? 1022727u : SID_PLAYER_CLOCK_HZ_PAL;
    if (player->config.sample_rate > 0) {
        player->cycles_per_sample = (double)player->clock_hz / (double)player->config.sample_rate;
    }
    sid_execution_set_clock(player->execution, player->clock_hz);
    sid_sidchip_set_clock(player->sid, player->clock_hz, player->config.sample_rate);

    size_t buffer_size = 0x10000u;
    if (!player->tune_buffer) {
        player->tune_buffer = calloc(buffer_size, sizeof(uint8_t));
        if (!player->tune_buffer) {
            return -1;
        }
        player->tune_size = buffer_size;
    }

    size_t data_size = 0;
    if (psid_load_data(path, player->tune_buffer, player->tune_size, &data_size) != 0) {
        return -1;
    }

    if (data_size == 0) {
        return -1;
    }

    uint16_t load_address = metadata.load_address;
    size_t data_offset = 0;
    if (load_address == 0) {
        if (data_size < 2) {
            return -1;
        }
        load_address = (uint16_t)(player->tune_buffer[0] | (player->tune_buffer[1] << 8));
        data_offset = 2;
    }

    size_t bytes_to_copy = data_size - data_offset;
    if ((size_t)load_address + bytes_to_copy > 0x10000u) {
        return -1;
    }

    metadata.load_address = load_address;
    metadata.data_length = (uint32_t)bytes_to_copy;
    player->metadata = metadata;
    player->tune_data_offset = data_offset;
    player->tune_data_length = bytes_to_copy;

    char *path_copy = sid_player_strdup(path);
    if (!path_copy) {
        return -1;
    }
    free(player->current_path);
    player->current_path = path_copy;

    if (sid_player_prepare_loaded_subtune(player, subtune) != 0) {
        return -1;
    }

    player->loaded = true;
    player->play_ready = true;
    player->state = SID_PLAYER_STATE_STOPPED;
    return 0;
}

int sid_player_play(struct sid_player *player)
{
    if (!player || !player->loaded) {
        return -1;
    }
    if (!player->init_ran) {
        if (sid_player_call_init(player, player->current_subtune) != 0) {
            return -1;
        }
    }

    player->play_ready = true;
    player->cycle_accumulator = 0.0;
    player->play_cycle_accumulator = 0.0;

    if (player->config.enable_audio && player->backend && !player->backend_started) {
        if (audio_backend_start(player->backend) != 0) {
            return -1;
        }
        player->backend_started = true;
    }

    if (!player->config.enable_audio) {
        player->last_poll_ns = sid_player_monotonic_time_ns();
    }

    player->state = SID_PLAYER_STATE_PLAYING;
    sid_player_refresh_levels(player);
    return 0;
}

int sid_player_change_subtune(struct sid_player *player, size_t subtune_index)
{
    if (!player || !player->loaded) {
        return -1;
    }

    size_t total = sid_player_total_subtunes(player);
    if (total == 0) {
        return -1;
    }

    size_t target = subtune_index;
    if (target >= total) {
        target = total - 1;
    }

    if (target == player->current_subtune) {
        return 0;
    }

    enum sid_player_state prev_state = player->state;
    bool was_playing = (prev_state == SID_PLAYER_STATE_PLAYING);
    bool was_paused = (prev_state == SID_PLAYER_STATE_PAUSED);

    player->state = SID_PLAYER_STATE_STOPPED;

    if (sid_player_prepare_loaded_subtune(player, target) != 0) {
        player->state = prev_state;
        return -1;
    }

    player->loaded = true;
    if (was_playing) {
        if (sid_player_play(player) != 0) {
            return -1;
        }
    } else if (was_paused) {
        player->state = SID_PLAYER_STATE_PAUSED;
        player->play_ready = true;
        if (!player->config.enable_audio) {
            player->last_poll_ns = sid_player_monotonic_time_ns();
        }
    }
    return 0;
}

int sid_player_pause(struct sid_player *player, bool pause)
{
    if (!player || !player->loaded) {
        return -1;
    }
    if (pause) {
        player->state = SID_PLAYER_STATE_PAUSED;
        player->last_poll_ns = sid_player_monotonic_time_ns();
    } else {
        if (player->state == SID_PLAYER_STATE_STOPPED) {
            return -1;
        }
        player->state = SID_PLAYER_STATE_PLAYING;
        if (!player->config.enable_audio) {
            player->last_poll_ns = sid_player_monotonic_time_ns();
        }
    }
    return 0;
}

int sid_player_stop(struct sid_player *player)
{
    if (!player || !player->loaded) {
        return -1;
    }
    player->state = SID_PLAYER_STATE_STOPPED;
    player->cycle_accumulator = 0.0;
    player->play_cycle_accumulator = 0.0;
    player->play_ready = false;
    player->last_poll_ns = 0;
    return 0;
}

enum sid_player_state sid_player_state(const struct sid_player *player)
{
    if (!player) {
        return SID_PLAYER_STATE_STOPPED;
    }
    return player->state;
}

const char *sid_player_current_path(const struct sid_player *player)
{
    if (!player || !player->loaded) {
        return NULL;
    }
    return player->current_path;
}

size_t sid_player_current_subtune(const struct sid_player *player)
{
    if (!player || !player->loaded) {
        return 0;
    }
    return player->current_subtune;
}

size_t sid_player_total_subtunes(const struct sid_player *player)
{
    if (!player || !player->loaded) {
        return 0;
    }
    return player->metadata.songs ? player->metadata.songs : 1;
}

bool sid_player_is_ntsc(const struct sid_player *player)
{
    if (!player) {
        return false;
    }
    return player->is_ntsc;
}

double sid_player_clock_hz(const struct sid_player *player)
{
    if (!player) {
        return (double)SID_PLAYER_CLOCK_HZ_PAL;
    }
    return (double)player->clock_hz;
}

double sid_player_elapsed_seconds(const struct sid_player *player)
{
    if (!player || player->clock_hz == 0) {
        return 0.0;
    }
    return (double)player->elapsed_cycles / (double)player->clock_hz;
}

enum sid_player_timing_mode sid_player_timing_mode(const struct sid_player *player)
{
    if (!player) {
        return SID_PLAYER_TIMING_VBLANK;
    }
    return player->timing_mode;
}

double sid_player_timing_rate_hz(const struct sid_player *player)
{
    if (!player) {
        return 0.0;
    }
    return player->timing_rate_hz;
}

bool sid_player_clock_forced(const struct sid_player *player)
{
    if (!player) {
        return false;
    }
    return player->clock_forced;
}

double sid_player_speed(const struct sid_player *player)
{
    if (!player) {
        return 1.0;
    }
    return player->play_speed > 0.0 ? player->play_speed : 1.0;
}

bool sid_player_fast_forwarding(const struct sid_player *player)
{
    if (!player) {
        return false;
    }
    return player->fast_forward;
}

double sid_player_cycles_per_second(const struct sid_player *player)
{
    if (!player) {
        return 0.0;
    }
    return player->monitor_cycles_per_second;
}

double sid_player_cycles_per_frame(const struct sid_player *player)
{
    if (!player) {
        return 0.0;
    }
    return player->last_frame_cycles;
}

const double *sid_player_voice_levels(const struct sid_player *player, size_t *count)
{
    if (!player) {
        if (count) {
            *count = 0;
        }
        return NULL;
    }
    if (count) {
        *count = SID_SID_VOICE_COUNT;
    }
    return player->voice_levels;
}

double sid_player_mix_level(const struct sid_player *player)
{
    if (!player) {
        return 0.0;
    }
    return player->mix_level;
}

int sid_player_set_fast_forward(struct sid_player *player, bool enable)
{
    if (!player) {
        return -1;
    }
    player->fast_forward = enable;
    player->play_speed = enable ? 2.0 : 1.0;
    sid_player_recalculate_interval(player);
    player->cycle_accumulator = 0.0;
    player->play_cycle_accumulator = 0.0;
    if (!player->config.enable_audio) {
        player->last_poll_ns = sid_player_monotonic_time_ns();
    }
    player->monitor_cycles_accumulated = 0;
    player->monitor_last_ns = 0;
    player->monitor_cycles_per_second = 0.0;
    player->last_frame_cycles = 0.0;
    return 0;
}

int sid_player_restart(struct sid_player *player)
{
    if (!player || !player->loaded) {
        return -1;
    }

    enum sid_player_state prev = player->state;
    bool was_playing = (prev == SID_PLAYER_STATE_PLAYING);
    bool was_paused = (prev == SID_PLAYER_STATE_PAUSED);

    player->state = SID_PLAYER_STATE_STOPPED;
    player->cycle_accumulator = 0.0;
    player->play_cycle_accumulator = 0.0;
    player->elapsed_cycles = 0;
    player->init_ran = false;
    player->monitor_cycles_accumulated = 0;
    player->monitor_last_ns = 0;
    player->monitor_cycles_per_second = 0.0;

    if (sid_player_call_init(player, player->current_subtune) != 0) {
        return -1;
    }

    player->play_ready = true;

    if (was_playing) {
        int rc = sid_player_play(player);
        if (rc == 0) {
            sid_player_refresh_levels(player);
        }
        return rc;
    }
    if (was_paused) {
        player->state = SID_PLAYER_STATE_PAUSED;
        if (!player->config.enable_audio) {
            player->last_poll_ns = sid_player_monotonic_time_ns();
        }
        sid_player_refresh_levels(player);
    }
    return 0;
}

void sid_player_poll(struct sid_player *player)
{
    if (!player || player->config.enable_audio) {
        return;
    }

    uint64_t now = sid_player_monotonic_time_ns();
    if (now == 0) {
        return;
    }

    if (player->last_poll_ns == 0) {
        player->last_poll_ns = now;
        return;
    }

    uint64_t delta_ns = now - player->last_poll_ns;
    player->last_poll_ns = now;

    if (player->state != SID_PLAYER_STATE_PLAYING || player->clock_hz == 0) {
        return;
    }

    double delta_seconds = (double)delta_ns / 1000000000.0;
    if (delta_seconds <= 0.0) {
        return;
    }
    if (delta_seconds > 0.1) {
        delta_seconds = 0.1;
    }

    double delta_cycles = (double)player->clock_hz * delta_seconds;
    player->cycle_accumulator += delta_cycles;
    uint32_t cycles_to_run = (uint32_t)player->cycle_accumulator;
    player->cycle_accumulator -= (double)cycles_to_run;

    sid_player_run_cycles(player, cycles_to_run);
}

bool sid_player_trace_supported(const struct sid_player *player)
{
    if (!player) {
        return false;
    }
    return (player->trace_callback != NULL) || (player->trace_file != NULL);
}

bool sid_player_trace_enabled(const struct sid_player *player)
{
    if (!player) {
        return false;
    }
    return player->trace_enabled;
}

const char *sid_player_trace_destination(const struct sid_player *player)
{
    if (!player) {
        return NULL;
    }
    return player->trace_destination;
}

int sid_player_set_trace_enabled(struct sid_player *player, bool enable)
{
    if (!player) {
        return -1;
    }

    bool has_sink = (player->trace_callback != NULL) || (player->trace_file != NULL);
    player->trace_available = has_sink;

    if (!has_sink) {
        player->trace_enabled = false;
        if (player->execution) {
            sid_execution_set_trace(player->execution, NULL, NULL);
        }
        return -1;
    }

    if (player->trace_enabled == enable) {
        return 0;
    }

    player->trace_enabled = enable;
    if (player->execution) {
        sid_execution_set_trace(player->execution,
                                enable ? sid_player_trace_adapter : NULL,
                                enable ? player : NULL);
    }
    return 0;
}

int sid_player_set_trace_file(struct sid_player *player,
                              const char *path,
                              bool append,
                              bool enable)
{
    if (!player || !path || path[0] == '\0') {
        return -1;
    }

    FILE *fp = fopen(path, append ? "a" : "w");
    if (!fp) {
        return -1;
    }

    char *dup = sid_player_strdup(path);
    if (!dup) {
        fclose(fp);
        return -1;
    }

    if (player->trace_file && player->trace_close) {
        fclose(player->trace_file);
    }

    player->trace_file = fp;
    player->trace_close = true;
    free(player->trace_destination);
    player->trace_destination = dup;

    int rc = sid_player_set_trace_enabled(player, enable);
    if (rc != 0) {
        if (player->trace_file && player->trace_close) {
            fclose(player->trace_file);
        }
        player->trace_file = NULL;
        player->trace_close = false;
        free(player->trace_destination);
        player->trace_destination = NULL;
        return rc;
    }
    return 0;
}
