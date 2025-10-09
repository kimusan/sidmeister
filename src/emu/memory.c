#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "sidmeister/memory.h"

#define SID_MEMORY_TOTAL_SIZE 0x10000
#define SID_MEMORY_MAX_REGIONS 64

enum sid_memory_region_type {
    SID_MEMORY_REGION_DATA = 0,
    SID_MEMORY_REGION_CALLBACK = 1
};

struct sid_memory_region {
    uint16_t start;
    uint16_t end;
    enum sid_memory_region_type type;
    bool writable;
    bool owns_data;
    uint8_t *data;
    size_t length;
    struct sid_memory_callbacks callbacks;
};

struct sid_memory_bus {
    uint8_t *base;
    size_t size;
    struct sid_memory_region regions[SID_MEMORY_MAX_REGIONS];
    size_t region_count;
};

static int sid_memory_add_region(struct sid_memory_bus *bus,
                                 uint16_t start,
                                 uint16_t end,
                                 enum sid_memory_region_type type,
                                 uint8_t *data,
                                 size_t length,
                                 bool writable,
                                 bool owns_data,
                                 const struct sid_memory_callbacks *callbacks)
{
    if (!bus || start > end) {
        return -1;
    }
    if (bus->region_count >= SID_MEMORY_MAX_REGIONS) {
        return -1;
    }

    uint32_t span = (uint32_t)end - (uint32_t)start + 1u;
    if (length < span) {
        return -1;
    }

    struct sid_memory_region region;
    region.start = start;
    region.end = end;
    region.type = type;
    region.writable = writable;
    region.owns_data = owns_data;
    region.data = data;
    region.length = length;
    if (callbacks) {
        region.callbacks = *callbacks;
    } else {
        memset(&region.callbacks, 0, sizeof(region.callbacks));
    }

    bus->regions[bus->region_count++] = region;
    return 0;
}

int sid_memory_bus_create(struct sid_memory_bus **out_bus)
{
    if (!out_bus) {
        return -1;
    }

    struct sid_memory_bus *bus = calloc(1, sizeof(*bus));
    if (!bus) {
        return -1;
    }

    bus->size = SID_MEMORY_TOTAL_SIZE;
    bus->base = calloc(1, bus->size);
    if (!bus->base) {
        free(bus);
        return -1;
    }

    /* Base RAM region covering the entire address space. */
    if (sid_memory_add_region(bus,
                              0x0000,
                              0xFFFF,
                              SID_MEMORY_REGION_DATA,
                              bus->base,
                              bus->size,
                              true,
                              false,
                              NULL) != 0) {
        sid_memory_bus_destroy(bus);
        return -1;
    }

    *out_bus = bus;
    return 0;
}

void sid_memory_bus_destroy(struct sid_memory_bus *bus)
{
    if (!bus) {
        return;
    }

    for (size_t i = 0; i < bus->region_count; ++i) {
        struct sid_memory_region *region = &bus->regions[i];
        if (region->type == SID_MEMORY_REGION_DATA && region->owns_data) {
            free(region->data);
        }
    }

    free(bus->base);
    free(bus);
}

uint8_t *sid_memory_data(struct sid_memory_bus *bus)
{
    if (!bus) {
        return NULL;
    }
    return bus->base;
}

size_t sid_memory_size(const struct sid_memory_bus *bus)
{
    if (!bus) {
        return 0;
    }
    return bus->size;
}

int sid_memory_map_data(struct sid_memory_bus *bus, uint16_t start, uint16_t end,
                        uint8_t *data, size_t size, bool writable)
{
    if (!bus || !data) {
        return -1;
    }

    return sid_memory_add_region(bus,
                                 start,
                                 end,
                                 SID_MEMORY_REGION_DATA,
                                 data,
                                 size,
                                 writable,
                                 false,
                                 NULL);
}

