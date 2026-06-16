#define _POSIX_C_SOURCE 199309L

#include <alsa/asoundlib.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sidmeister/audio_backend.h"
#include "sidmeister/threading.h"

struct linux_audio_impl {
    snd_pcm_t *pcm;
    struct sid_thread *thread;
    float *buffer;
    size_t frames_per_chunk;
    uint32_t channels;
    atomic_bool running;
};

static void linux_audio_impl_free(struct linux_audio_impl *impl)
{
    if (!impl) {
        return;
    }

    if (impl->thread) {
        sid_thread_join(impl->thread);
        sid_thread_destroy(impl->thread);
        impl->thread = NULL;
    }

    if (impl->pcm) {
        snd_pcm_close(impl->pcm);
        impl->pcm = NULL;
    }

    free(impl->buffer);
    free(impl);
}

static int linux_write_frames(struct linux_audio_impl *impl, const float *data, size_t frames)
{
    size_t remaining = frames;
    const float *cursor = data;

    while (remaining > 0) {
        snd_pcm_sframes_t written = snd_pcm_writei(impl->pcm, cursor, remaining);
        if (written < 0) {
            if (written == -EPIPE) {
                snd_pcm_prepare(impl->pcm);
                continue;
            } else if (written == -ESTRPIPE) {
                int err;
                while ((err = snd_pcm_resume(impl->pcm)) == -EAGAIN) {
                    /* Spin until the device is ready again. */
                }
                if (err < 0) {
                    snd_pcm_prepare(impl->pcm);
                }
                continue;
            } else {
                if (atomic_load(&impl->running)) {
                    fprintf(stderr, "ALSA: write error: %s\n", snd_strerror((int)written));
                }
                return -1;
            }
        }

        remaining -= (size_t)written;
        cursor += written * impl->channels;
    }

    return 0;
}

static void *linux_audio_thread(void *user_data)
{
    struct audio_backend *backend = user_data;
    struct linux_audio_impl *impl = backend ? backend->impl : NULL;
    if (!backend || !impl) {
        return NULL;
    }

    const size_t frames = impl->frames_per_chunk;
    const size_t sample_count = frames * impl->channels;

    while (atomic_load(&impl->running)) {
        memset(impl->buffer, 0, sample_count * sizeof(float));

        int generated = 0;
        if (backend->callback) {
            generated = backend->callback(backend->user_data, impl->buffer, frames);
        }

        if (generated < 0) {
            /* Callback signaled an error; stop playback. */
            atomic_store(&impl->running, false);
            break;
        }

        if (generated == 0) {
            /* No samples returned; output silence for this slice. */
            generated = (int)frames;
        }

        if (generated > (int)frames) {
            generated = (int)frames;
        }

        if (linux_write_frames(impl, impl->buffer, (size_t)generated) != 0) {
            atomic_store(&impl->running, false);
            break;
        }
    }

    return NULL;
}

static int linux_backend_start(struct audio_backend *backend)
{
    if (!backend || !backend->impl) {
        return -1;
    }

    struct linux_audio_impl *impl = backend->impl;
    if (atomic_load(&impl->running)) {
        return 0;
    }

    if (snd_pcm_prepare(impl->pcm) < 0) {
        fprintf(stderr, "ALSA: failed to prepare PCM device\n");
        return -1;
    }

    atomic_store(&impl->running, true);

    if (sid_thread_create(&impl->thread, linux_audio_thread, backend) != 0) {
        atomic_store(&impl->running, false);
        fprintf(stderr, "ALSA: failed to create audio thread\n");
        return -1;
    }

    return 0;
}

static int linux_backend_stop(struct audio_backend *backend)
{
    if (!backend || !backend->impl) {
        return -1;
    }

    struct linux_audio_impl *impl = backend->impl;
    if (!atomic_load(&impl->running)) {
        return 0;
    }

    atomic_store(&impl->running, false);

    snd_pcm_drop(impl->pcm);

    if (impl->thread) {
        sid_thread_join(impl->thread);
        sid_thread_destroy(impl->thread);
        impl->thread = NULL;
    }

    snd_pcm_prepare(impl->pcm);

    return 0;
}

static void linux_backend_destroy(struct audio_backend *backend)
{
    if (!backend) {
        return;
    }

    struct linux_audio_impl *impl = backend->impl;
    if (!impl) {
        return;
    }

    atomic_store(&impl->running, false);
    snd_pcm_drop(impl->pcm);

    linux_audio_impl_free(impl);
    backend->impl = NULL;
}

int audio_backend_create_linux(const struct audio_backend_params *params,
                               audio_backend_callback callback,
                               void *user_data,
                               struct audio_backend **out_backend)
{
    if (!params || !out_backend || params->channels == 0 || params->sample_rate == 0) {
        return -1;
    }

    struct audio_backend *backend = calloc(1, sizeof(*backend));
    if (!backend) {
        return -1;
    }

    struct linux_audio_impl *impl = calloc(1, sizeof(*impl));
    if (!impl) {
        free(backend);
        return -1;
    }

    size_t frames_per_chunk = params->buffer_frames;
    if (frames_per_chunk == 0) {
        frames_per_chunk = 1024;
    }

    impl->frames_per_chunk = frames_per_chunk;
    impl->channels = params->channels;
    impl->buffer = calloc(frames_per_chunk * params->channels, sizeof(float));
    if (!impl->buffer) {
        free(impl);
        free(backend);
        return -1;
    }

    const char *device = "default";
    int err = snd_pcm_open(&impl->pcm, device, SND_PCM_STREAM_PLAYBACK, 0);
    if (err < 0) {
        fprintf(stderr, "ALSA: unable to open device '%s': %s\n", device, snd_strerror(err));
        linux_audio_impl_free(impl);
        free(backend);
        return -1;
    }

    err = snd_pcm_set_params(impl->pcm,
                             SND_PCM_FORMAT_FLOAT_LE,
                             SND_PCM_ACCESS_RW_INTERLEAVED,
                             params->channels,
                             params->sample_rate,
                             1,
                             500000); /* 0.5s latency */
    if (err < 0) {
        fprintf(stderr, "ALSA: unable to configure device: %s\n", snd_strerror(err));
        linux_audio_impl_free(impl);
        free(backend);
        return -1;
    }

    atomic_init(&impl->running, false);

    backend->params = *params;
    backend->callback = callback;
    backend->user_data = user_data;
    backend->ops.start = linux_backend_start;
    backend->ops.stop = linux_backend_stop;
    backend->ops.destroy = linux_backend_destroy;
    backend->impl = impl;

    *out_backend = backend;
    return 0;
}
