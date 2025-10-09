#include <stdlib.h>
#include <string.h>

#include "sidmeister/cpu_6510.h"
#include "sidmeister/memory.h"
#include "sidmeister/memory_map.h"

#define SID_COLOR_RAM_START 0xD800u
#define SID_COLOR_RAM_END   0xDBFFu
#define SID_COLOR_RAM_SIZE  (SID_COLOR_RAM_END - SID_COLOR_RAM_START + 1u)

struct sid_memory_map {
    struct sid_memory_bus *bus;
    uint8_t *basic_rom;
    size_t basic_size;
    bool basic_mapped;

    uint8_t *kernal_rom;
    size_t kernal_size;
    bool kernal_mapped;

    uint8_t *char_rom;
    size_t char_size;
    bool char_mapped;

    uint8_t port_data;
    uint8_t port_ddr;
    uint8_t port_input;

    struct sid_cpu_port_interface port_if;
    uint8_t color_ram[SID_COLOR_RAM_SIZE];
    uint8_t color_open_bus;
    bool color_mapped;
};

static uint8_t sid_memory_map_color_read(void *context, uint16_t address);
static void sid_memory_map_color_write(void *context, uint16_t address, uint8_t value);
static void sid_memory_map_refresh_color(struct sid_memory_map *map);

static uint8_t sid_memory_map_effective_bit(uint8_t data, uint8_t ddr, uint8_t input, uint8_t mask)
{
    if ((ddr & mask) == 0) {
        return (input & mask) ? 1u : 0u;
    }
    return (data & mask) ? 1u : 0u;
}

static void sid_memory_map_apply(struct sid_memory_map *map)
{
    const uint8_t mask_loram = 0x01u;
    const uint8_t mask_hiram = 0x02u;
    const uint8_t mask_charen = 0x04u;

    uint8_t input = map->port_input | (uint8_t)~map->port_ddr;
    uint8_t loram = sid_memory_map_effective_bit(map->port_data, map->port_ddr, input, mask_loram);
    uint8_t hiram = sid_memory_map_effective_bit(map->port_data, map->port_ddr, input, mask_hiram);
    uint8_t charen = sid_memory_map_effective_bit(map->port_data, map->port_ddr, input, mask_charen);

    bool basic_enable = (map->basic_rom != NULL) && (loram != 0) && (hiram != 0);
    bool kernal_enable = (map->kernal_rom != NULL) && (hiram != 0);
    bool char_enable = (map->char_rom != NULL) && (hiram != 0) && (charen == 0);

    if (basic_enable && !map->basic_mapped) {
        sid_memory_map_rom(map->bus, 0xA000u, 0xBFFFu, map->basic_rom, map->basic_size);
        map->basic_mapped = true;
    } else if (!basic_enable && map->basic_mapped) {
        sid_memory_unmap(map->bus, 0xA000u, 0xBFFFu);
        map->basic_mapped = false;
    }

    if (kernal_enable && !map->kernal_mapped) {
        sid_memory_map_rom(map->bus, 0xE000u, 0xFFFFu, map->kernal_rom, map->kernal_size);
        map->kernal_mapped = true;
    } else if (!kernal_enable && map->kernal_mapped) {
        sid_memory_unmap(map->bus, 0xE000u, 0xFFFFu);
        map->kernal_mapped = false;
    }

    if (char_enable && !map->char_mapped) {
        sid_memory_map_rom(map->bus, 0xD000u, 0xDFFFu, map->char_rom, map->char_size);
        map->char_mapped = true;
    } else if (!char_enable && map->char_mapped) {
        sid_memory_unmap(map->bus, 0xD000u, 0xDFFFu);
        map->char_mapped = false;
    }

    sid_memory_map_refresh_color(map);
}

static void sid_memory_map_port_write(void *context, uint8_t data, uint8_t ddr)
{
    struct sid_memory_map *map = context;
    map->port_data = data;
    map->port_ddr = ddr;
    sid_memory_map_apply(map);
}

static uint8_t sid_memory_map_port_read(void *context)
{
    struct sid_memory_map *map = context;
    return map->port_input;
}

static uint8_t sid_memory_map_color_read(void *context, uint16_t address)
{
    struct sid_memory_map *map = context;
    if (!map || address < SID_COLOR_RAM_START || address > SID_COLOR_RAM_END) {
        return 0xFFu;
    }

    size_t offset = (size_t)(address - SID_COLOR_RAM_START);
    uint8_t nibble = map->color_ram[offset] & 0x0Fu;
    return (uint8_t)(map->color_open_bus | nibble);
}

