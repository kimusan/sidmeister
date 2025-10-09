#ifndef SIDMEISTER_MEMORY_H
#define SIDMEISTER_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sid_memory_bus;

typedef uint8_t (*sid_memory_read_fn)(void *context, uint16_t address);
typedef void (*sid_memory_write_fn)(void *context, uint16_t address, uint8_t value);

struct sid_memory_callbacks {
    sid_memory_read_fn read;
    sid_memory_write_fn write;
    void *context;
};

int sid_memory_bus_create(struct sid_memory_bus **out_bus);
void sid_memory_bus_destroy(struct sid_memory_bus *bus);

uint8_t *sid_memory_data(struct sid_memory_bus *bus);
size_t sid_memory_size(const struct sid_memory_bus *bus);

int sid_memory_map_data(struct sid_memory_bus *bus, uint16_t start, uint16_t end,
                        uint8_t *data, size_t size, bool writable);
int sid_memory_map_rom(struct sid_memory_bus *bus, uint16_t start, uint16_t end,
                       const uint8_t *data, size_t size);
int sid_memory_map_callbacks(struct sid_memory_bus *bus, uint16_t start, uint16_t end,
                             const struct sid_memory_callbacks *callbacks);
int sid_memory_unmap(struct sid_memory_bus *bus, uint16_t start, uint16_t end);

int sid_memory_write_block(struct sid_memory_bus *bus, uint16_t start, const uint8_t *data, size_t size);

uint8_t sid_memory_read(struct sid_memory_bus *bus, uint16_t address);
void sid_memory_write(struct sid_memory_bus *bus, uint16_t address, uint8_t value);

#endif /* SIDMEISTER_MEMORY_H */
