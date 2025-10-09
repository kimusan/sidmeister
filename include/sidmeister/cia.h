#ifndef SIDMEISTER_CIA_H
#define SIDMEISTER_CIA_H

#include <stdbool.h>
#include <stdint.h>

struct sid_cia;
struct sid_memory_bus;

struct sid_cia_config {
    uint32_t clock_hz;
};

int sid_cia_create(const struct sid_cia_config *config, struct sid_cia **out_cia);
void sid_cia_destroy(struct sid_cia *cia);
void sid_cia_reset(struct sid_cia *cia);

uint8_t sid_cia_read(struct sid_cia *cia, uint8_t register_index);
void sid_cia_write(struct sid_cia *cia, uint8_t register_index, uint8_t value);

int sid_cia_attach(struct sid_cia *cia,
                   struct sid_memory_bus *memory,
                   uint16_t base_address);

void sid_cia_step(struct sid_cia *cia, uint32_t cycles);
void sid_cia_tick(struct sid_cia *cia, uint32_t cycles); /* compatibility alias */
bool sid_cia_irq_pending(const struct sid_cia *cia);

#endif /* SIDMEISTER_CIA_H */
