#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include "sidmeister/cpu_6510.h"
#include "sidmeister/memory.h"

#define SID_CPU_STACK_BASE 0x0100u

struct sid_cpu6510;
struct sid_cpu_opcode;

typedef uint32_t (*sid_cpu_opcode_fn)(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode);

struct sid_cpu_opcode {
    const char *mnemonic;
    enum sid_cpu_address_mode mode;
    uint8_t base_cycles;
    bool page_cycle;
    bool illegal;
    sid_cpu_opcode_fn executor;
};

struct sid_cpu6510 {
    struct sid_cpu_config config;
    struct sid_memory_bus *memory;
    struct sid_cpu_state state;
    bool irq_line;
    bool irq_pending;
    bool nmi_line;
    bool nmi_pending;
    uint8_t port_ddr;
    uint8_t port_data;
    uint8_t port_input;
    uint8_t port_latched;
    uint8_t port_output_value;
    const struct sid_cpu_port_interface *port_interface;
    bool port_callbacks_installed;
};

static struct sid_cpu_opcode sid_cpu_opcode_table[256];
static bool sid_cpu_opcode_table_initialised = false;

struct sid_cpu_address {
    uint16_t address;
    uint8_t value;
    bool page_cross;
};

static uint32_t sid_cpu_execute_opcode(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *descriptor);
static uint8_t sid_cpu_port_input_value(struct sid_cpu6510 *cpu);
static void sid_cpu_port_refresh(struct sid_cpu6510 *cpu, bool notify);
static uint8_t sid_cpu_port_read_ddr(void *context, uint16_t address);
static void sid_cpu_port_write_ddr(void *context, uint16_t address, uint8_t value);
static uint8_t sid_cpu_port_read_data(void *context, uint16_t address);
static void sid_cpu_port_write_data(void *context, uint16_t address, uint8_t value);

static uint8_t sid_cpu_port_input_value(struct sid_cpu6510 *cpu)
{
    uint8_t input = cpu->port_input;
    if (cpu->port_interface && cpu->port_interface->read) {
        input = cpu->port_interface->read(cpu->port_interface->context);
    }
    return input;
}

static void sid_cpu_port_refresh(struct sid_cpu6510 *cpu, bool notify)
{
    uint8_t input = sid_cpu_port_input_value(cpu);
    uint8_t output = (uint8_t)(cpu->port_data & cpu->port_ddr);
    cpu->port_latched = (uint8_t)(output | (input & (uint8_t)~cpu->port_ddr));
    cpu->port_output_value = output;
    if (notify && cpu->port_interface && cpu->port_interface->write) {
        cpu->port_interface->write(cpu->port_interface->context, cpu->port_data, cpu->port_ddr);
    }
}

static uint8_t sid_cpu_port_read_ddr(void *context, uint16_t address)
{
    (void)address;
    struct sid_cpu6510 *cpu = context;
    return cpu->port_ddr;
}

static void sid_cpu_port_write_ddr(void *context, uint16_t address, uint8_t value)
{
    (void)address;
    struct sid_cpu6510 *cpu = context;
    cpu->port_ddr = value;
    sid_cpu_port_refresh(cpu, true);
}

static uint8_t sid_cpu_port_read_data(void *context, uint16_t address)
{
    (void)address;
    struct sid_cpu6510 *cpu = context;
    sid_cpu_port_refresh(cpu, false);
    return cpu->port_latched;
}

static void sid_cpu_port_write_data(void *context, uint16_t address, uint8_t value)
{
    (void)address;
    struct sid_cpu6510 *cpu = context;
    cpu->port_data = value;
    sid_cpu_port_refresh(cpu, true);
}

static uint8_t sid_cpu_read_byte(struct sid_cpu6510 *cpu, uint16_t address)
{
    return sid_memory_read(cpu->memory, address);
}

static void sid_cpu_write_byte(struct sid_cpu6510 *cpu, uint16_t address, uint8_t value)
{
    sid_memory_write(cpu->memory, address, value);
}

static inline void sid_cpu_push_byte(struct sid_cpu6510 *cpu, uint8_t value)
{
    uint16_t address = SID_CPU_STACK_BASE | cpu->state.sp;
    sid_cpu_write_byte(cpu, address, value);
    cpu->state.sp = (uint8_t)(cpu->state.sp - 1u);
}

static inline uint8_t sid_cpu_pull_byte(struct sid_cpu6510 *cpu)
{
    cpu->state.sp = (uint8_t)(cpu->state.sp + 1u);
    uint16_t address = SID_CPU_STACK_BASE | cpu->state.sp;
    return sid_cpu_read_byte(cpu, address);
}

static inline void sid_cpu_set_flag(struct sid_cpu6510 *cpu, uint8_t flag, bool enabled)
{
    if (enabled) {
        cpu->state.status |= flag;
    } else {
        cpu->state.status &= (uint8_t)~flag;
    }
}

static inline bool sid_cpu_get_flag(const struct sid_cpu6510 *cpu, uint8_t flag)
{
    return (cpu->state.status & flag) != 0;
}

static inline void sid_cpu_update_zero_and_negative(struct sid_cpu6510 *cpu, uint8_t value)
{
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_ZERO, value == 0);
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_NEGATIVE, (value & 0x80u) != 0);
}

static inline uint8_t sid_cpu_add_with_carry(struct sid_cpu6510 *cpu, uint8_t lhs, uint8_t rhs, bool carry_in)
{
    uint16_t sum = (uint16_t)lhs + (uint16_t)rhs + (carry_in ? 1u : 0u);
    uint8_t binary_result = (uint8_t)sum;
    bool overflow = (~(lhs ^ rhs) & (lhs ^ binary_result) & 0x80u) != 0;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_OVERFLOW, overflow);

    if (sid_cpu_get_flag(cpu, SID_CPU_FLAG_DECIMAL)) {
        uint16_t adjust = sum;
        if (((lhs & 0x0Fu) + (rhs & 0x0Fu) + (carry_in ? 1u : 0u)) > 0x09u) {
            adjust += 0x06u;
        }
        if (adjust > 0x99u) {
            adjust += 0x60u;
        }
        uint8_t result = (uint8_t)adjust;
        sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, adjust > 0x99u);
        sid_cpu_update_zero_and_negative(cpu, result);
        return result;
    }

    sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, sum > 0xFFu);
    sid_cpu_update_zero_and_negative(cpu, binary_result);
    return binary_result;
}

