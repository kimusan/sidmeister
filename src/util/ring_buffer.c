#include <stdlib.h>
#include <string.h>

#include "sidmeister/ring_buffer.h"

struct sid_ring_buffer {
    float *data;
    size_t capacity;
    size_t read_pos;
    size_t write_pos;
    size_t count;
};

int sid_ring_buffer_create(size_t capacity, struct sid_ring_buffer **out_buffer)
{
    if (!out_buffer || capacity == 0) {
        return -1;
    }

    struct sid_ring_buffer *buffer = calloc(1, sizeof(*buffer));
    if (!buffer) {
        return -1;
    }

    buffer->data = calloc(capacity, sizeof(float));
    if (!buffer->data) {
        free(buffer);
        return -1;
    }

    buffer->capacity = capacity;
    *out_buffer = buffer;
    return 0;
}

void sid_ring_buffer_destroy(struct sid_ring_buffer *buffer)
{
    if (!buffer) {
        return;
    }
    free(buffer->data);
    free(buffer);
}

size_t sid_ring_buffer_write(struct sid_ring_buffer *buffer, const float *data, size_t samples)
{
    if (!buffer || !data || samples == 0) {
        return 0;
    }

    size_t written = 0;
    while (written < samples && buffer->count < buffer->capacity) {
        buffer->data[buffer->write_pos] = data[written];
        buffer->write_pos = (buffer->write_pos + 1) % buffer->capacity;
        buffer->count++;
        written++;
    }
    return written;
}

size_t sid_ring_buffer_read(struct sid_ring_buffer *buffer, float *data, size_t samples)
{
    if (!buffer || !data || samples == 0) {
        return 0;
    }

    size_t read = 0;
    while (read < samples && buffer->count > 0) {
        data[read] = buffer->data[buffer->read_pos];
        buffer->read_pos = (buffer->read_pos + 1) % buffer->capacity;
        buffer->count--;
        read++;
    }
    return read;
}

size_t sid_ring_buffer_available_read(const struct sid_ring_buffer *buffer)
{
    if (!buffer) {
        return 0;
    }
    return buffer->count;
}

size_t sid_ring_buffer_available_write(const struct sid_ring_buffer *buffer)
{
    if (!buffer) {
        return 0;
    }
    return buffer->capacity - buffer->count;
}

void sid_ring_buffer_clear(struct sid_ring_buffer *buffer)
{
    if (!buffer) {
        return;
    }
    buffer->read_pos = 0;
    buffer->write_pos = 0;
    buffer->count = 0;
    if (buffer->data) {
        memset(buffer->data, 0, buffer->capacity * sizeof(float));
    }
}
