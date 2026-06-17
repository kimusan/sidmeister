#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sidmeister/memory.h"
#include "sidmeister/sid_chip.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SID_VOICE_COUNT 3
#define SID_REGISTER_COUNT 0x19
#define SID_PHASE_MASK 0xFFFFFFu
#define SID_TRIG_RESET_BIT 0x08u
#define SID_SAMPLE_FIFO_CAPACITY 8192
#define SID_SAMPLE_AVERAGE_MAX 4096

static const double sid_attack_times[16] = {
    0.002, 0.008, 0.016, 0.024,
    0.038, 0.057, 0.068, 0.080,
    0.100, 0.250, 0.500, 0.800,
    1.000, 3.000, 5.000, 8.000
};

static const double sid_decay_release_times[16] = {
    0.006, 0.024, 0.048, 0.072,
    0.114, 0.168, 0.204, 0.240,
    0.300, 0.750, 1.500, 2.400,
    3.000, 9.000, 15.000, 24.000
};

static const uint16_t sid_envelope_rate_table[16] = {
    9, 32, 63, 95,
    149, 220, 267, 312,
    391, 976, 1953, 3125,
    3906, 11719, 19531, 31250
};

static const uint8_t sid_envelope_exp_table[16] = {
    1, 1, 1, 1,
    1, 1, 1, 1,
    2, 2, 4, 8,
    16, 32, 64, 128
};

enum sid_envelope_state {
    SID_ENV_IDLE = 0,
    SID_ENV_ATTACK,
    SID_ENV_DECAY,
    SID_ENV_SUSTAIN,
    SID_ENV_RELEASE
};

struct sid_voice {
    uint16_t freq;
    uint16_t pulse_width;
    uint8_t control;
    uint8_t attack_decay;
    uint8_t sustain_release;

    uint32_t phase;
    uint32_t noise_lfsr;

    enum sid_envelope_state env_state;
    double env_level;
    double attack_inc;
    double decay_inc;
    double release_inc;
    double sustain_level;
    bool gate;
    bool prev_gate;
    double last_output;
    uint32_t sync_source_phase;
    uint16_t env_rate_counter;
    uint16_t env_rate_period;
    uint8_t env_exponential_counter;
    uint8_t env_exponential_period;
    uint8_t env_attack;
    uint8_t env_decay;
    uint8_t env_release;
};

struct sid_sidchip {
    struct sid_sidchip_config config;
    struct sid_memory_bus *memory;
    uint16_t base_address;

    uint8_t registers[SID_REGISTER_COUNT];

    struct sid_voice voices[SID_VOICE_COUNT];

    double clock_hz;
    double sample_rate;
    double cycles_per_sample;
    double sample_timer;
    double sample_accumulator;
    uint32_t sample_cycle_accumulator;

    float sample_fifo[SID_SAMPLE_FIFO_CAPACITY];
    size_t fifo_head;
    size_t fifo_tail;
    float last_sample;

    uint8_t filter_cutoff_lo;
    uint8_t filter_cutoff_hi;
    uint8_t filter_res_filt;
    uint8_t filter_mode_vol;
    double filter_f;
    double filter_q;
    double filter_lp_state;
    double filter_bp_state;
    double filter_hp_state;
};

static void sid_sidchip_reset_voices(struct sid_sidchip *sid);
static void sid_sidchip_update_rates(struct sid_sidchip *sid, struct sid_voice *voice);
static void sid_sidchip_push_sample(struct sid_sidchip *sid, float sample);
static bool sid_sidchip_fifo_empty(const struct sid_sidchip *sid);
static float sid_sidchip_fifo_pop(struct sid_sidchip *sid);
static void sid_sidchip_update_filter(struct sid_sidchip *sid);
static double sid_sidchip_process_filter(struct sid_sidchip *sid, double input);

static uint8_t sid_sidchip_memory_read(void *context, uint16_t address);
static void sid_sidchip_memory_write(void *context, uint16_t address, uint8_t value);

static inline double sid_voice_attack_increment(double clock_hz, uint8_t attack)
{
    double t = sid_attack_times[attack & 0x0F];
    if (t <= 0.0) {
        return 1.0;
    }
    return 1.0 / (t * clock_hz);
}

