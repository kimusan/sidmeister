#ifndef SIDMEISTER_EXECUTION_CONTEXT_H
#define SIDMEISTER_EXECUTION_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sid_execution_context;
struct sid_memory_bus;
struct sid_cpu6510;
struct sid_cia;
struct sid_sidchip;
struct sid_cpu_state;

typedef void (*sid_execution_trace_fn)(void *context,
                                       uint16_t pc,
                                       uint8_t opcode,
                                       const struct sid_cpu_state *state,
                                       uint32_t cycles_consumed);

struct sid_execution_config {
    struct sid_memory_bus *memory;
    struct sid_cpu6510 *cpu;
    struct sid_cia *cia1;
    struct sid_cia *cia2;
    struct sid_sidchip *sid;
    uint32_t clock_hz;
    uint32_t sample_rate;
    double frames_per_second;
    sid_execution_trace_fn trace_callback;
    void *trace_context;
};

int sid_execution_create(const struct sid_execution_config *config, struct sid_execution_context **out_ctx);
void sid_execution_destroy(struct sid_execution_context *ctx);

void sid_execution_reset(struct sid_execution_context *ctx);
int sid_execution_run_frame(struct sid_execution_context *ctx, float *output, size_t frames);
int sid_execution_step_cycles(struct sid_execution_context *ctx, uint32_t cycles);
uint32_t sid_execution_step_instruction(struct sid_execution_context *ctx);
void sid_execution_set_clock(struct sid_execution_context *ctx, uint32_t clock_hz);
void sid_execution_set_frame_rate(struct sid_execution_context *ctx, double frames_per_second);
void sid_execution_request_nmi(struct sid_execution_context *ctx);
void sid_execution_clear_nmi(struct sid_execution_context *ctx);
void sid_execution_set_trace(struct sid_execution_context *ctx, sid_execution_trace_fn callback, void *context);
uint64_t sid_execution_total_cycles(const struct sid_execution_context *ctx);
double sid_execution_cycles_per_second(const struct sid_execution_context *ctx);

#ifdef __cplusplus
}
#endif

#endif /* SIDMEISTER_EXECUTION_CONTEXT_H */