static inline uint8_t sid_cpu_subtract_with_carry(struct sid_cpu6510 *cpu, uint8_t lhs, uint8_t rhs, bool carry_in)
{
    uint16_t borrow = carry_in ? 0u : 1u;
    uint16_t diff = (uint16_t)lhs - (uint16_t)rhs - borrow;
    uint8_t binary_result = (uint8_t)diff;
    bool overflow = ((lhs ^ rhs) & (lhs ^ binary_result) & 0x80u) != 0;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_OVERFLOW, overflow);

    if (sid_cpu_get_flag(cpu, SID_CPU_FLAG_DECIMAL)) {
        uint16_t adjust = diff;
        int16_t low = (int16_t)((lhs & 0x0Fu) - (rhs & 0x0Fu) - (int16_t)borrow);
        if (low < 0) {
            adjust = (adjust - 0x06u) & 0x1FFu;
        }
        if ((diff & 0x0100u) != 0) {
            adjust = (adjust - 0x60u) & 0x1FFu;
        }
        uint8_t result = (uint8_t)adjust;
        sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, (diff & 0x0100u) == 0);
        sid_cpu_update_zero_and_negative(cpu, result);
        return result;
    }

    sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, diff < 0x100u);
    sid_cpu_update_zero_and_negative(cpu, binary_result);
    return binary_result;
}

static uint8_t sid_cpu_operand_bytes(enum sid_cpu_address_mode mode)
{
    switch (mode) {
    case SID_ADDR_IMPLICIT:
    case SID_ADDR_ACCUMULATOR:
        return 0;
    case SID_ADDR_IMMEDIATE:
    case SID_ADDR_ZERO_PAGE:
    case SID_ADDR_ZERO_PAGE_X:
    case SID_ADDR_ZERO_PAGE_Y:
    case SID_ADDR_RELATIVE:
    case SID_ADDR_INDEXED_INDIRECT:
    case SID_ADDR_INDIRECT_INDEXED:
        return 1;
    case SID_ADDR_ABSOLUTE:
    case SID_ADDR_ABSOLUTE_X:
    case SID_ADDR_ABSOLUTE_Y:
    case SID_ADDR_INDIRECT:
        return 2;
    default:
        return 0;
    }
}

static uint16_t sid_cpu_read_word(struct sid_cpu6510 *cpu, uint16_t address)
{
    uint8_t low = sid_cpu_read_byte(cpu, address);
    uint8_t high = sid_cpu_read_byte(cpu, (uint16_t)(address + 1u));
    return (uint16_t)((uint16_t)high << 8) | low;
}

static uint8_t sid_cpu_fetch_operand_byte(struct sid_cpu6510 *cpu)
{
    uint8_t value = sid_cpu_read_byte(cpu, cpu->state.pc);
    cpu->state.pc = (uint16_t)(cpu->state.pc + 1u);
    return value;
}

static uint16_t sid_cpu_fetch_operand_word(struct sid_cpu6510 *cpu)
{
    uint8_t low = sid_cpu_fetch_operand_byte(cpu);
    uint8_t high = sid_cpu_fetch_operand_byte(cpu);
    return (uint16_t)((uint16_t)high << 8) | low;
}

static inline struct sid_cpu_address sid_cpu_resolve_address(struct sid_cpu6510 *cpu,
                                                             enum sid_cpu_address_mode mode)
{
    struct sid_cpu_address result;
    result.address = 0;
    result.value = 0;
    result.page_cross = false;

    switch (mode) {
    case SID_ADDR_IMMEDIATE:
        result.address = cpu->state.pc;
        result.value = sid_cpu_fetch_operand_byte(cpu);
        result.address = (uint16_t)(cpu->state.pc - 1u);
        break;
    case SID_ADDR_ZERO_PAGE: {
        uint8_t addr = sid_cpu_fetch_operand_byte(cpu);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        break;
    }
    case SID_ADDR_ZERO_PAGE_X: {
        uint8_t base = sid_cpu_fetch_operand_byte(cpu);
        uint8_t addr = (uint8_t)(base + cpu->state.x);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        break;
    }
    case SID_ADDR_ZERO_PAGE_Y: {
        uint8_t base = sid_cpu_fetch_operand_byte(cpu);
        uint8_t addr = (uint8_t)(base + cpu->state.y);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        break;
    }
    case SID_ADDR_ABSOLUTE: {
        uint16_t addr = sid_cpu_fetch_operand_word(cpu);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        break;
    }
    case SID_ADDR_ABSOLUTE_X: {
        uint16_t base = sid_cpu_fetch_operand_word(cpu);
        uint16_t addr = (uint16_t)(base + cpu->state.x);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        result.page_cross = ((base & 0xFF00u) != (addr & 0xFF00u));
        break;
    }
    case SID_ADDR_ABSOLUTE_Y: {
        uint16_t base = sid_cpu_fetch_operand_word(cpu);
        uint16_t addr = (uint16_t)(base + cpu->state.y);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        result.page_cross = ((base & 0xFF00u) != (addr & 0xFF00u));
        break;
    }
    case SID_ADDR_INDIRECT: {
        uint16_t ptr = sid_cpu_fetch_operand_word(cpu);
        uint8_t lo = sid_cpu_read_byte(cpu, ptr);
        uint16_t page_base = ptr & 0xFF00u;
        uint8_t next = (uint8_t)(ptr & 0x00FFu) + 1u;
        uint16_t wrap_addr = page_base | next;
        uint8_t hi = sid_cpu_read_byte(cpu, wrap_addr);
        uint16_t addr = (uint16_t)((uint16_t)hi << 8) | lo;
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        break;
    }
    case SID_ADDR_INDEXED_INDIRECT: {
        uint8_t zp = sid_cpu_fetch_operand_byte(cpu);
        uint8_t idx = (uint8_t)(zp + cpu->state.x);
        uint16_t addr = sid_cpu_read_word(cpu, idx);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        break;
    }
    case SID_ADDR_INDIRECT_INDEXED: {
        uint8_t zp = sid_cpu_fetch_operand_byte(cpu);
        uint16_t base = sid_cpu_read_word(cpu, zp);
        uint16_t addr = (uint16_t)(base + cpu->state.y);
        result.address = addr;
        result.value = sid_cpu_read_byte(cpu, addr);
        result.page_cross = ((base & 0xFF00u) != (addr & 0xFF00u));
        break;
    }
    case SID_ADDR_ACCUMULATOR:
    case SID_ADDR_IMPLICIT:
    case SID_ADDR_RELATIVE:
    default:
        break;
    }

