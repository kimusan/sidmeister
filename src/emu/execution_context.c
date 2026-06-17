#define _POSIX_C_SOURCE 199309L

#include <stdbool.h>
#include <stdlib.h>
#include <time.h>

#include "sidmeister/cia.h"
#include "sidmeister/cpu_6510.h"
#include "sidmeister/execution_context.h"
#include "sidmeister/memory.h"
#include "sidmeister/sid_chip.h"

struct sid_execution_context {
    struct sid_execution_config config;
    double frames_per_second;
    double cycles_per_frame;
    double frame_cycle_accumulator;
    uint64_t total_cycles;
    uint64_t monitor_cycles_accumulated;
    uint64_t monitor_last_ns;
    double cycles_per_second;
    sid_execution_trace_fn trace_callback;
    void *trace_context;
    /* CIA2 drives /NMI (edge-triggered).  Track previous pending state so we
       only fire once per rising edge, not once per instruction cycle. */
    bool cia2_nmi_line;

    /* VIC raster interrupt: fires once per frame (50/60 Hz).
       $D01A bit 0 enables it; $D019 bit 0 is the status/ack register. */
    bool vic_irq_pending;
    uint32_t vic_cycle_acc;
    uint32_t vic_cycles_per_frame;
};

static uint64_t sid_execution_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void sid_execution_update_cycles(struct sid_execution_context *ctx, uint32_t cycles)
{
    if (!ctx || cycles == 0) {
        return;
    }

    ctx->total_cycles += cycles;
    ctx->monitor_cycles_accumulated += cycles;

    uint64_t now = sid_execution_now_ns();
    if (now == 0) {
        return;
    }

    if (ctx->monitor_last_ns == 0) {
        ctx->monitor_last_ns = now;
        return;
    }

    uint64_t delta = now - ctx->monitor_last_ns;
    if (delta < 50000000ull) { /* ~50 ms window */
        return;
    }

    double seconds = (double)delta / 1000000000.0;
    if (seconds <= 0.0) {
        ctx->monitor_last_ns = now;
        ctx->monitor_cycles_accumulated = 0;
        return;
    }

    ctx->cycles_per_second = (double)ctx->monitor_cycles_accumulated / seconds;
    ctx->monitor_cycles_accumulated = 0;
    ctx->monitor_last_ns = now;
}

static void sid_execution_refresh_derived(struct sid_execution_context *ctx)
{
    if (!ctx) {
        return;
    }
    double fps = ctx->frames_per_second;
    if (fps <= 0.0) {
        fps = 50.0;
    }
    ctx->frames_per_second = fps;
    if (ctx->config.clock_hz == 0) {
        ctx->cycles_per_frame = 0.0;
        ctx->vic_cycles_per_frame = 0;
    } else {
        ctx->cycles_per_frame = (double)ctx->config.clock_hz / ctx->frames_per_second;
        ctx->vic_cycles_per_frame = (uint32_t)(ctx->cycles_per_frame);
        if (ctx->vic_cycles_per_frame == 0) {
            ctx->vic_cycles_per_frame = 1;
        }
    }
}

int sid_execution_create(const struct sid_execution_config *config, struct sid_execution_context **out_ctx)
{
    if (!config || !out_ctx) {
        return -1;
    }

    struct sid_execution_context *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return -1;
    }

    ctx->config = *config;
    ctx->frames_per_second = (config->frames_per_second > 0.0) ? config->frames_per_second : 50.0;
    ctx->trace_callback = config->trace_callback;
    ctx->trace_context = config->trace_context;
    sid_execution_refresh_derived(ctx);
    *out_ctx = ctx;
    return 0;
}

void sid_execution_destroy(struct sid_execution_context *ctx)
{
    if (!ctx) {
        return;
    }
    free(ctx);
}

void sid_execution_reset(struct sid_execution_context *ctx)
{
    if (!ctx) {
        return;
    }

    if (ctx->config.cpu) {
        sid_cpu_reset(ctx->config.cpu);
    }
    if (ctx->config.cia1) {
        sid_cia_reset(ctx->config.cia1);
    }
    if (ctx->config.cia2) {
        sid_cia_reset(ctx->config.cia2);
    }
    if (ctx->config.sid) {
        sid_sidchip_reset(ctx->config.sid);
    }

    ctx->total_cycles = 0;
    ctx->monitor_cycles_accumulated = 0;
    ctx->monitor_last_ns = 0;
    ctx->cycles_per_second = 0.0;
    ctx->frame_cycle_accumulator = 0.0;
    ctx->cia2_nmi_line = false;
    ctx->vic_irq_pending = false;
    ctx->vic_cycle_acc = 0;
}