static inline double sid_voice_decay_release_increment(double clock_hz, uint8_t value)
{
    double t = sid_decay_release_times[value & 0x0F];
    if (t <= 0.0) {
        return 1.0;
    }
    return 1.0 / (t * clock_hz);
}

static double sid_voice_generate_wave(struct sid_sidchip *sid, size_t index)
{
    struct sid_voice *voice = &sid->voices[index];
    uint8_t control = voice->control;

    double sample = 0.0;
    double phase = (double)voice->phase / (double)(SID_PHASE_MASK + 1u);

    bool tri = (control & 0x10u) != 0;
    bool saw = (control & 0x20u) != 0;
    bool pulse = (control & 0x40u) != 0;
    bool noise = (control & 0x80u) != 0;
    bool ring = (control & 0x04u) != 0;

    struct sid_voice *sync_voice = &sid->voices[(index + SID_VOICE_COUNT - 1) % SID_VOICE_COUNT];
    bool ring_bit = (sync_voice->phase & 0x800000u) != 0;

    if (tri) {
        double value = phase < 0.5 ? phase * 2.0 : (1.0 - phase) * 2.0;
        if (ring && ring_bit) {
            value = 1.0 - value;
        }
        sample += value * 2.0 - 1.0;
    }

    if (saw) {
        sample += phase * 2.0 - 1.0;
    }

    if (pulse) {
        double pw = (double)(voice->pulse_width & 0x0FFFu) / 4096.0;
        if (pw <= 0.0) {
            pw = 1.0 / 4096.0;
        } else if (pw >= 1.0) {
            pw = 4095.0 / 4096.0;
        }
        sample += (phase < pw) ? 1.0 : -1.0;
    }

    if (noise) {
        /* Convert LFSR bits to noise output (-1..1) */
        uint32_t lfsr = voice->noise_lfsr;
        double value = ((double)lfsr / (double)0x7FFFFFu) * 2.0 - 1.0;
        sample += value;
    }

    /* If multiple waveforms selected, average */
    int selected = tri + saw + pulse + noise;
    if (selected == 0) {
        return 0.0;
    }
    sample /= selected;
    return sample;
}

static void sid_voice_update_envelope(struct sid_voice *voice)
{
    if (voice->env_state == SID_ENV_IDLE) {
        voice->env_level = 0.0;
        return;
    }

    if (voice->env_state == SID_ENV_SUSTAIN) {
        voice->env_level = voice->sustain_level;
        return;
    }

    uint8_t rate = voice->env_release;
    if (voice->env_state == SID_ENV_ATTACK) {
        rate = voice->env_attack;
    } else if (voice->env_state == SID_ENV_DECAY) {
        rate = voice->env_decay;
    }

    uint16_t period = sid_envelope_rate_table[rate & 0x0F];
    voice->env_rate_counter++;
    if (voice->env_rate_counter < period) {
        return;
    }
    voice->env_rate_counter = 0;

    if (voice->env_state == SID_ENV_ATTACK) {
        voice->env_level += 1.0 / 255.0;
        if (voice->env_level >= 1.0) {
            voice->env_level = 1.0;
            voice->env_state = SID_ENV_DECAY;
            voice->env_exponential_counter = 0;
        }
        return;
    }

    voice->env_exponential_counter++;
    uint8_t env_int = (uint8_t)(voice->env_level * 255.0 + 0.5);
    uint8_t exp_period = sid_envelope_exp_table[(env_int >> 4) & 0x0F];
    if (voice->env_exponential_counter < exp_period) {
        return;
    }
    voice->env_exponential_counter = 0;

    if (voice->env_state == SID_ENV_DECAY) {
        voice->env_level -= 1.0 / 255.0;
        if (voice->env_level <= voice->sustain_level) {
            voice->env_level = voice->sustain_level;
            voice->env_state = SID_ENV_SUSTAIN;
        }
    } else if (voice->env_state == SID_ENV_RELEASE) {
        voice->env_level -= 1.0 / 255.0;
        if (voice->env_level <= 0.0) {
            voice->env_level = 0.0;
            voice->env_state = SID_ENV_IDLE;
        }
    }
}

