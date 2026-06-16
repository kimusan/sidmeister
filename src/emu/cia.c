#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sidmeister/cia.h"
#include "sidmeister/memory.h"

#define SID_CIA_REG_COUNT 0x10

#define SID_CIA_ICR_TIMER_A 0x01u
#define SID_CIA_ICR_TIMER_B 0x02u

struct sid_cia_timer {
    uint16_t latch;
    uint16_t value;
    bool running;
    bool oneshot;
    bool count_external;
    bool cascade;
};

struct sid_cia {
    struct sid_cia_config config;

    struct sid_cia_timer timer_a;
    struct sid_cia_timer timer_b;

    uint8_t pra;
    uint8_t prb;
    uint8_t ddra;
    uint8_t ddrb;
    uint8_t cra;
    uint8_t crb;

    uint8_t interrupt_mask;
    uint8_t interrupt_status;

    uint8_t tod_10ths;
    uint8_t tod_seconds;
    uint8_t tod_minutes;
    uint8_t tod_hours;
    uint8_t tod_latch_10ths;
    uint8_t tod_latch_seconds;
    uint8_t tod_latch_minutes;
    uint8_t tod_latch_hours;
    bool tod_latched;
    bool tod_running;
    uint64_t tod_cycle_accumulator;
    uint32_t tod_cycles_per_tick;

    struct sid_memory_bus *mapped_bus;
    uint16_t base_address;
};

static void sid_cia_timer_force_load(struct sid_cia_timer *timer)
{
    timer->value = timer->latch;
    if (timer->value == 0) {
        timer->value = 0xFFFFu;
    }
}

static uint32_t sid_cia_bcd_to_int(uint8_t value)
{
    return ((value >> 4) & 0x0Fu) * 10u + (value & 0x0Fu);
}

static uint8_t sid_cia_int_to_bcd(uint32_t value)
{
    value %= 100u;
    uint32_t tens = value / 10u;
    uint32_t ones = value % 10u;
    return (uint8_t)((tens << 4) | ones);
}

static void sid_cia_update_tod_rate(struct sid_cia *cia)
{
    uint32_t base = (cia->cra & 0x80u) ? 50u : 60u;
    if (base == 0) {
        base = 60u;
    }
    if (cia->config.clock_hz == 0) {
        cia->tod_cycles_per_tick = 0;
    } else {
        cia->tod_cycles_per_tick = cia->config.clock_hz / (base * 10u);
        if (cia->tod_cycles_per_tick == 0) {
            cia->tod_cycles_per_tick = 1;
        }
    }
}

static void sid_cia_timer_update_control(struct sid_cia *cia,
                                         struct sid_cia_timer *timer,
                                         uint8_t control,
                                         bool is_timer_b)
{
    (void)cia;
    timer->oneshot = (control & 0x08u) != 0;
    timer->running = (control & 0x01u) != 0;
    timer->count_external = (control & 0x20u) != 0;
    timer->cascade = is_timer_b && ((control & 0x40u) != 0);
    if (timer->cascade) {
        timer->count_external = true;
    }
    if (control & 0x10u) {
        sid_cia_timer_force_load(timer);
    }
}

static void sid_cia_raise_interrupt(struct sid_cia *cia, uint8_t flag)
{
    cia->interrupt_status |= flag;
    if (cia->interrupt_status & cia->interrupt_mask) {
        cia->interrupt_status |= 0x80u;
    }
}

static uint32_t sid_cia_timer_tick(struct sid_cia *cia,
                                   struct sid_cia_timer *timer,
                                   uint8_t interrupt_flag,
                                   uint32_t pulses)
{
    if (!timer->running || pulses == 0) {
        return 0;
    }

    uint32_t underflows = 0;

    while (pulses--) {
        if (timer->value == 0) {
            sid_cia_raise_interrupt(cia, interrupt_flag);
            sid_cia_timer_force_load(timer);
            underflows++;
            if (timer->oneshot) {
                timer->running = false;
                break;
            }
        }
        timer->value--;
    }

    return underflows;
}

static uint32_t sid_cia_timer_step_cpu(struct sid_cia *cia,
                                       struct sid_cia_timer *timer,
                                       uint8_t interrupt_flag,
                                       uint32_t cycles)
{
    if (!timer->running || timer->count_external || cycles == 0) {
        return 0;
    }
    return sid_cia_timer_tick(cia, timer, interrupt_flag, cycles);
}

