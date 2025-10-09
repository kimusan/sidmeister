#ifndef SIDMEISTER_MEMORY_MAP_H
#define SIDMEISTER_MEMORY_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sid_memory_bus;
struct sid_memory_map;
struct sid_cpu_port_interface;

struct sid_memory_map_config {
    struct sid_memory_bus *bus;
    const uint8_t *basic_rom;
    size_t basic_size;
    const uint8_t *kernal_rom;
    size_t kernal_size;
    const uint8_t *char_rom;
    size_t char_size;
};

int sid_memory_map_create(const struct sid_memory_map_config *config,
                          struct sid_memory_map **out_map);
void sid_memory_map_destroy(struct sid_memory_map *map);

const struct sid_cpu_port_interface *sid_memory_map_port_interface(struct sid_memory_map *map);
void sid_memory_map_set_input(struct sid_memory_map *map, uint8_t value);

#endif /* SIDMEISTER_MEMORY_MAP_H */