static void sid_voice_handle_gate(struct sid_voice *voice)
{
    bool gate = (voice->control & 0x01u) != 0;
    if (gate && !voice->prev_gate) {
        voice->env_state = SID_ENV_ATTACK;
        voice->phase = 0;
        voice->env_exponential_counter = 0;
    } else if (!gate && voice->prev_gate) {
        voice->env_state = SID_ENV_RELEASE;
    }
    voice->prev_gate = gate;
}

static void sid_voice_step(struct sid_sidchip *sid, size_t index)
{
    struct sid_voice *voice = &sid->voices[index];
    struct sid_voice *sync_voice = &sid->voices[(index + SID_VOICE_COUNT - 1) % SID_VOICE_COUNT];

    sid_voice_handle_gate(voice);

    uint32_t old_phase = voice->phase;

    if (voice->control & SID_TRIG_RESET_BIT) {
        /* Test bit freezes the oscillator at 0; LFSR is held reset. */
        voice->phase = 0;
        voice->noise_lfsr = 0x7FFFFF;
    } else {
        voice->phase = (old_phase + (uint32_t)voice->freq) & SID_PHASE_MASK;
    }

    if ((voice->control & 0x02u) != 0) {
        uint32_t src_phase = sync_voice->phase;
        uint32_t prev_src = voice->sync_source_phase;
        if (src_phase < prev_src) {
            voice->phase = 0;
        }
        voice->sync_source_phase = src_phase;
    } else {
        voice->sync_source_phase = sync_voice->phase;
    }

    /* Noise LFSR clocks when bit 19 of the phase accumulator transitions 0→1,
       matching the oscillator frequency rather than the CPU clock rate. */
    if ((voice->control & 0x80u) &&
        (voice->phase & 0x080000u) && !(old_phase & 0x080000u)) {
        uint32_t lfsr = voice->noise_lfsr;
        uint32_t bit23 = (lfsr >> 22) & 0x1;
        uint32_t bit18 = (lfsr >> 17) & 0x1;
        uint32_t next = (bit23 ^ bit18) & 0x1;
        lfsr = ((lfsr << 1) | next) & 0x7FFFFF;
        if (lfsr == 0) {
            lfsr = 0x7FFFFF;
        }
        voice->noise_lfsr = lfsr;
    }

    sid_voice_update_envelope(voice);

    double waveform = sid_voice_generate_wave(sid, index);
    double output = waveform * voice->env_level;

    voice->last_output = output;
}

static double sid_sidchip_mix_output(struct sid_sidchip *sid)
{
    double filtered_in = 0.0;
    double dry = 0.0;
    uint8_t filter_enable = sid->filter_res_filt & 0x07u;

    for (size_t i = 0; i < SID_VOICE_COUNT; ++i) {
        double sample = sid->voices[i].last_output;
        if (filter_enable & (1u << i)) {
            filtered_in += sample;
        } else {
            dry += sample;
        }
    }

    double filter_out = sid_sidchip_process_filter(sid, filtered_in);
    double mix = dry + filter_out;

    uint8_t volume = sid->filter_mode_vol & 0x0Fu;
    double vol_scale = (double)volume / 15.0;

    return (mix * vol_scale) / (double)SID_VOICE_COUNT;
}

static void sid_sidchip_push_sample(struct sid_sidchip *sid, float sample)
{
    size_t next_head = (sid->fifo_head + 1u) % SID_SAMPLE_FIFO_CAPACITY;
    if (next_head == sid->fifo_tail) {
        /* FIFO full, drop oldest */
        sid->fifo_tail = (sid->fifo_tail + 1u) % SID_SAMPLE_FIFO_CAPACITY;
    }
    sid->sample_fifo[sid->fifo_head] = sample;
    sid->fifo_head = next_head;
    sid->last_sample = sample;
}

static bool sid_sidchip_fifo_empty(const struct sid_sidchip *sid)
{
    return sid->fifo_head == sid->fifo_tail;
}