static void sid_cia_increment_tod(struct sid_cia *cia)
{
    if (!cia->tod_running) {
        return;
    }

    cia->tod_10ths = (uint8_t)((cia->tod_10ths + 1u) % 10u);
    if (cia->tod_10ths != 0) {
        return;
    }

    uint32_t seconds = sid_cia_bcd_to_int(cia->tod_seconds);
    seconds = (seconds + 1u) % 60u;
    cia->tod_seconds = sid_cia_int_to_bcd(seconds);
    if (seconds != 0) {
        return;
    }

    uint32_t minutes = sid_cia_bcd_to_int(cia->tod_minutes);
    minutes = (minutes + 1u) % 60u;
    cia->tod_minutes = sid_cia_int_to_bcd(minutes);
    if (minutes != 0) {
        return;
    }

    uint32_t hours = sid_cia_bcd_to_int(cia->tod_hours & 0x3Fu);
    hours = (hours + 1u) % 24u;
    cia->tod_hours = (uint8_t)((cia->tod_hours & 0xC0u) | sid_cia_int_to_bcd(hours));
}

static uint8_t sid_cia_read_register(struct sid_cia *cia, uint8_t reg)
{
    switch (reg & 0x0Fu) {
    case 0x00: return cia->pra;
    case 0x01: return cia->prb;
    case 0x02: return cia->ddra;
    case 0x03: return cia->ddrb;
    case 0x04: return (uint8_t)(cia->timer_a.value & 0xFFu);
    case 0x05: return (uint8_t)((cia->timer_a.value >> 8) & 0xFFu);
    case 0x06: return (uint8_t)(cia->timer_b.value & 0xFFu);
    case 0x07: return (uint8_t)((cia->timer_b.value >> 8) & 0xFFu);
    case 0x08: /* TOD 1/10 */
        if (!cia->tod_latched) {
            cia->tod_latch_10ths = cia->tod_10ths;
            cia->tod_latch_seconds = cia->tod_seconds;
            cia->tod_latch_minutes = cia->tod_minutes;
            cia->tod_latch_hours = cia->tod_hours;
            cia->tod_latched = true;
        }
        return (uint8_t)(cia->tod_latch_10ths & 0x0Fu);
    case 0x09:
        return cia->tod_latched ? cia->tod_latch_seconds : cia->tod_seconds;
    case 0x0A:
        return cia->tod_latched ? cia->tod_latch_minutes : cia->tod_minutes;
    case 0x0B: {
        uint8_t value = cia->tod_latched ? cia->tod_latch_hours : cia->tod_hours;
        cia->tod_latched = false;
        return value;
    }
    case 0x0C:
        return 0; /* Serial Shift Register — not implemented */
    case 0x0D: { /* ICR: read pending flags and clear */
        uint8_t status = cia->interrupt_status;
        cia->interrupt_status = 0;
        return status;
    }
    case 0x0E: return cia->cra;
    case 0x0F: return cia->crb;
    default:
        return 0xFFu;
    }
}

static void sid_cia_write_register(struct sid_cia *cia, uint8_t reg, uint8_t value)
{
    switch (reg & 0x0Fu) {
    case 0x00:
        cia->pra = value;
        break;
    case 0x01:
        cia->prb = value;
        break;
    case 0x02:
        cia->ddra = value;
        break;
    case 0x03:
        cia->ddrb = value;
        break;
    case 0x04:
        cia->timer_a.latch = (uint16_t)((cia->timer_a.latch & 0xFF00u) | value);
        break;
    case 0x05:
        cia->timer_a.latch = (uint16_t)(((uint16_t)value << 8) | (cia->timer_a.latch & 0x00FFu));
        if (!cia->timer_a.running) {
            sid_cia_timer_force_load(&cia->timer_a);
        }
        break;
    case 0x06:
        cia->timer_b.latch = (uint16_t)((cia->timer_b.latch & 0xFF00u) | value);
        break;
    case 0x07:
        cia->timer_b.latch = (uint16_t)(((uint16_t)value << 8) | (cia->timer_b.latch & 0x00FFu));
        if (!cia->timer_b.running) {
            sid_cia_timer_force_load(&cia->timer_b);
        }
        break;
    case 0x08:
        cia->tod_running = false;
        cia->tod_10ths = (uint8_t)(value & 0x0Fu);
        break;
    case 0x09:
        cia->tod_running = false;
        cia->tod_seconds = (uint8_t)(value & 0x7Fu);
        break;
    case 0x0A:
        cia->tod_running = false;
        cia->tod_minutes = (uint8_t)(value & 0x7Fu);
        break;
    case 0x0B:
        cia->tod_hours = (uint8_t)(value & 0x9Fu);
        cia->tod_running = true;
        break;
    case 0x0C:
        /* Serial Shift Register — not implemented */
        break;
    case 0x0D: /* ICR: set or clear interrupt mask */
        if (value & 0x80u) {
            cia->interrupt_mask |= (value & 0x1Fu);
        } else {
            cia->interrupt_mask &= (uint8_t)~(value & 0x1Fu);
        }
        break;
    case 0x0E:
        cia->cra = value;
        sid_cia_timer_update_control(cia, &cia->timer_a, value, false);
        sid_cia_update_tod_rate(cia);
        break;
    case 0x0F:
        cia->crb = value;
        sid_cia_timer_update_control(cia, &cia->timer_b, value, true);
        break;
    default:
        break;
    }
}