static void sid_memory_map_color_write(void *context, uint16_t address, uint8_t value)
{
    struct sid_memory_map *map = context;
    if (!map || address < SID_COLOR_RAM_START || address > SID_COLOR_RAM_END) {
        return;
    }

    size_t offset = (size_t)(address - SID_COLOR_RAM_START);
    map->color_ram[offset] = (uint8_t)(value & 0x0Fu);
    map->color_open_bus = (uint8_t)(value & 0xF0u);
}

static void sid_memory_map_refresh_color(struct sid_memory_map *map)
{
    if (!map || !map->bus) {
        return;
    }

    if (map->color_mapped) {
        sid_memory_unmap(map->bus, SID_COLOR_RAM_START, SID_COLOR_RAM_END);
        map->color_mapped = false;
    }

    struct sid_memory_callbacks callbacks = {
        .read = sid_memory_map_color_read,
        .write = sid_memory_map_color_write,
        .context = map,
    };

    if (sid_memory_map_callbacks(map->bus,
                                 SID_COLOR_RAM_START,
                                 SID_COLOR_RAM_END,
                                 &callbacks) == 0) {
        map->color_mapped = true;
    }
}

int sid_memory_map_create(const struct sid_memory_map_config *config,
                          struct sid_memory_map **out_map)
{
    if (!config || !config->bus || !out_map) {
        return -1;
    }

    struct sid_memory_map *map = calloc(1, sizeof(*map));
    if (!map) {
        return -1;
    }

    map->bus = config->bus;

    if (config->basic_rom && config->basic_size >= 0x2000u) {
        map->basic_rom = malloc(0x2000u);
        if (!map->basic_rom) {
            sid_memory_map_destroy(map);
            return -1;
        }
        memcpy(map->basic_rom, config->basic_rom, 0x2000u);
        map->basic_size = 0x2000u;
    }

    if (config->kernal_rom && config->kernal_size >= 0x2000u) {
        map->kernal_rom = malloc(0x2000u);
        if (!map->kernal_rom) {
            sid_memory_map_destroy(map);
            return -1;
        }
        memcpy(map->kernal_rom, config->kernal_rom, 0x2000u);
        map->kernal_size = 0x2000u;
    }

    if (config->char_rom && config->char_size >= 0x1000u) {
        map->char_rom = malloc(0x1000u);
        if (!map->char_rom) {
            sid_memory_map_destroy(map);
            return -1;
        }
        memcpy(map->char_rom, config->char_rom, 0x1000u);
        map->char_size = 0x1000u;
    }

    map->port_data = 0x37u;
    map->port_ddr = 0x2Fu;
    map->port_input = 0xFFu;

    map->port_if.write = sid_memory_map_port_write;
    map->port_if.read = sid_memory_map_port_read;
    map->port_if.context = map;

    memset(map->color_ram, 0x00, sizeof(map->color_ram));
    map->color_open_bus = 0xF0u;
    map->color_mapped = false;

    sid_memory_map_apply(map);

    *out_map = map;
    return 0;
}

void sid_memory_map_destroy(struct sid_memory_map *map)
{
    if (!map) {
        return;
    }

    if (map->basic_mapped) {
        sid_memory_unmap(map->bus, 0xA000u, 0xBFFFu);
    }
    if (map->kernal_mapped) {
        sid_memory_unmap(map->bus, 0xE000u, 0xFFFFu);
    }
    if (map->char_mapped) {
        sid_memory_unmap(map->bus, 0xD000u, 0xDFFFu);
    }
    if (map->color_mapped) {
        sid_memory_unmap(map->bus, SID_COLOR_RAM_START, SID_COLOR_RAM_END);
    }

    free(map->basic_rom);
    free(map->kernal_rom);
    free(map->char_rom);
    free(map);
}

const struct sid_cpu_port_interface *sid_memory_map_port_interface(struct sid_memory_map *map)
{
    if (!map) {
        return NULL;
    }
    return &map->port_if;
}

void sid_memory_map_set_input(struct sid_memory_map *map, uint8_t value)
{
    if (!map) {
        return;
    }
    map->port_input = value;
    sid_memory_map_apply(map);
}