static float sid_sidchip_fifo_pop(struct sid_sidchip *sid)
{
    if (sid_sidchip_fifo_empty(sid)) {
        return sid->last_sample;
    }
    float sample = sid->sample_fifo[sid->fifo_tail];
    sid->fifo_tail = (sid->fifo_tail + 1u) % SID_SAMPLE_FIFO_CAPACITY;
    sid->last_sample = sample;
    return sample;
}

static uint8_t sid_sidchip_memory_read(void *context, uint16_t address)
{
    struct sid_sidchip *sid = context;
    uint16_t offset = address - sid->base_address;
    if (offset < SID_REGISTER_COUNT) {
        return sid_sidchip_read(sid, offset);
    }
    return 0xFFu;
}

static void sid_sidchip_memory_write(void *context, uint16_t address, uint8_t value)
{
    struct sid_sidchip *sid = context;
    uint16_t offset = address - sid->base_address;
    if (offset < SID_REGISTER_COUNT) {
        sid_sidchip_write(sid, offset, value);
    }
}

static void sid_sidchip_reset_voices(struct sid_sidchip *sid)
{
    for (size_t i = 0; i < SID_VOICE_COUNT; ++i) {
        struct sid_voice *voice = &sid->voices[i];
        memset(voice, 0, sizeof(*voice));
        voice->env_state = SID_ENV_IDLE;
        voice->noise_lfsr = 0x7FFFFF;
        voice->sync_source_phase = 0;
        voice->env_rate_counter = 0;
        voice->env_exponential_counter = 0;
        voice->env_level = 0.0;
        sid_sidchip_update_rates(sid, voice);
    }
}

static void sid_sidchip_update_rates(struct sid_sidchip *sid, struct sid_voice *voice)
{
    voice->attack_inc = sid_voice_attack_increment(sid->clock_hz, voice->attack_decay >> 4);
    voice->decay_inc = sid_voice_decay_release_increment(sid->clock_hz, voice->attack_decay & 0x0F);
    voice->release_inc = sid_voice_decay_release_increment(sid->clock_hz, voice->sustain_release & 0x0F);
    voice->sustain_level = ((voice->sustain_release >> 4) & 0x0F) / 15.0;
    voice->env_attack = (voice->attack_decay >> 4) & 0x0F;
    voice->env_decay = voice->attack_decay & 0x0F;
    voice->env_release = voice->sustain_release & 0x0F;
}

static void sid_sidchip_update_filter(struct sid_sidchip *sid)
{
    uint16_t cutoff = ((uint16_t)sid->filter_cutoff_hi << 3) | (sid->filter_cutoff_lo & 0x07u);
    if (cutoff == 0) {
        cutoff = 1;
    }

    double freq = (double)cutoff / 2047.0 * 12000.0 + 30.0;
    if (freq > sid->sample_rate * 0.48) {
        freq = sid->sample_rate * 0.48;
    }
    double f = 2.0 * sin(M_PI * freq / sid->sample_rate);
    if (f > 1.8) {
        f = 1.8;
    }
    sid->filter_f = f;

    uint8_t res = (sid->filter_res_filt >> 4) & 0x0Fu;
    sid->filter_q = 0.5 + ((15 - res) / 15.0) * 1.5;
}

static double sid_sidchip_process_filter(struct sid_sidchip *sid, double input)
{
    double hp = input - sid->filter_lp_state - sid->filter_q * sid->filter_bp_state;
    double bp = sid->filter_bp_state + sid->filter_f * hp;
    double lp = sid->filter_lp_state + sid->filter_f * bp;

    if (bp > 2.0) { bp = 2.0; } else if (bp < -2.0) { bp = -2.0; }
    if (lp > 2.0) { lp = 2.0; } else if (lp < -2.0) { lp = -2.0; }
    sid->filter_bp_state = bp;
    sid->filter_lp_state = lp;
    sid->filter_hp_state = hp;

    uint8_t mode = sid->filter_mode_vol >> 4;
    double out = 0.0;
    if (mode & 0x01u) { /* low-pass */
        out += lp;
    }
    if (mode & 0x02u) { /* band-pass */
        out += bp;
    }
    if (mode & 0x04u) { /* high-pass */
        out += hp;
    }

    if ((mode & 0x07u) == 0) {
        return input;
    }

    return out;
}

