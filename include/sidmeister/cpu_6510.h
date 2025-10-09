#ifndef SIDMEISTER_CPU_6510_H
#define SIDMEISTER_CPU_6510_H

#include <stdbool.h>
#include <stdint.h>

struct sid_memory_bus;

struct sid_cpu6510;

struct sid_cpu_port_interface {
    void (*write)(void *context, uint8_t data, uint8_t direction);
    uint8_t (*read)(void *context);
    void *context;
};

struct sid_cpu_config {
    struct sid_memory_bus *memory;
    uint32_t clock_hz;
    const struct sid_cpu_port_interface *port_interface;
};

#define SID_CPU_FLAG_CARRY     (1u << 0)
#define SID_CPU_FLAG_ZERO      (1u << 1)
#define SID_CPU_FLAG_INTERRUPT (1u << 2)
#define SID_CPU_FLAG_DECIMAL   (1u << 3)
#define SID_CPU_FLAG_BREAK     (1u << 4)
#define SID_CPU_FLAG_UNUSED    (1u << 5)
#define SID_CPU_FLAG_OVERFLOW  (1u << 6)
#define SID_CPU_FLAG_NEGATIVE  (1u << 7)

enum sid_cpu_address_mode {
    SID_ADDR_IMPLICIT,
    SID_ADDR_ACCUMULATOR,
    SID_ADDR_IMMEDIATE,
    SID_ADDR_ZERO_PAGE,
    SID_ADDR_ZERO_PAGE_X,
    SID_ADDR_ZERO_PAGE_Y,
    SID_ADDR_RELATIVE,
    SID_ADDR_ABSOLUTE,
    SID_ADDR_ABSOLUTE_X,
    SID_ADDR_ABSOLUTE_Y,
    SID_ADDR_INDIRECT,
    SID_ADDR_INDEXED_INDIRECT,  /* (zp,X) */
    SID_ADDR_INDIRECT_INDEXED,  /* (zp),Y */
};

struct sid_cpu_state {
    uint16_t pc;
    uint8_t a;
    uint8_t x;
    uint8_t y;
    uint8_t sp;
    uint8_t status;
    uint64_t cycles;
};

int sid_cpu_create(const struct sid_cpu_config *config, struct sid_cpu6510 **out_cpu);
void sid_cpu_destroy(struct sid_cpu6510 *cpu);
void sid_cpu_reset(struct sid_cpu6510 *cpu);
void sid_cpu_step(struct sid_cpu6510 *cpu, uint32_t cycles);
uint32_t sid_cpu_step_instruction(struct sid_cpu6510 *cpu);
void sid_cpu_get_state(const struct sid_cpu6510 *cpu, struct sid_cpu_state *out_state);
void sid_cpu_set_state(struct sid_cpu6510 *cpu, const struct sid_cpu_state *state);
struct sid_memory_bus *sid_cpu_memory(struct sid_cpu6510 *cpu);
void sid_cpu_request_irq(struct sid_cpu6510 *cpu);
void sid_cpu_clear_irq(struct sid_cpu6510 *cpu);
void sid_cpu_trigger_nmi(struct sid_cpu6510 *cpu);
void sid_cpu_clear_nmi(struct sid_cpu6510 *cpu);
void sid_cpu_set_port_input(struct sid_cpu6510 *cpu, uint8_t value);
uint8_t sid_cpu_port_data(const struct sid_cpu6510 *cpu);
uint8_t sid_cpu_port_direction(const struct sid_cpu6510 *cpu);

#endif /* SIDMEISTER_CPU_6510_H */