int sid_memory_map_rom(struct sid_memory_bus *bus, uint16_t start, uint16_t end,
                       const uint8_t *data, size_t size)
{
    if (!bus) {
        return -1;
    }

    uint32_t span = (uint32_t)end - (uint32_t)start + 1u;
    if (size < span) {
        return -1;
    }

    uint8_t *copy = malloc(span);
    if (!copy) {
        return -1;
    }
    memcpy(copy, data, span);

    if (sid_memory_add_region(bus,
                              start,
                              end,
                              SID_MEMORY_REGION_DATA,
                              copy,
                              span,
                              false,
                              true,
                              NULL) != 0) {
        free(copy);
        return -1;
    }

    return 0;
}

int sid_memory_map_callbacks(struct sid_memory_bus *bus, uint16_t start, uint16_t end,
                             const struct sid_memory_callbacks *callbacks)
{
    if (!bus || !callbacks) {
        return -1;
    }

    return sid_memory_add_region(bus,
                                 start,
                                 end,
                                 SID_MEMORY_REGION_CALLBACK,
                                 NULL,
                                 (size_t)(end - start + 1),
                                 true,
                                 false,
                                 callbacks);
}

int sid_memory_unmap(struct sid_memory_bus *bus, uint16_t start, uint16_t end)
{
    if (!bus || start > end) {
        return -1;
    }

    /* Preserve base region at index 0. */
    for (size_t i = 1; i < bus->region_count; ) {
        struct sid_memory_region *region = &bus->regions[i];
        if (region->start == start && region->end == end) {
            if (region->type == SID_MEMORY_REGION_DATA && region->owns_data) {
                free(region->data);
            }

            /* Shift remaining regions left. */
            for (size_t j = i + 1; j < bus->region_count; ++j) {
                bus->regions[j - 1] = bus->regions[j];
            }
            bus->region_count--;
        } else {
            ++i;
        }
    }

    return 0;
}

int sid_memory_write_block(struct sid_memory_bus *bus, uint16_t start, const uint8_t *data, size_t size)
{
    if (!bus || !data) {
        return -1;
    }

    uint32_t end = (uint32_t)start + (uint32_t)size;
    if (end > bus->size) {
        return -1;
    }

    memcpy(bus->base + start, data, size);
    return 0;
}

static struct sid_memory_region *sid_memory_find_region(struct sid_memory_bus *bus, uint16_t address)
{
    if (!bus) {
        return NULL;
    }

    for (ssize_t i = (ssize_t)bus->region_count - 1; i >= 0; --i) {
        struct sid_memory_region *region = &bus->regions[i];
        if (address >= region->start && address <= region->end) {
            return region;
        }
    }

    return NULL;
}

uint8_t sid_memory_read(struct sid_memory_bus *bus, uint16_t address)
{
    struct sid_memory_region *region = sid_memory_find_region(bus, address);
    if (!region) {
        return 0xFF;
    }

    switch (region->type) {
    case SID_MEMORY_REGION_DATA: {
        size_t offset = (size_t)(address - region->start);
        if (offset >= region->length) {
            return 0xFF;
        }
        return region->data[offset];
    }
    case SID_MEMORY_REGION_CALLBACK:
        if (region->callbacks.read) {
            return region->callbacks.read(region->callbacks.context, address);
        }
        return 0xFF;
    default:
        return 0xFF;
    }
}

void sid_memory_write(struct sid_memory_bus *bus, uint16_t address, uint8_t value)
{
    if (!bus) {
        return;
    }

    for (ssize_t i = (ssize_t)bus->region_count - 1; i >= 0; --i) {
        struct sid_memory_region *region = &bus->regions[i];
        if (address < region->start || address > region->end) {
            continue;
        }

        if (region->type == SID_MEMORY_REGION_CALLBACK) {
            if (region->callbacks.write) {
                region->callbacks.write(region->callbacks.context, address, value);
            }
            return;
        }

        if (region->type == SID_MEMORY_REGION_DATA) {
            if (!region->writable) {
                /* Continue searching for lower-priority region (e.g., underlying RAM). */
                continue;
            }

            size_t offset = (size_t)(address - region->start);
            if (offset < region->length) {
                region->data[offset] = value;
            }
            return;
        }
    }
}