int sid_sidchip_create(const struct sid_sidchip_config *config, struct sid_sidchip **out_sid)
{
    if (!config || !config->memory || !out_sid) {
        return -1;
    }

    struct sid_sidchip *sid = calloc(1, sizeof(*sid));
    if (!sid) {
        return -1;
    }

    sid->config = *config;
    sid->memory = config->memory;
    sid->base_address = config->base_address ? config->base_address : 0xD400u;
    sid->sample_timer = 0.0;
    sid->sample_accumulator = 0.0;
    sid->sample_cycle_accumulator = 0;
    sid->sample_accumulator = 0.0;
    sid->sample_cycle_accumulator = 0;
    sid->last_sample = 0.0f;
    sid_sidchip_set_clock(sid,
                          config->clock_hz ? config->clock_hz : 985248u,
                          config->sample_rate ? config->sample_rate : 44100u);

    sid_sidchip_reset_voices(sid);
    memset(sid->registers, 0, sizeof(sid->registers));

    struct sid_memory_callbacks callbacks = {
        .read = sid_sidchip_memory_read,
        .write = sid_sidchip_memory_write,
        .context = sid,
    };

    if (sid_memory_map_callbacks(sid->memory,
                                 sid->base_address,
                                 (uint16_t)(sid->base_address + SID_REGISTER_COUNT - 1u),
                                 &callbacks) != 0) {
        free(sid);
        return -1;
    }

    *out_sid = sid;
    return 0;
}

void sid_sidchip_destroy(struct sid_sidchip *sid)
{
    if (!sid) {
        return;
    }
    free(sid);
}

void sid_sidchip_reset(struct sid_sidchip *sid)
{
    if (!sid) {
        return;
    }
    memset(sid->registers, 0, sizeof(sid->registers));
    sid_sidchip_reset_voices(sid);
    sid->fifo_head = sid->fifo_tail = 0;
    sid->sample_timer = 0.0;
    sid->last_sample = 0.0f;
    sid->filter_cutoff_lo = 0;
    sid->filter_cutoff_hi = 0;
    sid->filter_res_filt = 0;
    sid->filter_mode_vol = 0;
    sid->filter_lp_state = 0.0;
    sid->filter_bp_state = 0.0;
    sid->filter_hp_state = 0.0;
    sid_sidchip_update_filter(sid);
}

void sid_sidchip_set_clock(struct sid_sidchip *sid, uint32_t clock_hz, uint32_t sample_rate)
{
    if (!sid || clock_hz == 0 || sample_rate == 0) {
        return;
    }
    sid->clock_hz = (double)clock_hz;
    sid->sample_rate = (double)sample_rate;
    sid->cycles_per_sample = sid->clock_hz / sid->sample_rate;
    sid_sidchip_update_filter(sid);
}

void sid_sidchip_clock(struct sid_sidchip *sid, uint32_t cycles)
{
    if (!sid || cycles == 0) {
        return;
    }

    for (uint32_t i = 0; i < cycles; ++i) {
        for (size_t v = 0; v < SID_VOICE_COUNT; ++v) {
            sid_voice_step(sid, v);
        }

        double sample_value = sid_sidchip_mix_output(sid);
        sid->sample_accumulator += sample_value;
        sid->sample_cycle_accumulator++;
        sid->sample_timer += 1.0;

        while (sid->sample_timer >= sid->cycles_per_sample) {
            double averaged = sample_value;
            if (sid->sample_cycle_accumulator > 0) {
                averaged = sid->sample_accumulator / (double)sid->sample_cycle_accumulator;
            }
            if (averaged > 1.0) {
                averaged = 1.0;
            } else if (averaged < -1.0) {
                averaged = -1.0;
            }
            sid_sidchip_push_sample(sid, (float)averaged);
            sid->sample_timer -= sid->cycles_per_sample;
            sid->sample_accumulator = 0.0;
            sid->sample_cycle_accumulator = 0;
        }
    }
}