    return result;
}

static uint32_t sid_cpu_execute_branch(struct sid_cpu6510 *cpu, bool condition)
{
    int8_t offset = (int8_t)sid_cpu_fetch_operand_byte(cpu);
    if (!condition) {
        return 2;
    }

    uint16_t old_pc = cpu->state.pc;
    cpu->state.pc = (uint16_t)(cpu->state.pc + offset);

    uint32_t cycles = 3;
    if ((old_pc & 0xFF00u) != (cpu->state.pc & 0xFF00u)) {
        cycles += 1;
    }
    return cycles;
}

static uint32_t sid_cpu_op_branch(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode, bool condition)
{
    (void)opcode;
    return sid_cpu_execute_branch(cpu, condition);
}

static uint32_t sid_cpu_op_bpl(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, !sid_cpu_get_flag(cpu, SID_CPU_FLAG_NEGATIVE));
}

static uint32_t sid_cpu_op_bmi(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, sid_cpu_get_flag(cpu, SID_CPU_FLAG_NEGATIVE));
}

static uint32_t sid_cpu_op_bvc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, !sid_cpu_get_flag(cpu, SID_CPU_FLAG_OVERFLOW));
}

static uint32_t sid_cpu_op_bvs(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, sid_cpu_get_flag(cpu, SID_CPU_FLAG_OVERFLOW));
}

static uint32_t sid_cpu_op_bcc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, !sid_cpu_get_flag(cpu, SID_CPU_FLAG_CARRY));
}

static uint32_t sid_cpu_op_bcs(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, sid_cpu_get_flag(cpu, SID_CPU_FLAG_CARRY));
}

static uint32_t sid_cpu_op_bne(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, !sid_cpu_get_flag(cpu, SID_CPU_FLAG_ZERO));
}

static uint32_t sid_cpu_op_beq(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_op_branch(cpu, opcode, sid_cpu_get_flag(cpu, SID_CPU_FLAG_ZERO));
}

static uint32_t sid_cpu_execute_ora(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    cpu->state.a |= addr.value;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.a);
    return opcode->base_cycles + (opcode->page_cycle && addr.page_cross ? 1u : 0u);
}

static uint32_t sid_cpu_execute_and(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    cpu->state.a &= addr.value;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.a);
    return opcode->base_cycles + (opcode->page_cycle && addr.page_cross ? 1u : 0u);
}

static uint32_t sid_cpu_execute_eor(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    cpu->state.a ^= addr.value;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.a);
    return opcode->base_cycles + (opcode->page_cycle && addr.page_cross ? 1u : 0u);
}

static uint32_t sid_cpu_execute_adc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    bool carry = sid_cpu_get_flag(cpu, SID_CPU_FLAG_CARRY);
    cpu->state.a = sid_cpu_add_with_carry(cpu, cpu->state.a, addr.value, carry);
    return opcode->base_cycles + (opcode->page_cycle && addr.page_cross ? 1u : 0u);
}

static uint32_t sid_cpu_execute_sbc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    bool carry = sid_cpu_get_flag(cpu, SID_CPU_FLAG_CARRY);
    cpu->state.a = sid_cpu_subtract_with_carry(cpu, cpu->state.a, addr.value, carry);
    return opcode->base_cycles + (opcode->page_cycle && addr.page_cross ? 1u : 0u);
}

static uint32_t sid_cpu_execute_cmp(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode, uint8_t reg)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    uint16_t diff = (uint16_t)reg - (uint16_t)addr.value;
    uint8_t result = (uint8_t)diff;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, reg >= addr.value);
    sid_cpu_update_zero_and_negative(cpu, result);
    return opcode->base_cycles + (opcode->page_cycle && addr.page_cross ? 1u : 0u);
}

static uint32_t sid_cpu_execute_ld(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode, uint8_t *reg)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    *reg = addr.value;
    sid_cpu_update_zero_and_negative(cpu, *reg);
    return opcode->base_cycles + (opcode->page_cycle && addr.page_cross ? 1u : 0u);
}

static uint32_t sid_cpu_execute_st(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode, uint8_t value)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    sid_cpu_write_byte(cpu, addr.address, value);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_execute_bit(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    uint8_t value = addr.value;
    uint8_t anded = cpu->state.a & value;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_ZERO, (anded & 0xFFu) == 0);
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_OVERFLOW, (value & 0x40u) != 0);
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_NEGATIVE, (value & 0x80u) != 0);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_execute_inc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode, bool decrement)
{
    struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
    uint8_t value = addr.value;
    value = decrement ? (uint8_t)(value - 1u) : (uint8_t)(value + 1u);
    sid_cpu_write_byte(cpu, addr.address, value);
    sid_cpu_update_zero_and_negative(cpu, value);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_execute_shift(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode,
                                      bool rotate, bool right, bool accumulator)
{
    uint8_t value = 0;
    uint16_t address = 0;

    if (accumulator) {
        value = cpu->state.a;
    } else {
        struct sid_cpu_address addr = sid_cpu_resolve_address(cpu, opcode->mode);
        value = addr.value;
        address = addr.address;
    }

    uint8_t carry_in = rotate && sid_cpu_get_flag(cpu, SID_CPU_FLAG_CARRY);
    uint8_t carry_out;
    uint8_t result;

    if (right) {
        carry_out = value & 0x01u;
        result = (uint8_t)(value >> 1);
        if (rotate) {
            result |= (uint8_t)(carry_in ? 0x80u : 0x00u);
        }
    } else {
        carry_out = (value & 0x80u) != 0;
        result = (uint8_t)(value << 1);
        if (rotate) {
            result |= (uint8_t)(carry_in ? 0x01u : 0x00u);
        }
    }

    sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, carry_out != 0);
    sid_cpu_update_zero_and_negative(cpu, result);

    if (accumulator) {
        cpu->state.a = result;
    } else {
        sid_cpu_write_byte(cpu, address, result);
    }

    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_ora(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_ora(cpu, opcode);
}

static uint32_t sid_cpu_op_and(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_and(cpu, opcode);
}

static uint32_t sid_cpu_op_eor(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_eor(cpu, opcode);
}

static uint32_t sid_cpu_op_adc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_adc(cpu, opcode);
}

