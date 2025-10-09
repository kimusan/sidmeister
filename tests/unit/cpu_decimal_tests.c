#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>

#include "sidmeister/cpu_6510.h"
#include "sidmeister/memory.h"

#define ASSERT_EQ_UINT8(msg, expected, actual)                                                     \
    do {                                                                                           \
        if ((uint8_t)(expected) != (uint8_t)(actual)) {                                            \
            fprintf(stderr, "%s: expected %u, got %u\n", (msg), (unsigned)(expected),          \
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

#define FLAG(state, flag) (((state).status & (flag)) != 0)

static int run_decimal_adc_tests(void)
{
    struct sid_memory_bus *memory = NULL;
    if (sid_memory_bus_create(&memory) != 0) {
        fprintf(stderr, "Failed to create memory bus\n");
        return 1;
    }

    struct sid_cpu6510 *cpu = NULL;
    struct sid_cpu_config cfg = {
        .memory = memory,
        .clock_hz = 1000000,
        .port_interface = NULL,
    };

    if (sid_cpu_create(&cfg, &cpu) != 0) {
        fprintf(stderr, "Failed to create CPU\n");
        sid_memory_bus_destroy(memory);
        return 1;
    }

    struct sid_cpu_state state;

    /* Test 1: 0x45 + 0x55 -> 0x00 with carry */
    sid_cpu_get_state(cpu, &state);
    state.pc = 0x0200;
    state.a = 0x45;
    state.status = (SID_CPU_FLAG_DECIMAL | SID_CPU_FLAG_UNUSED);
    sid_cpu_set_state(cpu, &state);
    sid_memory_write(memory, state.pc, 0x69); /* ADC #imm */
    sid_memory_write(memory, state.pc + 1, 0x55);

    sid_cpu_step_instruction(cpu);
    sid_cpu_get_state(cpu, &state);

    ASSERT_EQ_UINT8("ADC decimal result", 0x00, state.a);
    ASSERT_EQ_BOOL("ADC decimal carry", true, FLAG(state, SID_CPU_FLAG_CARRY));
    ASSERT_EQ_BOOL("ADC decimal zero", true, FLAG(state, SID_CPU_FLAG_ZERO));

    /* Test 2: 0x28 + 0x35 + carry -> 0x64 without overflow */
    sid_cpu_get_state(cpu, &state);
    state.pc = 0x0210;
    state.a = 0x28;
    state.status = SID_CPU_FLAG_DECIMAL | SID_CPU_FLAG_UNUSED | SID_CPU_FLAG_CARRY;
    sid_cpu_set_state(cpu, &state);
    sid_memory_write(memory, state.pc, 0x69);
    sid_memory_write(memory, state.pc + 1, 0x35);

    sid_cpu_step_instruction(cpu);
    sid_cpu_get_state(cpu, &state);

    ASSERT_EQ_UINT8("ADC decimal result 2", 0x64, state.a);
    ASSERT_EQ_BOOL("ADC decimal carry 2", false, FLAG(state, SID_CPU_FLAG_CARRY));
    ASSERT_EQ_BOOL("ADC decimal overflow 2", false, FLAG(state, SID_CPU_FLAG_OVERFLOW));

    sid_cpu_destroy(cpu);
    sid_memory_bus_destroy(memory);
    return 0;
}

static int run_decimal_sbc_tests(void)
{
    struct sid_memory_bus *memory = NULL;
    if (sid_memory_bus_create(&memory) != 0) {
        fprintf(stderr, "Failed to create memory bus\n");
        return 1;
    }

    struct sid_cpu6510 *cpu = NULL;
    struct sid_cpu_config cfg = {
        .memory = memory,
        .clock_hz = 1000000,
        .port_interface = NULL,
    };

    if (sid_cpu_create(&cfg, &cpu) != 0) {
        fprintf(stderr, "Failed to create CPU\n");
        sid_memory_bus_destroy(memory);
        return 1;
    }

    /* Test 1: 0x50 - 0x15 -> 0x35 with carry */
    struct sid_cpu_state state;
    sid_cpu_get_state(cpu, &state);
    state.pc = 0x0300;
    state.a = 0x50;
    state.status = SID_CPU_FLAG_DECIMAL | SID_CPU_FLAG_UNUSED | SID_CPU_FLAG_CARRY;
    sid_cpu_set_state(cpu, &state);
    sid_memory_write(memory, state.pc, 0xE9); /* SBC #imm */
    sid_memory_write(memory, state.pc + 1, 0x15);
    sid_cpu_step_instruction(cpu);
    sid_cpu_get_state(cpu, &state);
    ASSERT_EQ_UINT8("SBC decimal result", 0x35, state.a);
    ASSERT_EQ_BOOL("SBC decimal carry", true, FLAG(state, SID_CPU_FLAG_CARRY));

    /* Test 2: 0x40 - 0x50 -> 0x90 with borrow */
    sid_cpu_get_state(cpu, &state);
    state.pc = 0x0310;
    state.a = 0x40;
    state.status = SID_CPU_FLAG_DECIMAL | SID_CPU_FLAG_UNUSED | SID_CPU_FLAG_CARRY;
    sid_cpu_set_state(cpu, &state);
    sid_memory_write(memory, state.pc, 0xE9);
    sid_memory_write(memory, state.pc + 1, 0x50);
    sid_cpu_step_instruction(cpu);
    sid_cpu_get_state(cpu, &state);
    ASSERT_EQ_UINT8("SBC decimal result 2", 0x90, state.a);
    ASSERT_EQ_BOOL("SBC decimal carry 2", false, FLAG(state, SID_CPU_FLAG_CARRY));

    sid_cpu_destroy(cpu);
    sid_memory_bus_destroy(memory);
    return 0;
}

int main(void)
{
    if (run_decimal_adc_tests() != 0) {
        return 1;
    }
    if (run_decimal_sbc_tests() != 0) {
        return 1;
    }
    return 0;
}
