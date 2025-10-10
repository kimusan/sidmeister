#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "sidmeister/cpu_6510.h"
#include "sidmeister/memory.h"
#include "sidmeister/memory_map.h"

#define ASSERT_EQ_UINT8(msg, expected, actual)                                                     \
    do {                                                                                           \
        if ((uint8_t)(expected) != (uint8_t)(actual)) {                                            \
            fprintf(stderr, "%s: expected %u, got %u\n", (msg), (unsigned)(expected),              \
                    (unsigned)(actual));                                                           \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define ASSERT_EQ_BOOL(msg, expected, actual)                                                      \
    do {                                                                                           \
        if ((bool)(expected) != (bool)(actual)) {                                                  \
            fprintf(stderr, "%s: expected %d, got %d\n", (msg), (int)(expected), (int)(actual));   \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static int run_color_ram_tests(void)
{
    struct sid_memory_bus *bus = NULL;
    if (sid_memory_bus_create(&bus) != 0) {
        fprintf(stderr, "Failed to create memory bus\n");
        return 1;
    }

    uint8_t basic_rom[0x2000];
    uint8_t kernal_rom[0x2000];
    uint8_t char_rom[0x1000];
    for (size_t i = 0; i < sizeof(char_rom); ++i) {
        char_rom[i] = (uint8_t)i;
    }

    struct sid_memory_map *map = NULL;
    struct sid_memory_map_config cfg = {
        .bus = bus,
        .basic_rom = basic_rom,
        .basic_size = sizeof(basic_rom),
        .kernal_rom = kernal_rom,
        .kernal_size = sizeof(kernal_rom),
        .char_rom = char_rom,
        .char_size = sizeof(char_rom),
    };

    if (sid_memory_map_create(&cfg, &map) != 0) {
        fprintf(stderr, "Failed to create memory map\n");
        sid_memory_bus_destroy(bus);
        return 1;
    }

    /* Default banking exposes I/O; colour RAM should be writable. */
    const uint8_t first_write = 0x3Au;
    sid_memory_write(bus, 0xD800, first_write);
    uint8_t value = sid_memory_read(bus, 0xD800);
    ASSERT_EQ_UINT8("Colour RAM low nibble (IO mode)", 0x0Au, value & 0x0Fu);
    ASSERT_EQ_UINT8("Colour RAM high nibble mirrors bus", first_write & 0xF0u, value & 0xF0u);

    /* Force character ROM by clearing CHAREN while keeping ROMs enabled. */
    const struct sid_cpu_port_interface *port = sid_memory_map_port_interface(map);
    ASSERT_EQ_BOOL("Port interface available", port && port->write && port->context, true);
    port->write(port->context, 0x33u, 0x2Fu); /* CHAREN -> 0, LORAM/HIRAM stay asserted */

    /* Character ROM should now respond at $D000. */
    uint8_t char_sample = sid_memory_read(bus, 0xD012);
    ASSERT_EQ_UINT8("Character ROM mapping active", char_rom[0x12u], char_sample);

    /* Colour RAM must remain writable even with the character ROM mapped. */
    const uint8_t second_write = 0x05u;
    sid_memory_write(bus, 0xD8FF, second_write);
    value = sid_memory_read(bus, 0xD8FF);
    ASSERT_EQ_UINT8("Colour RAM low nibble (char mode)", 0x05u, value & 0x0Fu);
    ASSERT_EQ_UINT8("Colour RAM high nibble mirrors bus (char mode)", second_write & 0xF0u, value & 0xF0u);

    sid_memory_map_destroy(map);
    sid_memory_bus_destroy(bus);
    return 0;
}

int main(void)
{
    if (run_color_ram_tests() != 0) {
        return 1;
    }
    return 0;
}