uint32_t sid_execution_step_instruction(struct sid_execution_context *ctx)
{
    if (!ctx || !ctx->config.cpu) {
        return 0;
    }

    bool emit_trace = ctx->trace_callback != NULL;
    uint16_t trace_pc = 0;
    uint8_t trace_opcode = 0;

    if (emit_trace) {
        struct sid_cpu_state before;
        sid_cpu_get_state(ctx->config.cpu, &before);
        trace_pc = before.pc;
        if (ctx->config.memory) {
            trace_opcode = sid_memory_read(ctx->config.memory, trace_pc);
        }
    }

    uint32_t consumed = sid_cpu_step_instruction(ctx->config.cpu);
    if (consumed == 0) {
        return 0;
    }

    if (ctx->config.cia1) {
        sid_cia_step(ctx->config.cia1, consumed);
    }
    if (ctx->config.cia2) {
        sid_cia_step(ctx->config.cia2, consumed);
    }
    if (ctx->config.sid) {
        sid_sidchip_clock(ctx->config.sid, consumed);
    }

    bool irq_active = false;
    if (ctx->config.cia1 && sid_cia_irq_pending(ctx->config.cia1)) {
        irq_active = true;
    }

    /* VIC raster → /IRQ.  Advance the frame counter; fire when the raster
       period elapses and $D01A bit 0 is set.  Pending stays high until the
       handler clears $D019 bit 0 (write-1-to-clear on real hardware; here
       we check the RAM copy). */
    if (ctx->vic_cycles_per_frame > 0) {
        ctx->vic_cycle_acc += consumed;
        if (ctx->vic_cycle_acc >= ctx->vic_cycles_per_frame) {
            ctx->vic_cycle_acc -= ctx->vic_cycles_per_frame;
            uint8_t d01a = ctx->config.memory
                ? sid_memory_read(ctx->config.memory, 0xD01Au) : 0u;
            if ((d01a & 0x01u) && !ctx->vic_irq_pending) {
                ctx->vic_irq_pending = true;
                /* Write the raster IRQ status into the VIC status register
                   in RAM so the handler's ASL/STA $D019 ack is detected. */
                if (ctx->config.memory) {
                    sid_memory_write(ctx->config.memory, 0xD019u, 0x81u);
                }
            }
        }
    }
    if (ctx->vic_irq_pending) {
        uint8_t d019 = ctx->config.memory
            ? sid_memory_read(ctx->config.memory, 0xD019u) : 0x01u;
        if (d019 & 0x01u) {
            irq_active = true;
        } else {
            ctx->vic_irq_pending = false;
        }
    }

    /* CIA1 + VIC → /IRQ (level-triggered). */
    if (irq_active) {
        sid_cpu_request_irq(ctx->config.cpu);
    } else {
        sid_cpu_clear_irq(ctx->config.cpu);
    }

    /* CIA2 → /NMI (edge-triggered on real hardware).  Fire once on the
       rising edge of the CIA2 interrupt signal; do not re-fire while the
       line stays high.  The NMI handler is expected to read $DD0D to
       clear CIA2's interrupt_status and let the line fall before the
       next timer underflow raises it again. */
    bool cia2_active = ctx->config.cia2 && sid_cia_irq_pending(ctx->config.cia2);
    if (cia2_active && !ctx->cia2_nmi_line) {
        sid_execution_request_nmi(ctx);
    }
    ctx->cia2_nmi_line = cia2_active;

    sid_execution_update_cycles(ctx, consumed);

    if (emit_trace) {
        struct sid_cpu_state state;
        sid_cpu_get_state(ctx->config.cpu, &state);
        ctx->trace_callback(ctx->trace_context, trace_pc, trace_opcode, &state, consumed);
    }

    return consumed;
}

int sid_execution_step_cycles(struct sid_execution_context *ctx, uint32_t cycles)
{
    if (!ctx || !ctx->config.cpu || cycles == 0) {
        return -1;
    }

    uint32_t remaining = cycles;

    while (remaining > 0) {
        uint32_t consumed = sid_execution_step_instruction(ctx);
        if (consumed == 0) {
            break;
        }

        if (consumed >= remaining) {
            remaining = 0;
        } else {
            remaining -= consumed;
        }
    }

    return 0;
}

int sid_execution_run_frame(struct sid_execution_context *ctx, float *output, size_t frames)
{
    if (!ctx) {
        return -1;
    }

    if (ctx->cycles_per_frame <= 0.0 || ctx->config.clock_hz == 0) {
        return sid_execution_step_cycles(ctx, ctx->config.clock_hz);
    }

    double target = ctx->frame_cycle_accumulator + ctx->cycles_per_frame;
    uint32_t frame_cycles = (uint32_t)(target);
    ctx->frame_cycle_accumulator = target - (double)frame_cycles;

    if (frame_cycles == 0) {
        frame_cycles = (uint32_t)ctx->cycles_per_frame;
    }

    sid_execution_step_cycles(ctx, frame_cycles);

    if (output && frames > 0 && ctx->config.sid) {
        sid_sidchip_render(ctx->config.sid, output, frames, 1);
    }

    return 0;
}

void sid_execution_set_clock(struct sid_execution_context *ctx, uint32_t clock_hz)
{
    if (!ctx) {
        return;
    }
    ctx->config.clock_hz = clock_hz;
    sid_execution_refresh_derived(ctx);
}

void sid_execution_set_frame_rate(struct sid_execution_context *ctx, double frames_per_second)
{
    if (!ctx) {
        return;
    }
    ctx->frames_per_second = frames_per_second;
    sid_execution_refresh_derived(ctx);
}

void sid_execution_request_nmi(struct sid_execution_context *ctx)
{
    if (!ctx || !ctx->config.cpu) {
        return;
    }
    sid_cpu_trigger_nmi(ctx->config.cpu);
}

void sid_execution_clear_nmi(struct sid_execution_context *ctx)
{
    if (!ctx || !ctx->config.cpu) {
        return;
    }
    sid_cpu_clear_nmi(ctx->config.cpu);
}

void sid_execution_set_trace(struct sid_execution_context *ctx, sid_execution_trace_fn callback, void *context)
{
    if (!ctx) {
        return;
    }
    ctx->trace_callback = callback;
    ctx->trace_context = context;
}

uint64_t sid_execution_total_cycles(const struct sid_execution_context *ctx)
{
    if (!ctx) {
        return 0;
    }
    return ctx->total_cycles;
}

double sid_execution_cycles_per_second(const struct sid_execution_context *ctx)
{
    if (!ctx) {
        return 0.0;
    }
    return ctx->cycles_per_second;
}