static uint8_t sid_cia_memory_read(void *context, uint16_t address)
{
    struct sid_cia *cia = context;
    uint8_t offset = (uint8_t)(address - cia->base_address);
    return sid_cia_read(cia, offset);
}

static void sid_cia_memory_write(void *context, uint16_t address, uint8_t value)
{
    struct sid_cia *cia = context;
    uint8_t offset = (uint8_t)(address - cia->base_address);
    sid_cia_write(cia, offset, value);
}

int sid_cia_create(const struct sid_cia_config *config, struct sid_cia **out_cia)
{
    if (!config || !out_cia) {
        return -1;
    }

    struct sid_cia *cia = calloc(1, sizeof(*cia));
    if (!cia) {
        return -1;
    }

    cia->config = *config;
    sid_cia_reset(cia);

    *out_cia = cia;
    return 0;
}

void sid_cia_destroy(struct sid_cia *cia)
{
    if (!cia) {
        return;
    }
    free(cia);
}

void sid_cia_reset(struct sid_cia *cia)
{
    if (!cia) {
        return;
    }

    memset(&cia->timer_a, 0, sizeof(cia->timer_a));
    memset(&cia->timer_b, 0, sizeof(cia->timer_b));

    cia->pra = 0xFFu;
    cia->prb = 0xFFu;
    cia->ddra = 0x00u;
    cia->ddrb = 0x00u;
    cia->cra = 0x00u;
    cia->crb = 0x00u;
    cia->interrupt_mask = 0x00u;
    cia->interrupt_status = 0x00u;

    cia->tod_10ths = 0;
    cia->tod_seconds = 0;
    cia->tod_minutes = 0;
    cia->tod_hours = 0;
    cia->tod_latch_10ths = 0;
    cia->tod_latch_seconds = 0;
    cia->tod_latch_minutes = 0;
    cia->tod_latch_hours = 0;
    cia->tod_latched = false;
    cia->tod_running = true;
    cia->tod_cycle_accumulator = 0;
    cia->tod_cycles_per_tick = 0;
    sid_cia_update_tod_rate(cia);
}

uint8_t sid_cia_read(struct sid_cia *cia, uint8_t register_index)
{
    if (!cia) {
        return 0xFFu;
    }
    return sid_cia_read_register(cia, register_index);
}

void sid_cia_write(struct sid_cia *cia, uint8_t register_index, uint8_t value)
{
    if (!cia) {
        return;
    }
    sid_cia_write_register(cia, register_index, value);
}

int sid_cia_attach(struct sid_cia *cia,
                   struct sid_memory_bus *memory,
                   uint16_t base_address)
{
    if (!cia || !memory) {
        return -1;
    }

    struct sid_memory_callbacks callbacks = {
        .read = sid_cia_memory_read,
        .write = sid_cia_memory_write,
        .context = cia,
    };

    cia->mapped_bus = memory;
    cia->base_address = base_address;

    return sid_memory_map_callbacks(memory,
                                    base_address,
                                    (uint16_t)(base_address + SID_CIA_REG_COUNT - 1u),
                                    &callbacks);
}

void sid_cia_step(struct sid_cia *cia, uint32_t cycles)
{
    if (!cia || cycles == 0) {
        return;
    }

    uint32_t underflow_a = sid_cia_timer_step_cpu(cia, &cia->timer_a, SID_CIA_ICR_TIMER_A, cycles);

    if (cia->timer_b.cascade) {
        sid_cia_timer_tick(cia, &cia->timer_b, SID_CIA_ICR_TIMER_B, underflow_a);
    } else {
        sid_cia_timer_step_cpu(cia, &cia->timer_b, SID_CIA_ICR_TIMER_B, cycles);
    }

    if (cia->tod_cycles_per_tick > 0) {
        cia->tod_cycle_accumulator += cycles;
        while (cia->tod_cycle_accumulator >= cia->tod_cycles_per_tick) {
            cia->tod_cycle_accumulator -= cia->tod_cycles_per_tick;
            sid_cia_increment_tod(cia);
        }
    }
}

void sid_cia_tick(struct sid_cia *cia, uint32_t cycles)
{
    sid_cia_step(cia, cycles);
}

bool sid_cia_irq_pending(const struct sid_cia *cia)
{
    if (!cia) {
        return false;
    }
    return (cia->interrupt_status & 0x80u) != 0;
}
