#ifndef SIDMEISTER_RING_BUFFER_H
#define SIDMEISTER_RING_BUFFER_H

#include <stddef.h>

struct sid_ring_buffer;

int sid_ring_buffer_create(size_t capacity, struct sid_ring_buffer **out_buffer);
void sid_ring_buffer_destroy(struct sid_ring_buffer *buffer);

size_t sid_ring_buffer_write(struct sid_ring_buffer *buffer, const float *data, size_t samples);
size_t sid_ring_buffer_read(struct sid_ring_buffer *buffer, float *data, size_t samples);
size_t sid_ring_buffer_available_read(const struct sid_ring_buffer *buffer);
size_t sid_ring_buffer_available_write(const struct sid_ring_buffer *buffer);

void sid_ring_buffer_clear(struct sid_ring_buffer *buffer);

#endif /* SIDMEISTER_RING_BUFFER_H */