size_t sid_sidchip_render(struct sid_sidchip *sid, float *output, size_t frames, size_t channels)
{
    if (!sid || !output || frames == 0) {
        return 0;
    }
    if (channels == 0) {
        channels = 1;
    }

    for (size_t frame = 0; frame < frames; ++frame) {
        float sample = sid_sidchip_fifo_pop(sid);
        for (size_t ch = 0; ch < channels; ++ch) {
            output[frame * channels + ch] = sample;
        }
    }

    return frames;
}

uint8_t sid_sidchip_read(struct sid_sidchip *sid, uint16_t address)
{
    if (!sid) {
        return 0xFFu;
    }
    uint8_t offset = (uint8_t)(address & 0x1Fu);
    if (offset < SID_REGISTER_COUNT) {
        return sid->registers[offset];
    }
    return 0xFFu;
}

void sid_sidchip_write(struct sid_sidchip *sid, uint16_t address, uint8_t value)
{
    if (!sid) {
        return;
    }
    uint8_t offset = (uint8_t)(address & 0x1Fu);
    if (offset >= SID_REGISTER_COUNT) {
        return;
    }
    uint8_t orig_offset = offset;
    sid->registers[offset] = value;

    size_t voice_index = 0;
    struct sid_voice *voice = NULL;

    if (offset <= 0x06) {
        voice_index = 0;
    } else if (offset <= 0x0D) {
        voice_index = 1;
        offset -= 0x07;
    } else if (offset <= 0x14) {
        voice_index = 2;
        offset -= 0x0E;
    }

    if (voice_index < SID_VOICE_COUNT) {
        voice = &sid->voices[voice_index];
    }

    switch (offset) {
    case 0x00:
        if (voice) {
            voice->freq = (voice->freq & 0xFF00u) | value;
        }
        break;
    case 0x01:
        if (voice) {
            voice->freq = (voice->freq & 0x00FFu) | ((uint16_t)value << 8);
        }
        break;
    case 0x02:
        if (voice) {
            voice->pulse_width = (voice->pulse_width & 0x0F00u) | value;
        }
        break;
    case 0x03:
        if (voice) {
            voice->pulse_width = (voice->pulse_width & 0x00FFu) | (((uint16_t)value & 0x0Fu) << 8);
        }
        break;
    case 0x04:
        if (voice) {
            voice->control = value;
        }
        break;
    case 0x05:
        if (voice) {
            voice->attack_decay = value;
            sid_sidchip_update_rates(sid, voice);
        }
        break;
    case 0x06:
        if (voice) {
            voice->sustain_release = value;
            sid_sidchip_update_rates(sid, voice);
        }
        break;
    case 0x15:
    case 0x16:
    case 0x17:
        /* handled below using orig_offset */
        break;
    default:
        break;
    }

    switch (orig_offset) {
    case 0x15:
        sid->filter_cutoff_lo = value;
        sid_sidchip_update_filter(sid);
        break;
    case 0x16:
        sid->filter_cutoff_hi = value;
        sid_sidchip_update_filter(sid);
        break;
    case 0x17:
        sid->filter_res_filt = value;
        sid_sidchip_update_filter(sid);
        break;
    case 0x18:
        sid->filter_mode_vol = value;
        break;
    default:
        break;
    }
}

void sid_sidchip_levels(struct sid_sidchip *sid, double *voices, size_t count, double *mix_output)
{
    if (!sid) {
        if (voices) {
            for (size_t i = 0; i < count; ++i) {
                voices[i] = 0.0;
            }
        }
        if (mix_output) {
            *mix_output = 0.0;
        }
        return;
    }

    size_t limit = count;
    if (limit > SID_VOICE_COUNT) {
        limit = SID_VOICE_COUNT;
    }

    if (voices) {
        for (size_t i = 0; i < limit; ++i) {
            voices[i] = sid->voices[i].last_output;
        }
        for (size_t i = limit; i < count; ++i) {
            voices[i] = 0.0;
        }
    }

    if (mix_output) {
        *mix_output = sid->last_sample;
    }
}
