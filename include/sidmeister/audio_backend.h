#ifndef SIDMEISTER_AUDIO_BACKEND_H
#define SIDMEISTER_AUDIO_BACKEND_H

#include <stddef.h>
#include <stdint.h>

struct audio_backend_params {
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t buffer_frames;
};

struct audio_backend;

typedef int (*audio_backend_callback)(void *user_data, float *output, size_t frames);

typedef int (*audio_backend_start_fn)(struct audio_backend *);
typedef int (*audio_backend_stop_fn)(struct audio_backend *);
typedef void (*audio_backend_destroy_fn)(struct audio_backend *);

struct audio_backend_ops {
    audio_backend_start_fn start;
    audio_backend_stop_fn stop;
    audio_backend_destroy_fn destroy;
};

struct audio_backend {
    struct audio_backend_params params;
    audio_backend_callback callback;
    void *user_data;
    struct audio_backend_ops ops;
    void *impl; /* backend-specific context */
};

int audio_backend_create_linux(const struct audio_backend_params *params,
                               audio_backend_callback callback,
                               void *user_data,
                               struct audio_backend **out_backend);

void audio_backend_destroy(struct audio_backend *backend);
int audio_backend_start(struct audio_backend *backend);
int audio_backend_stop(struct audio_backend *backend);

#endif /* SIDMEISTER_AUDIO_BACKEND_H */
