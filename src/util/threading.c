#include <pthread.h>
#include <stdlib.h>

#include "sidmeister/threading.h"

struct sid_thread {
    pthread_t handle;
};

struct sid_mutex {
    pthread_mutex_t mutex;
};

struct sid_condition {
    pthread_cond_t cond;
};

int sid_thread_create(struct sid_thread **out_thread, sid_thread_entry entry, void *user_data)
{
    if (!out_thread || !entry) {
        return -1;
    }

    struct sid_thread *thread = calloc(1, sizeof(*thread));
    if (!thread) {
        return -1;
    }

    if (pthread_create(&thread->handle, NULL, entry, user_data) != 0) {
        free(thread);
        return -1;
    }

    *out_thread = thread;
    return 0;
}

void sid_thread_join(struct sid_thread *thread)
{
    if (!thread) {
        return;
    }
    pthread_join(thread->handle, NULL);
}

void sid_thread_destroy(struct sid_thread *thread)
{
    if (!thread) {
        return;
    }
    free(thread);
}

int sid_mutex_create(struct sid_mutex **out_mutex)
{
    if (!out_mutex) {
        return -1;
    }

    struct sid_mutex *mutex = calloc(1, sizeof(*mutex));
    if (!mutex) {
        return -1;
    }

    if (pthread_mutex_init(&mutex->mutex, NULL) != 0) {
        free(mutex);
        return -1;
    }

    *out_mutex = mutex;
    return 0;
}

void sid_mutex_destroy(struct sid_mutex *mutex)
{
    if (!mutex) {
        return;
    }
    pthread_mutex_destroy(&mutex->mutex);
    free(mutex);
}

void sid_mutex_lock(struct sid_mutex *mutex)
{
    if (!mutex) {
        return;
    }
    pthread_mutex_lock(&mutex->mutex);
}

void sid_mutex_unlock(struct sid_mutex *mutex)
{
    if (!mutex) {
        return;
    }
    pthread_mutex_unlock(&mutex->mutex);
}

int sid_condition_create(struct sid_condition **out_cond)
{
    if (!out_cond) {
        return -1;
    }

    struct sid_condition *cond = calloc(1, sizeof(*cond));
    if (!cond) {
        return -1;
    }

    if (pthread_cond_init(&cond->cond, NULL) != 0) {
        free(cond);
        return -1;
    }

    *out_cond = cond;
    return 0;
}

void sid_condition_destroy(struct sid_condition *cond)
{
    if (!cond) {
        return;
    }
    pthread_cond_destroy(&cond->cond);
    free(cond);
}

void sid_condition_wait(struct sid_condition *cond, struct sid_mutex *mutex)
{
    if (!cond || !mutex) {
        return;
    }
    pthread_cond_wait(&cond->cond, &mutex->mutex);
}

void sid_condition_signal(struct sid_condition *cond)
{
    if (!cond) {
        return;
    }
    pthread_cond_signal(&cond->cond);
}

void sid_condition_broadcast(struct sid_condition *cond)
{
    if (!cond) {
        return;
    }
    pthread_cond_broadcast(&cond->cond);
}