static uint32_t sid_cpu_op_sbc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_sbc(cpu, opcode);
}

static uint32_t sid_cpu_op_cmp(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_cmp(cpu, opcode, cpu->state.a);
}

static uint32_t sid_cpu_op_cpx(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_cmp(cpu, opcode, cpu->state.x);
}

static uint32_t sid_cpu_op_cpy(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_cmp(cpu, opcode, cpu->state.y);
}

static uint32_t sid_cpu_op_lda(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_ld(cpu, opcode, &cpu->state.a);
}

static uint32_t sid_cpu_op_ldx(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_ld(cpu, opcode, &cpu->state.x);
}

static uint32_t sid_cpu_op_ldy(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_ld(cpu, opcode, &cpu->state.y);
}

static uint32_t sid_cpu_op_sta(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_st(cpu, opcode, cpu->state.a);
}

static uint32_t sid_cpu_op_stx(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_st(cpu, opcode, cpu->state.x);
}

static uint32_t sid_cpu_op_sty(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_st(cpu, opcode, cpu->state.y);
}

static uint32_t sid_cpu_op_bit(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_bit(cpu, opcode);
}

static uint32_t sid_cpu_op_inc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_inc(cpu, opcode, false);
}

static uint32_t sid_cpu_op_dec(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_inc(cpu, opcode, true);
}

static uint32_t sid_cpu_op_asl_acc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, false, false, true);
}

static uint32_t sid_cpu_op_asl_mem(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, false, false, false);
}

static uint32_t sid_cpu_op_lsr_acc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, false, true, true);
}

static uint32_t sid_cpu_op_lsr_mem(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, false, true, false);
}

static uint32_t sid_cpu_op_rol_acc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, true, false, true);
}

static uint32_t sid_cpu_op_rol_mem(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, true, false, false);
}

static uint32_t sid_cpu_op_ror_acc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, true, true, true);
}

static uint32_t sid_cpu_op_ror_mem(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    return sid_cpu_execute_shift(cpu, opcode, true, true, false);
}

