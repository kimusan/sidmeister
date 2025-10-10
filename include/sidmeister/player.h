#ifndef SIDMEISTER_PLAYER_H
#define SIDMEISTER_PLAYER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sidmeister/audio_backend.h"

struct sid_playlist_entry;
struct audio_backend;
struct sid_cpu_state;

struct sid_player;

enum sid_player_state {
    SID_PLAYER_STATE_STOPPED = 0,
    SID_PLAYER_STATE_PLAYING,
    SID_PLAYER_STATE_PAUSED
};

enum sid_player_timing_mode {
    SID_PLAYER_TIMING_VBLANK = 0,
    SID_PLAYER_TIMING_CIA,
};

enum sid_player_clock_mode {
    SID_PLAYER_CLOCK_AUTO = 0,
    SID_PLAYER_CLOCK_FORCE_PAL,
    SID_PLAYER_CLOCK_FORCE_NTSC,
};

struct sid_player_config {
    uint32_t sample_rate;
    uint32_t buffer_frames;
    uint32_t channels;
    bool enable_audio;
    enum sid_player_clock_mode clock_mode;
    void (*trace_callback)(uint16_t pc, uint8_t opcode, const struct sid_cpu_state *state, uint32_t cycles, void *context);
    void *trace_context;
    bool trace_close;
};

int sid_player_create(const struct sid_player_config *config, struct sid_player **out_player);
void sid_player_destroy(struct sid_player *player);

int sid_player_load(struct sid_player *player, const char *path, size_t subtune_index);
int sid_player_change_subtune(struct sid_player *player, size_t subtune_index);
int sid_player_play(struct sid_player *player);
int sid_player_pause(struct sid_player *player, bool pause);
int sid_player_stop(struct sid_player *player);

enum sid_player_state sid_player_state(const struct sid_player *player);
const char *sid_player_current_path(const struct sid_player *player);
size_t sid_player_current_subtune(const struct sid_player *player);
size_t sid_player_total_subtunes(const struct sid_player *player);
bool sid_player_is_ntsc(const struct sid_player *player);
double sid_player_clock_hz(const struct sid_player *player);
double sid_player_elapsed_seconds(const struct sid_player *player);
enum sid_player_timing_mode sid_player_timing_mode(const struct sid_player *player);
double sid_player_timing_rate_hz(const struct sid_player *player);
bool sid_player_clock_forced(const struct sid_player *player);
double sid_player_speed(const struct sid_player *player);
bool sid_player_fast_forwarding(const struct sid_player *player);
double sid_player_cycles_per_second(const struct sid_player *player);
double sid_player_cycles_per_frame(const struct sid_player *player);
const double *sid_player_voice_levels(const struct sid_player *player, size_t *count);
double sid_player_mix_level(const struct sid_player *player);
int sid_player_set_fast_forward(struct sid_player *player, bool enable);
int sid_player_restart(struct sid_player *player);
void sid_player_poll(struct sid_player *player);
bool sid_player_trace_supported(const struct sid_player *player);
bool sid_player_trace_enabled(const struct sid_player *player);
const char *sid_player_trace_destination(const struct sid_player *player);
int sid_player_set_trace_enabled(struct sid_player *player, bool enable);
int sid_player_set_trace_file(struct sid_player *player, const char *path, bool append, bool enable);

#endif /* SIDMEISTER_PLAYER_H */
