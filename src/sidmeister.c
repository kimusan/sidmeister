#define _POSIX_C_SOURCE 199309L

#include <math.h>
#include <locale.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>

#include "sidmeister/audio_backend.h"
#include "sidmeister/player.h"
#include "sidmeister/playlist.h"
#include "sidmeister/tui.h"

#ifndef SIDMEISTER_TEST_DURATION_SECONDS
#define SIDMEISTER_TEST_DURATION_SECONDS 3
#endif

struct test_tone_state {
    float phase;
    float increment;
    uint32_t channels;
};

static int test_tone_callback(void *user_data, float *output, size_t frames)
{
    struct test_tone_state *state = user_data;
    if (!state || !output) {
        return -1;
    }

    const float two_pi = 6.28318530717958647692f;

    for (size_t frame = 0; frame < frames; ++frame) {
        float sample = sinf(state->phase);
        state->phase += state->increment;
        if (state->phase >= two_pi) {
            state->phase -= two_pi;
        }

        for (uint32_t channel = 0; channel < state->channels; ++channel) {
            output[frame * state->channels + channel] = sample;
        }
    }

    return (int)frames;
}

static int run_test_tone(void)
{
    const uint32_t sample_rate = 44100;
    const uint32_t channels = 2;
    const float frequency = 440.0f;

    const char *skip_audio = getenv("SIDMEISTER_SKIP_AUDIO");
    if (skip_audio && skip_audio[0] != '\0') {
        puts("SIDMEISTER_SKIP_AUDIO is set; skipping ALSA initialization.");
        return 0;
    }

    struct test_tone_state state = {
        .phase = 0.0f,
        .increment = (2.0f * 3.14159265358979323846f * frequency) / (float)sample_rate,
        .channels = channels,
    };

    struct audio_backend_params params = {
        .sample_rate = sample_rate,
        .channels = channels,
        .buffer_frames = 1024,
    };

    struct audio_backend *backend = NULL;
    if (audio_backend_create_linux(&params, test_tone_callback, &state, &backend) != 0) {
        fprintf(stderr, "Failed to initialize ALSA backend. Ensure ALSA is available.\n");
        return 1;
    }

    if (audio_backend_start(backend) != 0) {
        fprintf(stderr, "Failed to start audio backend.\n");
        audio_backend_destroy(backend);
        return 1;
    }

    fprintf(stdout, "Playing test tone (%.1f Hz) for %d seconds...\n",
            frequency, SIDMEISTER_TEST_DURATION_SECONDS);

    struct timespec request = {
        .tv_sec = SIDMEISTER_TEST_DURATION_SECONDS,
        .tv_nsec = 0,
    };
    nanosleep(&request, NULL);

    audio_backend_stop(backend);
    audio_backend_destroy(backend);
    return 0;
}

static void print_usage(const char *program)
{
    fprintf(stderr, "Usage: %s [--music <dir>] [--pal|--ntsc] [--test-tone] [--help]\n", program);
    fprintf(stderr, "  --music <dir>    Set directory to scan for SID files (default: ./music)\n");
    fprintf(stderr, "  --pal            Force PAL clock speed (50 Hz) regardless of SID header\n");
    fprintf(stderr, "  --ntsc           Force NTSC clock speed (60 Hz) regardless of SID header\n");
    fprintf(stderr, "  --trace-log <f>  Prepare CPU trace log file (toggle with 'T' in the TUI)\n");
    fprintf(stderr, "  --trace-enable   Start with CPU tracing enabled (defaults to ./sid_trace.log)\n");
    fprintf(stderr, "  --trace-append   Append to the trace log instead of truncating\n");
    fprintf(stderr, "  --test-tone      Play a short ALSA test tone and exit\n");
    fprintf(stderr, "  --help           Show this help message\n");
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");

    bool run_tone = false;
    const char *music_dir = "./music";
    enum sid_player_clock_mode forced_clock = SID_PLAYER_CLOCK_AUTO;
    const char *trace_log_path = NULL;
    bool trace_start_enabled = false;
    bool trace_append = false;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--test-tone") == 0) {
            run_tone = true;
        } else if (strcmp(arg, "--music") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--music requires a directory argument.\n");
                print_usage(argv[0]);
                return 1;
            }
            music_dir = argv[++i];
        } else if (strcmp(arg, "--pal") == 0) {
            if (forced_clock == SID_PLAYER_CLOCK_FORCE_NTSC) {
                fprintf(stderr, "Cannot specify both --pal and --ntsc.\n");
                return 1;
            }
            forced_clock = SID_PLAYER_CLOCK_FORCE_PAL;
        } else if (strcmp(arg, "--ntsc") == 0) {
            if (forced_clock == SID_PLAYER_CLOCK_FORCE_PAL) {
                fprintf(stderr, "Cannot specify both --pal and --ntsc.\n");
                return 1;
            }
            forced_clock = SID_PLAYER_CLOCK_FORCE_NTSC;
        } else if (strcmp(arg, "--trace-log") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--trace-log requires a file path argument.\n");
                print_usage(argv[0]);
                return 1;
            }
            trace_log_path = argv[++i];
        } else if (strcmp(arg, "--trace-enable") == 0) {
            trace_start_enabled = true;
        } else if (strcmp(arg, "--trace-append") == 0) {
            trace_append = true;
        } else if (strcmp(arg, "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", arg);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (run_tone) {
        return run_test_tone();
    }

    struct sid_playlist *playlist = NULL;
    if (sid_playlist_create(music_dir, &playlist) != 0) {
        fprintf(stderr, "Failed to build playlist from '%s'.\n", music_dir);
        return 1;
    }

    bool audio_enabled = true;
    const char *skip_audio_env = getenv("SIDMEISTER_SKIP_AUDIO");
    if (skip_audio_env && skip_audio_env[0] != '\0') {
        audio_enabled = false;
    }

    struct sid_player_config player_config = {
        .sample_rate = 44100,
        .buffer_frames = 1024,
        .channels = 2,
        .enable_audio = audio_enabled,
        .clock_mode = forced_clock,
    };

    struct sid_player *player = NULL;
    if (sid_player_create(&player_config, &player) != 0) {
        fprintf(stderr, "Failed to create SID player controller.\n");
        sid_playlist_destroy(playlist);
        return 1;
    }

    const char *resolved_trace_path = trace_log_path;
    if (trace_start_enabled && !resolved_trace_path) {
        resolved_trace_path = "./sid_trace.log";
    }
    if (resolved_trace_path) {
        if (sid_player_set_trace_file(player, resolved_trace_path, trace_append, trace_start_enabled) != 0) {
            fprintf(stderr, "Failed to prepare trace log at '%s'.\n", resolved_trace_path);
        } else {
            const char *dest = sid_player_trace_destination(player);
            fprintf(stdout,
                    "Trace log ready at %s (%s, %s mode). Press 'T' in the TUI to toggle.\n",
                    dest ? dest : resolved_trace_path,
                    trace_start_enabled ? "enabled" : "disabled",
                    trace_append ? "append" : "overwrite");
        }
    }

    struct sid_tui_config tui_config = {
        .playlist = playlist,
        .player = player,
    };

    struct sid_tui *tui = NULL;
    if (sid_tui_create(&tui_config, &tui) != 0) {
        fprintf(stderr, "Failed to initialise the SidMeister TUI.\n");
        sid_player_destroy(player);
        sid_playlist_destroy(playlist);
        return 1;
    }

    int result = sid_tui_run(tui);

    sid_tui_destroy(tui);
    sid_player_destroy(player);
    sid_playlist_destroy(playlist);

    return result;
}