static uint32_t sid_cpu_op_php(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    uint8_t status = cpu->state.status | SID_CPU_FLAG_BREAK | SID_CPU_FLAG_UNUSED;
    sid_cpu_push_byte(cpu, status);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_pha(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_push_byte(cpu, cpu->state.a);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_pla(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.a = sid_cpu_pull_byte(cpu);
    sid_cpu_update_zero_and_negative(cpu, cpu->state.a);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_plp(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    uint8_t status = sid_cpu_pull_byte(cpu);
    status |= SID_CPU_FLAG_UNUSED;
    status &= (uint8_t)~SID_CPU_FLAG_BREAK;
    cpu->state.status = status;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_clc(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, false);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_sec(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_CARRY, true);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_cli(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_INTERRUPT, false);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_sei(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_INTERRUPT, true);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_clv(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_OVERFLOW, false);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_cld(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_DECIMAL, false);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_sed(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_DECIMAL, true);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_tax(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.x = cpu->state.a;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.x);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_txa(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.a = cpu->state.x;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.a);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_tay(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.y = cpu->state.a;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.y);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_tya(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.a = cpu->state.y;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.a);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_tsx(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.x = cpu->state.sp;
    sid_cpu_update_zero_and_negative(cpu, cpu->state.x);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_txs(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.sp = cpu->state.x;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_inx(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.x = (uint8_t)(cpu->state.x + 1u);
    sid_cpu_update_zero_and_negative(cpu, cpu->state.x);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_iny(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.y = (uint8_t)(cpu->state.y + 1u);
    sid_cpu_update_zero_and_negative(cpu, cpu->state.y);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_dex(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.x = (uint8_t)(cpu->state.x - 1u);
    sid_cpu_update_zero_and_negative(cpu, cpu->state.x);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_dey(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    cpu->state.y = (uint8_t)(cpu->state.y - 1u);
    sid_cpu_update_zero_and_negative(cpu, cpu->state.y);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_brk(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    /* BRK fetches and discards padding byte */
    sid_cpu_fetch_operand_byte(cpu);
    uint16_t return_addr = (uint16_t)(cpu->state.pc + 1u);
    sid_cpu_push_byte(cpu, (uint8_t)((return_addr >> 8) & 0xFFu));
    sid_cpu_push_byte(cpu, (uint8_t)(return_addr & 0xFFu));
    uint8_t status = cpu->state.status | SID_CPU_FLAG_BREAK | SID_CPU_FLAG_UNUSED;
    sid_cpu_push_byte(cpu, status);
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_INTERRUPT, true);
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_BREAK, true);
    uint8_t low = sid_cpu_read_byte(cpu, 0xFFFE);
    uint8_t high = sid_cpu_read_byte(cpu, 0xFFFF);
    cpu->state.pc = (uint16_t)((uint16_t)high << 8) | low;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_jsr(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    uint8_t low = sid_cpu_fetch_operand_byte(cpu);
    uint8_t high = sid_cpu_fetch_operand_byte(cpu);
    uint16_t target = (uint16_t)((uint16_t)high << 8) | low;
    uint16_t return_addr = (uint16_t)(cpu->state.pc - 1u);
    sid_cpu_push_byte(cpu, (uint8_t)((return_addr >> 8) & 0xFFu));
    sid_cpu_push_byte(cpu, (uint8_t)(return_addr & 0xFFu));
    cpu->state.pc = target;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_rti(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    uint8_t status = sid_cpu_pull_byte(cpu);
    status |= SID_CPU_FLAG_UNUSED;
    cpu->state.status = (uint8_t)(status & ~SID_CPU_FLAG_BREAK);
    uint8_t low = sid_cpu_pull_byte(cpu);
    uint8_t high = sid_cpu_pull_byte(cpu);
    cpu->state.pc = (uint16_t)((uint16_t)high << 8) | low;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_rts(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    uint8_t low = sid_cpu_pull_byte(cpu);
    uint8_t high = sid_cpu_pull_byte(cpu);
    uint16_t addr = (uint16_t)((uint16_t)high << 8) | low;
    cpu->state.pc = (uint16_t)(addr + 1u);
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_nop(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)cpu;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_jmp_abs(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    uint16_t target = sid_cpu_fetch_operand_word(cpu);
    cpu->state.pc = target;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_op_jmp_ind(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    (void)opcode;
    uint16_t pointer = sid_cpu_fetch_operand_word(cpu);
    uint8_t low = sid_cpu_read_byte(cpu, pointer);
    uint16_t wrap_addr = (pointer & 0xFF00u) | (uint16_t)((pointer + 1u) & 0x00FFu);
    uint8_t high = sid_cpu_read_byte(cpu, wrap_addr);
    cpu->state.pc = (uint16_t)((uint16_t)high << 8) | low;
    return opcode->base_cycles;
}

static uint32_t sid_cpu_service_irq(struct sid_cpu6510 *cpu)
{
    uint16_t pc = cpu->state.pc;
    sid_cpu_push_byte(cpu, (uint8_t)((pc >> 8) & 0xFFu));
    sid_cpu_push_byte(cpu, (uint8_t)(pc & 0xFFu));
    uint8_t status = cpu->state.status & (uint8_t)~SID_CPU_FLAG_BREAK;
    status |= SID_CPU_FLAG_UNUSED;
    sid_cpu_push_byte(cpu, status);
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_INTERRUPT, true);
    uint8_t low = sid_cpu_read_byte(cpu, 0xFFFE);
    uint8_t high = sid_cpu_read_byte(cpu, 0xFFFF);
    cpu->state.pc = (uint16_t)((uint16_t)high << 8) | low;
    cpu->irq_pending = cpu->irq_line;
    return 7;
}

static uint32_t sid_cpu_service_nmi(struct sid_cpu6510 *cpu)
{
    uint16_t pc = cpu->state.pc;
    sid_cpu_push_byte(cpu, (uint8_t)((pc >> 8) & 0xFFu));
    sid_cpu_push_byte(cpu, (uint8_t)(pc & 0xFFu));
    uint8_t status = cpu->state.status & (uint8_t)~SID_CPU_FLAG_BREAK;
    status |= SID_CPU_FLAG_UNUSED;
    sid_cpu_push_byte(cpu, status);
    sid_cpu_set_flag(cpu, SID_CPU_FLAG_INTERRUPT, true);
    uint8_t low = sid_cpu_read_byte(cpu, 0xFFFA);
    uint8_t high = sid_cpu_read_byte(cpu, 0xFFFB);
    cpu->state.pc = (uint16_t)((uint16_t)high << 8) | low;
    cpu->nmi_pending = false;
    cpu->nmi_line = false;
    return 7;
}

static uint32_t sid_cpu_execute_instruction(struct sid_cpu6510 *cpu)
{
    if (cpu->nmi_pending) {
        return sid_cpu_service_nmi(cpu);
    }

    if (cpu->irq_pending && !sid_cpu_get_flag(cpu, SID_CPU_FLAG_INTERRUPT)) {
        return sid_cpu_service_irq(cpu);
    }

    uint16_t pc = cpu->state.pc;
    uint8_t opcode = sid_cpu_read_byte(cpu, pc);
    cpu->state.pc = (uint16_t)(pc + 1u);

    const struct sid_cpu_opcode *descriptor = &sid_cpu_opcode_table[opcode];
    uint32_t consumed = sid_cpu_execute_opcode(cpu, descriptor);
    if (consumed == 0) {
        consumed = descriptor->base_cycles ? descriptor->base_cycles : 2u;
    }
    return consumed;
}


static void sid_cpu_skip_operand(struct sid_cpu6510 *cpu, enum sid_cpu_address_mode mode)
{
    cpu->state.pc = (uint16_t)(cpu->state.pc + sid_cpu_operand_bytes(mode));
}

static uint32_t sid_cpu_op_unimplemented(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *opcode)
{
    static bool warned = false;
    sid_cpu_skip_operand(cpu, opcode->mode);
    if (!warned && !opcode->illegal) {
        ptrdiff_t index = opcode - sid_cpu_opcode_table;
        if (index >= 0 && index < 256) {
            fprintf(stderr, "[SidMeister][CPU] Unimplemented opcode %s (0x%02lX) encountered. Acting as NOP.\n",
                    opcode->mnemonic ? opcode->mnemonic : "???",
                    (unsigned long)index);
        } else {
            fprintf(stderr, "[SidMeister][CPU] Unimplemented opcode %s encountered. Acting as NOP.\n",
                    opcode->mnemonic ? opcode->mnemonic : "???");
        }
        warned = true;
    }
    return opcode->base_cycles;
}

static void sid_cpu_define_opcode(uint8_t opcode,
                                  const char *mnemonic,
                                  enum sid_cpu_address_mode mode,
                                  uint8_t base_cycles,
                                  bool page_cycle,
                                  sid_cpu_opcode_fn executor)
{
    sid_cpu_opcode_table[opcode].mnemonic = mnemonic;
    sid_cpu_opcode_table[opcode].mode = mode;
    sid_cpu_opcode_table[opcode].base_cycles = base_cycles;
    sid_cpu_opcode_table[opcode].page_cycle = page_cycle;
    sid_cpu_opcode_table[opcode].illegal = false;
    sid_cpu_opcode_table[opcode].executor = executor ? executor : sid_cpu_op_unimplemented;
}

static void sid_cpu_init_opcodes(void)
{
    if (sid_cpu_opcode_table_initialised) {
        return;
    }

    for (int i = 0; i < 256; ++i) {
        sid_cpu_opcode_table[i].mnemonic = "???";
        sid_cpu_opcode_table[i].mode = SID_ADDR_IMPLICIT;
        sid_cpu_opcode_table[i].base_cycles = 2;
        sid_cpu_opcode_table[i].page_cycle = false;
        sid_cpu_opcode_table[i].illegal = true;
        sid_cpu_opcode_table[i].executor = sid_cpu_op_unimplemented;
    }

#define SET(OP, NAME, MODE, CYCLES, PAGE, EXEC) sid_cpu_define_opcode((OP), (NAME), (MODE), (CYCLES), (PAGE), (EXEC))

    /* Branches */
    SET(0x10, "BPL", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_bpl);
    SET(0x30, "BMI", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_bmi);
    SET(0x50, "BVC", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_bvc);
    SET(0x70, "BVS", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_bvs);
    SET(0x90, "BCC", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_bcc);
    SET(0xB0, "BCS", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_bcs);
    SET(0xD0, "BNE", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_bne);
    SET(0xF0, "BEQ", SID_ADDR_RELATIVE, 2, true, sid_cpu_op_beq);

    /* System */
    SET(0x00, "BRK", SID_ADDR_IMPLICIT, 7, false, sid_cpu_op_brk);
    SET(0x20, "JSR", SID_ADDR_ABSOLUTE, 6, false, sid_cpu_op_jsr);
    SET(0x40, "RTI", SID_ADDR_IMPLICIT, 6, false, sid_cpu_op_rti);
    SET(0x60, "RTS", SID_ADDR_IMPLICIT, 6, false, sid_cpu_op_rts);
    SET(0xEA, "NOP", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_nop);
    SET(0x1A, "NOP", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_nop);
    SET(0x3A, "NOP", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_nop);
    SET(0x5A, "NOP", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_nop);
    SET(0x7A, "NOP", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_nop);
    SET(0xDA, "NOP", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_nop);
    SET(0xFA, "NOP", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_nop);
    SET(0x80, "NOP", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_nop);
    SET(0x82, "NOP", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_nop);
    SET(0x89, "NOP", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_nop);
    SET(0xC2, "NOP", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_nop);
    SET(0xE2, "NOP", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_nop);
    SET(0x04, "NOP", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_nop);
    SET(0x44, "NOP", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_nop);
    SET(0x64, "NOP", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_nop);
    SET(0x0C, "NOP", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_nop);
    SET(0x14, "NOP", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_nop);
    SET(0x34, "NOP", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_nop);
    SET(0x54, "NOP", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_nop);
    SET(0x74, "NOP", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_nop);
    SET(0xD4, "NOP", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_nop);
    SET(0xF4, "NOP", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_nop);
    SET(0x1C, "NOP", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_nop);
    SET(0x3C, "NOP", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_nop);
    SET(0x5C, "NOP", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_nop);
    SET(0x7C, "NOP", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_nop);
    SET(0xDC, "NOP", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_nop);
    SET(0xFC, "NOP", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_nop);

    /* Jumps */
    SET(0x4C, "JMP", SID_ADDR_ABSOLUTE, 3, false, sid_cpu_op_jmp_abs);
    SET(0x6C, "JMP", SID_ADDR_INDIRECT, 5, false, sid_cpu_op_jmp_ind);

    /* ORA */
    SET(0x09, "ORA", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_ora);
    SET(0x05, "ORA", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_ora);
    SET(0x15, "ORA", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_ora);
    SET(0x0D, "ORA", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_ora);
    SET(0x1D, "ORA", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_ora);
    SET(0x19, "ORA", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_ora);
    SET(0x01, "ORA", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_ora);
    SET(0x11, "ORA", SID_ADDR_INDIRECT_INDEXED, 5, true, sid_cpu_op_ora);

    /* AND */
    SET(0x29, "AND", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_and);
    SET(0x25, "AND", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_and);
    SET(0x35, "AND", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_and);
    SET(0x2D, "AND", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_and);
    SET(0x3D, "AND", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_and);
    SET(0x39, "AND", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_and);
    SET(0x21, "AND", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_and);
    SET(0x31, "AND", SID_ADDR_INDIRECT_INDEXED, 5, true, sid_cpu_op_and);

    /* EOR */
    SET(0x49, "EOR", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_eor);
    SET(0x45, "EOR", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_eor);
    SET(0x55, "EOR", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_eor);
    SET(0x4D, "EOR", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_eor);
    SET(0x5D, "EOR", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_eor);
    SET(0x59, "EOR", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_eor);
    SET(0x41, "EOR", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_eor);
    SET(0x51, "EOR", SID_ADDR_INDIRECT_INDEXED, 5, true, sid_cpu_op_eor);

    /* ADC */
    SET(0x69, "ADC", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_adc);
    SET(0x65, "ADC", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_adc);
    SET(0x75, "ADC", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_adc);
    SET(0x6D, "ADC", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_adc);
    SET(0x7D, "ADC", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_adc);
    SET(0x79, "ADC", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_adc);
    SET(0x61, "ADC", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_adc);
    SET(0x71, "ADC", SID_ADDR_INDIRECT_INDEXED, 5, true, sid_cpu_op_adc);

    /* SBC */
    SET(0xE9, "SBC", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_sbc);
    SET(0xE5, "SBC", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_sbc);
    SET(0xF5, "SBC", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_sbc);
    SET(0xED, "SBC", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_sbc);
    SET(0xFD, "SBC", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_sbc);
    SET(0xF9, "SBC", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_sbc);
    SET(0xE1, "SBC", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_sbc);
    SET(0xF1, "SBC", SID_ADDR_INDIRECT_INDEXED, 5, true, sid_cpu_op_sbc);

    /* CMP */
    SET(0xC9, "CMP", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_cmp);
    SET(0xC5, "CMP", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_cmp);
    SET(0xD5, "CMP", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_cmp);
    SET(0xCD, "CMP", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_cmp);
    SET(0xDD, "CMP", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_cmp);
    SET(0xD9, "CMP", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_cmp);
    SET(0xC1, "CMP", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_cmp);
    SET(0xD1, "CMP", SID_ADDR_INDIRECT_INDEXED, 5, true, sid_cpu_op_cmp);

    /* CPX */
    SET(0xE0, "CPX", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_cpx);
    SET(0xE4, "CPX", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_cpx);
    SET(0xEC, "CPX", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_cpx);

    /* CPY */
    SET(0xC0, "CPY", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_cpy);
    SET(0xC4, "CPY", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_cpy);
    SET(0xCC, "CPY", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_cpy);

    /* LDA */
    SET(0xA9, "LDA", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_lda);
    SET(0xA5, "LDA", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_lda);
    SET(0xB5, "LDA", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_lda);
    SET(0xAD, "LDA", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_lda);
    SET(0xBD, "LDA", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_lda);
    SET(0xB9, "LDA", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_lda);
    SET(0xA1, "LDA", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_lda);
    SET(0xB1, "LDA", SID_ADDR_INDIRECT_INDEXED, 5, true, sid_cpu_op_lda);

    /* LDX */
    SET(0xA2, "LDX", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_ldx);
    SET(0xA6, "LDX", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_ldx);
    SET(0xB6, "LDX", SID_ADDR_ZERO_PAGE_Y, 4, false, sid_cpu_op_ldx);
    SET(0xAE, "LDX", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_ldx);
    SET(0xBE, "LDX", SID_ADDR_ABSOLUTE_Y, 4, true, sid_cpu_op_ldx);

    /* LDY */
    SET(0xA0, "LDY", SID_ADDR_IMMEDIATE, 2, false, sid_cpu_op_ldy);
    SET(0xA4, "LDY", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_ldy);
    SET(0xB4, "LDY", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_ldy);
    SET(0xAC, "LDY", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_ldy);
    SET(0xBC, "LDY", SID_ADDR_ABSOLUTE_X, 4, true, sid_cpu_op_ldy);

    /* STA */
    SET(0x85, "STA", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_sta);
    SET(0x95, "STA", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_sta);
    SET(0x8D, "STA", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_sta);
    SET(0x9D, "STA", SID_ADDR_ABSOLUTE_X, 5, false, sid_cpu_op_sta);
    SET(0x99, "STA", SID_ADDR_ABSOLUTE_Y, 5, false, sid_cpu_op_sta);
    SET(0x81, "STA", SID_ADDR_INDEXED_INDIRECT, 6, false, sid_cpu_op_sta);
    SET(0x91, "STA", SID_ADDR_INDIRECT_INDEXED, 6, false, sid_cpu_op_sta);

    /* STX */
    SET(0x86, "STX", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_stx);
    SET(0x96, "STX", SID_ADDR_ZERO_PAGE_Y, 4, false, sid_cpu_op_stx);
    SET(0x8E, "STX", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_stx);

    /* STY */
    SET(0x84, "STY", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_sty);
    SET(0x94, "STY", SID_ADDR_ZERO_PAGE_X, 4, false, sid_cpu_op_sty);
    SET(0x8C, "STY", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_sty);

    /* BIT */
    SET(0x24, "BIT", SID_ADDR_ZERO_PAGE, 3, false, sid_cpu_op_bit);
    SET(0x2C, "BIT", SID_ADDR_ABSOLUTE, 4, false, sid_cpu_op_bit);

    /* INC */
    SET(0xE6, "INC", SID_ADDR_ZERO_PAGE, 5, false, sid_cpu_op_inc);
    SET(0xF6, "INC", SID_ADDR_ZERO_PAGE_X, 6, false, sid_cpu_op_inc);
    SET(0xEE, "INC", SID_ADDR_ABSOLUTE, 6, false, sid_cpu_op_inc);
    SET(0xFE, "INC", SID_ADDR_ABSOLUTE_X, 7, false, sid_cpu_op_inc);

    /* DEC */
    SET(0xC6, "DEC", SID_ADDR_ZERO_PAGE, 5, false, sid_cpu_op_dec);
    SET(0xD6, "DEC", SID_ADDR_ZERO_PAGE_X, 6, false, sid_cpu_op_dec);
    SET(0xCE, "DEC", SID_ADDR_ABSOLUTE, 6, false, sid_cpu_op_dec);
    SET(0xDE, "DEC", SID_ADDR_ABSOLUTE_X, 7, false, sid_cpu_op_dec);

    /* ASL */
    SET(0x0A, "ASL", SID_ADDR_ACCUMULATOR, 2, false, sid_cpu_op_asl_acc);
    SET(0x06, "ASL", SID_ADDR_ZERO_PAGE, 5, false, sid_cpu_op_asl_mem);
    SET(0x16, "ASL", SID_ADDR_ZERO_PAGE_X, 6, false, sid_cpu_op_asl_mem);
    SET(0x0E, "ASL", SID_ADDR_ABSOLUTE, 6, false, sid_cpu_op_asl_mem);
    SET(0x1E, "ASL", SID_ADDR_ABSOLUTE_X, 7, false, sid_cpu_op_asl_mem);

    /* LSR */
    SET(0x4A, "LSR", SID_ADDR_ACCUMULATOR, 2, false, sid_cpu_op_lsr_acc);
    SET(0x46, "LSR", SID_ADDR_ZERO_PAGE, 5, false, sid_cpu_op_lsr_mem);
    SET(0x56, "LSR", SID_ADDR_ZERO_PAGE_X, 6, false, sid_cpu_op_lsr_mem);
    SET(0x4E, "LSR", SID_ADDR_ABSOLUTE, 6, false, sid_cpu_op_lsr_mem);
    SET(0x5E, "LSR", SID_ADDR_ABSOLUTE_X, 7, false, sid_cpu_op_lsr_mem);

    /* ROL */
    SET(0x2A, "ROL", SID_ADDR_ACCUMULATOR, 2, false, sid_cpu_op_rol_acc);
    SET(0x26, "ROL", SID_ADDR_ZERO_PAGE, 5, false, sid_cpu_op_rol_mem);
    SET(0x36, "ROL", SID_ADDR_ZERO_PAGE_X, 6, false, sid_cpu_op_rol_mem);
    SET(0x2E, "ROL", SID_ADDR_ABSOLUTE, 6, false, sid_cpu_op_rol_mem);
    SET(0x3E, "ROL", SID_ADDR_ABSOLUTE_X, 7, false, sid_cpu_op_rol_mem);

    /* ROR */
    SET(0x6A, "ROR", SID_ADDR_ACCUMULATOR, 2, false, sid_cpu_op_ror_acc);
    SET(0x66, "ROR", SID_ADDR_ZERO_PAGE, 5, false, sid_cpu_op_ror_mem);
    SET(0x76, "ROR", SID_ADDR_ZERO_PAGE_X, 6, false, sid_cpu_op_ror_mem);
    SET(0x6E, "ROR", SID_ADDR_ABSOLUTE, 6, false, sid_cpu_op_ror_mem);
    SET(0x7E, "ROR", SID_ADDR_ABSOLUTE_X, 7, false, sid_cpu_op_ror_mem);

    /* Stack & flag operations */
    SET(0x08, "PHP", SID_ADDR_IMPLICIT, 3, false, sid_cpu_op_php);
    SET(0x48, "PHA", SID_ADDR_IMPLICIT, 3, false, sid_cpu_op_pha);
    SET(0x68, "PLA", SID_ADDR_IMPLICIT, 4, false, sid_cpu_op_pla);
    SET(0x28, "PLP", SID_ADDR_IMPLICIT, 4, false, sid_cpu_op_plp);

    SET(0x18, "CLC", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_clc);
    SET(0x38, "SEC", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_sec);
    SET(0x58, "CLI", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_cli);
    SET(0x78, "SEI", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_sei);
    SET(0xB8, "CLV", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_clv);
    SET(0xD8, "CLD", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_cld);
    SET(0xF8, "SED", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_sed);

    /* Register transfers */
    SET(0xAA, "TAX", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_tax);
    SET(0x8A, "TXA", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_txa);
    SET(0xA8, "TAY", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_tay);
    SET(0x98, "TYA", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_tya);
    SET(0xBA, "TSX", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_tsx);
    SET(0x9A, "TXS", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_txs);

    /* Increment / Decrement */
    SET(0xE8, "INX", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_inx);
    SET(0xC8, "INY", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_iny);
    SET(0xCA, "DEX", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_dex);
    SET(0x88, "DEY", SID_ADDR_IMPLICIT, 2, false, sid_cpu_op_dey);

#undef SET

    sid_cpu_opcode_table_initialised = true;
}

int sid_cpu_create(const struct sid_cpu_config *config, struct sid_cpu6510 **out_cpu)
{
    if (!config || !out_cpu || !config->memory) {
        return -1;
    }

    sid_cpu_init_opcodes();

    struct sid_cpu6510 *cpu = calloc(1, sizeof(*cpu));
    if (!cpu) {
        return -1;
    }

    cpu->config = *config;
    cpu->memory = config->memory;
    cpu->state.cycles = 0;
    cpu->port_interface = config->port_interface;
    cpu->port_input = 0xFFu;

    struct sid_memory_callbacks ddr_callbacks = {
        .read = sid_cpu_port_read_ddr,
        .write = sid_cpu_port_write_ddr,
        .context = cpu,
    };
    struct sid_memory_callbacks data_callbacks = {
        .read = sid_cpu_port_read_data,
        .write = sid_cpu_port_write_data,
        .context = cpu,
    };

    if (sid_memory_map_callbacks(cpu->memory, 0x0000u, 0x0000u, &ddr_callbacks) != 0 ||
        sid_memory_map_callbacks(cpu->memory, 0x0001u, 0x0001u, &data_callbacks) != 0) {
        sid_memory_unmap(cpu->memory, 0x0000u, 0x0000u);
        free(cpu);
        return -1;
    }

    cpu->port_callbacks_installed = true;

    sid_cpu_reset(cpu);

    *out_cpu = cpu;
    return 0;
}

void sid_cpu_destroy(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return;
    }
    if (cpu->port_callbacks_installed && cpu->memory) {
        sid_memory_unmap(cpu->memory, 0x0000u, 0x0000u);
        sid_memory_unmap(cpu->memory, 0x0001u, 0x0001u);
    }
    free(cpu);
}

void sid_cpu_reset(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return;
    }

    uint8_t low = sid_cpu_read_byte(cpu, 0xFFFC);
    uint8_t high = sid_cpu_read_byte(cpu, 0xFFFD);
    cpu->state.pc = (uint16_t)((uint16_t)high << 8) | low;
    cpu->state.a = 0;
    cpu->state.x = 0;
    cpu->state.y = 0;
    cpu->state.sp = 0xFD;
    cpu->state.status = SID_CPU_FLAG_INTERRUPT | SID_CPU_FLAG_UNUSED;
    cpu->state.cycles = 0;
    cpu->irq_line = false;
    cpu->irq_pending = false;
    cpu->nmi_line = false;
    cpu->nmi_pending = false;
    cpu->port_ddr = 0x2Fu;
    cpu->port_data = 0x37u;
    sid_cpu_port_refresh(cpu, true);
}

static uint32_t sid_cpu_execute_opcode(struct sid_cpu6510 *cpu, const struct sid_cpu_opcode *descriptor)
{
    if (!descriptor || !descriptor->executor) {
        return 0;
    }
    return descriptor->executor(cpu, descriptor);
}

void sid_cpu_step(struct sid_cpu6510 *cpu, uint32_t cycles)
{
    if (!cpu || cycles == 0) {
        return;
    }

    uint32_t remaining = cycles;

    while (remaining > 0) {
        uint32_t consumed = sid_cpu_execute_instruction(cpu);
        cpu->state.cycles += consumed;

        if (consumed >= remaining) {
            remaining = 0;
        } else {
            remaining -= consumed;
        }
    }
}

uint32_t sid_cpu_step_instruction(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return 0;
    }
    uint32_t consumed = sid_cpu_execute_instruction(cpu);
    cpu->state.cycles += consumed;
    return consumed;
}

void sid_cpu_get_state(const struct sid_cpu6510 *cpu, struct sid_cpu_state *out_state)
{
    if (!cpu || !out_state) {
        return;
    }
    *out_state = cpu->state;
}

void sid_cpu_set_state(struct sid_cpu6510 *cpu, const struct sid_cpu_state *state)
{
    if (!cpu || !state) {
        return;
    }
    cpu->state = *state;
}

struct sid_memory_bus *sid_cpu_memory(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return NULL;
    }
    return cpu->memory;
}

void sid_cpu_request_irq(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return;
    }
    cpu->irq_line = true;
    cpu->irq_pending = true;
}

void sid_cpu_clear_irq(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return;
    }
    cpu->irq_line = false;
    if (!cpu->irq_line) {
        cpu->irq_pending = false;
    }
}

void sid_cpu_trigger_nmi(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return;
    }
    cpu->nmi_line = true;
    cpu->nmi_pending = true;
}

void sid_cpu_clear_nmi(struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return;
    }
    cpu->nmi_line = false;
    cpu->nmi_pending = false;
}

void sid_cpu_set_port_input(struct sid_cpu6510 *cpu, uint8_t value)
{
    if (!cpu) {
        return;
    }
    cpu->port_input = value;
    sid_cpu_port_refresh(cpu, false);
}

uint8_t sid_cpu_port_data(const struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return 0xFFu;
    }
    return cpu->port_data;
}

uint8_t sid_cpu_port_direction(const struct sid_cpu6510 *cpu)
{
    if (!cpu) {
        return 0x00u;
    }
    return cpu->port_ddr;
}
