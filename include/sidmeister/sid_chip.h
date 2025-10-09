#ifndef SIDMEISTER_SID_CHIP_H
#define SIDMEISTER_SID_CHIP_H

#include <stddef.h>
#include <stdint.h>

struct sid_memory_bus;

struct sid_sidchip;

#define SID_SID_VOICE_COUNT 3

struct sid_sidchip_config {
    struct sid_memory_bus *memory;
    uint32_t clock_hz;
    uint32_t sample_rate;
    int model; /* 0 = 6581, 1 = 8580 */
    uint16_t base_address;
};

int sid_sidchip_create(const struct sid_sidchip_config *config, struct sid_sidchip **out_sid);
void sid_sidchip_destroy(struct sid_sidchip *sid);
void sid_sidchip_reset(struct sid_sidchip *sid);
void sid_sidchip_clock(struct sid_sidchip *sid, uint32_t cycles);
size_t sid_sidchip_render(struct sid_sidchip *sid, float *output, size_t frames, size_t channels);
uint8_t sid_sidchip_read(struct sid_sidchip *sid, uint16_t address);
void sid_sidchip_write(struct sid_sidchip *sid, uint16_t address, uint8_t value);
void sid_sidchip_set_clock(struct sid_sidchip *sid, uint32_t clock_hz, uint32_t sample_rate);
void sid_sidchip_levels(struct sid_sidchip *sid, double *voices, size_t count, double *mix_output);

#endif /* SIDMEISTER_SID_CHIP_H */
