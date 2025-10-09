#include <stdlib.h>

#include <stdlib.h>

#include "sidmeister/audio_backend.h"

#include "sidmeister/audio_backend.h"

void audio_backend_destroy(struct audio_backend *backend)
{
    if (!backend) {
        return;
    }
    if (backend->ops.destroy) {
        backend->ops.destroy(backend);
    }
    free(backend);
}

int audio_backend_start(struct audio_backend *backend)
{
    if (!backend || !backend->ops.start) {
        return -1;
    }
    return backend->ops.start(backend);
}

int audio_backend_stop(struct audio_backend *backend)
{
    if (!backend || !backend->ops.stop) {
        return -1;
    }
    return backend->ops.stop(backend);
}
