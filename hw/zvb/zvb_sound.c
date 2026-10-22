/*
 * SPDX-FileCopyrightText: 2025-2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include "hw/zvb/zvb_sound.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SOUND_NOISE_SEED                 (0x8898)
#define SOUND_VOICE_MUTE                 (0x80)
#define SOUND_CHANNEL_MUTE_LEFT          (0x40)
#define SOUND_CHANNEL_MUTE_RIGHT         (0x80)
#define SOUND_CHANNEL_MUTE_BOTH          (0xc0)
#define SOUND_SAMPLE_ROUTE               (0x80)
#define SOUND_SAMPLE_READY_CLOCK         (1132)
#define SOUND_MIX_CAPTURE_CLOCK          (1133)
#define SOUND_SAMPLE_PERIOD_CLOCKS       (1134)
#define SOUND_FIFO_IRQ_ENABLE            (8)
#define SOUND_FIFO_PIPELINE_END          (4)
#define SOUND_PCM_ZERO                   (32768)
#define SOUND_PCM_MAX                    (65535)
#define SOUND_MIX_FULL_SCALE             (0x7fff8)
#define SOUND_MIX_SHIFT                  (3)
#define SOUND_NOISE_BITS                 (16)
#define SOUND_NOISE_JUMP_BITS            (11)
#define SOUND_NOISE_NIBBLE_BITS          (4)
#define SOUND_NOISE_NIBBLE_COUNT         (SOUND_NOISE_BITS / SOUND_NOISE_NIBBLE_BITS)
#define SOUND_NOISE_NIBBLE_VALUES        (1u << SOUND_NOISE_NIBBLE_BITS)
#define SOUND_NOISE_NIBBLE_MASK          (SOUND_NOISE_NIBBLE_VALUES - 1u)
#define SOUND_VOICE_PIPELINE_CLOCKS      (2)

_Static_assert(SOUND_SAMPLE_READY_CLOCK < (1u << SOUND_NOISE_JUMP_BITS),
               "Noise jumps must cover the interval between samples");

#define BIT(i)  (1 << (i))

/* Sine quarter-wave ROM: 65 entries from the centre to the positive peak. */
static uint16_t sine_rom[65];

/* Nibble lookups preserve exact linear noise transforms between samples. */
static uint16_t noise_nibbles[SOUND_NOISE_JUMP_BITS][SOUND_NOISE_NIBBLE_COUNT][SOUND_NOISE_NIBBLE_VALUES];

static uint16_t noise_clock(uint16_t state)
{
    const uint16_t feedback = (state ^ (state >> 2) ^
                               (state >> 3) ^ (state >> 5)) & 1;
    return (state >> 1) | (feedback << (SOUND_NOISE_BITS - 1));
}

static uint16_t noise_transform(uint16_t state, const uint16_t* transform)
{
    uint16_t result = 0;
    for (unsigned bit = 0; state != 0; bit++) {
        if (state & 1) {
            result ^= transform[bit];
        }
        state >>= 1;
    }
    return result;
}

static void noise_jump_init(void)
{
    uint16_t noise_jump[SOUND_NOISE_JUMP_BITS][SOUND_NOISE_BITS];
    for (unsigned bit = 0; bit < SOUND_NOISE_BITS; bit++) {
        noise_jump[0][bit] = noise_clock(1u << bit);
    }
    for (unsigned power = 1; power < SOUND_NOISE_JUMP_BITS; power++) {
        for (unsigned bit = 0; bit < SOUND_NOISE_BITS; bit++) {
            noise_jump[power][bit] = noise_transform(noise_jump[power - 1][bit],
                                                   noise_jump[power - 1]);
        }
    }
    for (uint32_t power = 0; power < SOUND_NOISE_JUMP_BITS; power++) {
        for (uint32_t chunk = 0; chunk < SOUND_NOISE_NIBBLE_COUNT; chunk++) {
            for (uint32_t value = 0; value < SOUND_NOISE_NIBBLE_VALUES; value++) {
                noise_nibbles[power][chunk][value] =
                    noise_transform(value << (chunk * SOUND_NOISE_NIBBLE_BITS), noise_jump[power]);
            }
        }
    }
}

static uint16_t noise_advance(uint16_t state, uint32_t clocks)
{
    for (unsigned power = 0; clocks != 0; power++) {
        if (clocks & 1) {
            state = noise_nibbles[power][0][state & SOUND_NOISE_NIBBLE_MASK] ^
                    noise_nibbles[power][1][(state >> SOUND_NOISE_NIBBLE_BITS) & SOUND_NOISE_NIBBLE_MASK] ^
                    noise_nibbles[power][2][(state >> (2 * SOUND_NOISE_NIBBLE_BITS)) & SOUND_NOISE_NIBBLE_MASK] ^
                    noise_nibbles[power][3][state >> (3 * SOUND_NOISE_NIBBLE_BITS)];
        }
        clocks >>= 1;
    }
    return state;
}

static void sine_rom_init(void)
{
    for (int i = 0; i <= 64; i++) {
        const double value = 32768.0 + 32767.0 * sin((M_PI / 2.0) * i / 64.0);
        sine_rom[i] = (uint16_t)(value + 0.5);
    }
}

void zvb_sound_init(zvb_sound_t* sound)
{
    assert(sound);
    memset(sound, 0, sizeof(*sound));
    sound->lfsr = SOUND_NOISE_SEED;
    sound->settle_clocks = SOUND_VOICE_PIPELINE_CLOCKS;
    noise_jump_init();
    sine_rom_init();
    sound->master_volume = SOUND_CHANNEL_MUTE_BOTH;
    zvb_sound_reset(sound);
}


void zvb_sound_bind_output(zvb_sound_t* sound, void (*output)(void*, zvb_pcm_frame_t),
                           void (*output_reset)(void*), void* userdata)
{
    if (sound == NULL) {
        return;
    }
    sound->output = output;
    sound->output_reset = output_reset;
    sound->output_userdata = (output != NULL || output_reset != NULL) ? userdata : NULL;
}


void zvb_sound_reset(zvb_sound_t* sound)
{
    /* Master registers: both channels disabled, voice 0 selected */
    sound->enabled_voices = 0;
    sound->left_voices    = 0;
    sound->right_voices   = 0;
    sound->master_volume  = SOUND_CHANNEL_MUTE_BOTH;
    sound->env_counter    = 0;

    /* Voice registers. The frequency/waveform write latches are retained. */
    for (int i = 0; i < VOICE_COUNT; i++) {
        zvb_voice_t* voice = &sound->voices[i];
        voice->volume = 0;
        voice->volume_dis = false;
        voice->env_attack = 0;
        voice->env_decay = 0;
        voice->env_sustain = 0;
        voice->env_release = 0;
        voice->env_ena = false;
        voice->gate = false;
        voice->env_level = 0;
        voice->env_phase = ENV_RELEASE;
        voice->duty = 0;
        voice->wave = WAVE_SQUARE;
        voice->counter = 0;
        voice->frequency = 0;
        voice->decrementing = false;
        voice->need_reload = false;
        __atomic_store_n(&voice->output, 0, __ATOMIC_RELAXED);
    }

    /* The sample RAM keeps its contents across a reset, only the registers
     * and the play position are cleared. */
    zvb_sample_table_t* tbl = &sound->sample_table;
    tbl->wr = 0;
    tbl->pitch = 0x1000;
    tbl->loop_start = 0;
    tbl->loop_end = 0xff;
    tbl->volume = 0x7f;
    tbl->volume_dis = false;
    tbl->is_u8 = false;
    tbl->is_signed = false;
    tbl->loop = false;
    tbl->int_ena = false;
    tbl->int_pending = false;
    tbl->phase = 0;
    tbl->data_read = 0;
    __atomic_store_n(&tbl->output, 0, __ATOMIC_RELAXED);

    sound->sample_clock_counter = 0;
    sound->lfsr = SOUND_NOISE_SEED;
    sound->settle_clocks = SOUND_VOICE_PIPELINE_CLOCKS;
    sound->mix_state = 0;

    if (sound->output_reset != NULL) {
        sound->output_reset(sound->output_userdata);
    }
}


void zvb_sound_deinit(zvb_sound_t* sound)
{
    if (sound != NULL) {
        zvb_sound_bind_output(sound, NULL, NULL, NULL);
    }
}


/* ------------------------------------------------------------------ */
/*  Voices                                                             */
/* ------------------------------------------------------------------ */

/**
 * @brief Level of one sine sample, riding on the triangle's 17-bit counter.
 *
 * Bit 15 folds the top half of the ramp (the quarter read backwards) and the
 * descending half negates the amplitude about the centre, so a whole counter
 * round trip traces centre -> peak -> centre -> trough -> centre.
 */
static uint16_t voice_sine(uint32_t counter, bool decrementing)
{
    const uint32_t phase = (counter & 0x8000) ? ((~counter) & 0x7fff) : (counter & 0x7fff);
    const uint32_t segment = phase >> 9;
    const uint32_t fraction = phase & 0x1ff;
    const int32_t low = sine_rom[segment];
    const int32_t high = sine_rom[segment + 1];
    int32_t amplitude = low + (((high - low) * (int32_t)fraction) >> 9);
    amplitude -= SOUND_PCM_ZERO;
    return (uint16_t)(decrementing ? (SOUND_PCM_ZERO - amplitude)
                                   : (SOUND_PCM_ZERO + amplitude));
}


/**
 * @brief Advance one voice by one sample and store its scaled level.
 *
 * Mirrors SoundVoiceGen: the level comes from the current counter, then the
 * counter ramps (or becomes the noise value), and the staged frequency and
 * waveform are only swapped in at a safe point.
 */
static void voice_sample(zvb_voice_t* voice, uint16_t lfsr, bool env_step)
{
    const uint32_t counter = voice->counter;
    uint16_t level;
    switch (voice->wave) {
        case WAVE_SQUARE:
            level = (counter >= ((uint32_t)voice->duty << 13)) ? SOUND_PCM_MAX : 0;
            break;
        case WAVE_SINE:
            level = voice_sine(counter, voice->decrementing);
            break;
        default:
            level = (counter & 0x10000) ? SOUND_PCM_MAX : (uint16_t)(counter & 0xffff);
            break;
    }

    const uint32_t next = counter + voice->frequency;
    const uint32_t frequency_x2 = (uint32_t)voice->frequency << 1;
    const uint32_t triangle_next = voice->decrementing ? (counter - frequency_x2) & 0x1ffff
                                                       : (counter + frequency_x2) & 0x1ffff;
    const bool is_triangle = (voice->wave == WAVE_TRIANGLE || voice->wave == WAVE_SINE);
    const bool triangle_turn = is_triangle &&
        ((!voice->decrementing && (counter & 0x10000)) ||
         (voice->decrementing && triangle_next == 0));

    /* The staged frequency/waveform can only be swapped in at a safe point */
    const bool reload_now = voice->need_reload &&
        ((voice->wave == WAVE_NOISE) ||
         (counter == 0) ||
         ((next & 0x10000) && (voice->wave == WAVE_SQUARE || voice->wave == WAVE_SAWTOOTH)) ||
         ((triangle_next == 0) && is_triangle));

    if (reload_now) {
        voice->frequency = (uint16_t)(((uint16_t)voice->freq_high << 8) | voice->freq_low);
        voice->wave = voice->wave_latch;
        voice->duty = voice->duty_latch;
        voice->counter = 0;
        voice->decrementing = false;
        voice->need_reload = false;
    } else {
        if (voice->wave == WAVE_SQUARE || voice->wave == WAVE_SAWTOOTH) {
            voice->counter = (next & 0x10000) ? voice->frequency : (next & 0x1ffff);
        } else if (is_triangle) {
            voice->counter = triangle_turn
                ? (voice->decrementing ? (counter + frequency_x2) & 0x1ffff
                                       : (counter - frequency_x2) & 0x1ffff)
                : triangle_next;
            voice->decrementing = triangle_turn ? !voice->decrementing : voice->decrementing;
        } else {
            voice->counter = lfsr;
        }
    }

    /* Envelope: four phases walking by one step per strobe */
    if (!voice->env_ena) {
        voice->env_level = 0;
        voice->env_phase = ENV_RELEASE;
    } else if (!voice->gate) {
        voice->env_phase = ENV_RELEASE;
        if (voice->env_level != 0 && env_step) {
            voice->env_level--;
        }
    } else {
        switch (voice->env_phase) {
            case ENV_RELEASE:
                voice->env_phase = ENV_ATTACK;
                break;
            case ENV_ATTACK:
                if (voice->env_level >= voice->volume) {
                    voice->env_phase = ENV_DECAY;
                } else if (env_step) {
                    voice->env_level++;
                }
                break;
            case ENV_DECAY:
                if (voice->env_level <= voice->env_sustain) {
                    voice->env_phase = ENV_SUSTAIN;
                } else if (env_step) {
                    voice->env_level--;
                }
                break;
            default:
                voice->env_level = voice->env_sustain;
                break;
        }
    }

    /* Volume: gain is (code + 1) / 128, envelope level 0 is true silence */
    const uint8_t code = voice->env_ena ? voice->env_level : voice->volume;
    const bool mute = voice->volume_dis || (voice->env_ena && voice->env_level == 0);
    const uint32_t scaled = (uint32_t)level * ((uint32_t)code + 1u) >> 7;
    __atomic_store_n(&voice->output, mute ? 0 : (int)scaled, __ATOMIC_RELAXED);
}


/* ------------------------------------------------------------------ */
/*  Wavetable                                                          */
/* ------------------------------------------------------------------ */

static uint16_t wavetable_entry(const zvb_sample_table_t* tbl, int entry)
{
    if (tbl->is_u8) {
        return (uint16_t)((uint16_t)tbl->table[(tbl->loop_start + entry) & 0xff] * 257u);
    }
    const int base = tbl->loop_start & ~1;
    const int index = (base + entry * 2) & 0xff;
    return (uint16_t)(tbl->table[index] | ((uint16_t)tbl->table[(index + 1) & 0xff] << 8));
}

/**
 * @brief Advance the wavetable channel by one sample.
 */
static void wavetable_sample(zvb_sample_table_t* tbl, bool sample_tick)
{
    if (!sample_tick) {
        return;
    }

    /* Window in entries: inclusive byte addresses, a 16-bit entry is 2 bytes */
    const int entry_bytes = tbl->is_u8 ? 1 : 2;
    const int start = tbl->is_u8 ? tbl->loop_start : (tbl->loop_start & ~1);
    int end = tbl->is_u8 ? tbl->loop_end : (tbl->loop_end | 1);
    if (end < start) {
        end = start;
    }
    const int entries = (end - start) / entry_bytes + 1;

    uint16_t sample = 0;
    if (tbl->pitch != 0 && entries > 0) {
        int position = (int)(tbl->phase >> 12);
        if (position >= entries) {
            position = 0;
        }
        const int fraction = (int)(tbl->phase & 0xfff);
        const int32_t lower = wavetable_entry(tbl, position);
        const int32_t upper = wavetable_entry(tbl, (position + 1) % entries);
        int32_t value = lower + (((upper - lower) * fraction) >> 12);
        if (tbl->is_signed) {
            value += SOUND_PCM_ZERO;
        }
        sample = (uint16_t)value;

        tbl->phase += tbl->pitch;
        const uint32_t window_phase = (uint32_t)entries << 12;
        if (tbl->phase >= window_phase) {
            if (tbl->loop) {
                tbl->phase -= window_phase;
            } else {
                tbl->phase = 0;
                tbl->int_pending = true;
            }
        }
    }

    const uint8_t code = tbl->volume & 0x7f;
    const bool mute = tbl->volume_dis || (tbl->volume & SOUND_VOICE_MUTE) != 0;
    const uint32_t scaled = (uint32_t)sample * ((uint32_t)code + 1u) >> 7;
    __atomic_store_n(&tbl->output, mute ? 0 : (int)scaled, __ATOMIC_RELAXED);
}


/* ------------------------------------------------------------------ */
/*  Mixer                                                              */
/* ------------------------------------------------------------------ */

static uint16_t mix_mean(const zvb_sound_t* sound, uint32_t routes)
{
    uint32_t sum = (routes & SOUND_SAMPLE_ROUTE)
        ? (uint32_t)__atomic_load_n(&sound->sample_table.output, __ATOMIC_RELAXED) : 0;
    for (int i = 0; i < VOICE_COUNT; i++) {
        if (routes & (1u << i)) {
            sum += (uint32_t)__atomic_load_n(&sound->voices[i].output, __ATOMIC_RELAXED);
        }
    }
    return (sum > SOUND_MIX_FULL_SCALE) ? SOUND_PCM_MAX : (uint16_t)(sum >> SOUND_MIX_SHIFT);
}

/* gain = (volume + 1) / 8, the same law as the voices */
static uint16_t master_gain(uint16_t value, uint32_t volume)
{
    return (uint16_t)(((uint32_t)value * ((volume & 7) + 1)) >> 3);
}

static void mixer_clock(zvb_sound_t* sound)
{
    /* Capture sums one clock after samples_ready, and apply master volume on
     * the following clock, like the hardware pipeline. */
    if (sound->mix_state == 1) {
        sound->mean_left = mix_mean(sound, sound->left_voices);
        sound->mean_right = mix_mean(sound, sound->right_voices);
        sound->mix_state = 2;
    } else if (sound->mix_state == 2) {
        const uint32_t volume = sound->master_volume;
        const uint16_t left = (volume & SOUND_CHANNEL_MUTE_LEFT) ? 0 : master_gain(sound->mean_left, volume);
        const uint16_t right = (volume & SOUND_CHANNEL_MUTE_RIGHT) ? 0 : master_gain(sound->mean_right, volume >> 3);
        const zvb_pcm_frame_t frame = { .left = (int)left - SOUND_PCM_ZERO, .right = (int)right - SOUND_PCM_ZERO };
        if (sound->output != NULL) {
            sound->output(sound->output_userdata, frame);
        }
        sound->mix_state = 0;
    }
    if (sound->sample_clock_counter == SOUND_MIX_CAPTURE_CLOCK) {
        sound->mix_state = 1;
    }
}


void zvb_sound_clock(zvb_sound_t* sound)
{
    mixer_clock(sound);
    const bool sample_clock = sound->sample_clock_counter == SOUND_SAMPLE_READY_CLOCK;
    if (sample_clock) {
        /* Noise sources: the free-running LFSR (white) and a centred random
         * walk of voice 0's level (brown). FREQ bit 0 selects between them. */
        const uint16_t white = sound->lfsr;
        const uint16_t base = (uint16_t)__atomic_load_n(&sound->voices[0].output, __ATOMIC_RELAXED);
        const uint16_t walk = (base & 0x8000) ? (uint16_t)(base - ((white >> 4) & 0x7f))
                                              : (uint16_t)(base + ((white >> 4) & 0x7f));
        const uint32_t add_rand = (uint32_t)walk + (white & 0x7ff);
        const uint32_t sub_rand = (uint32_t)walk - (white & 0x7ff);
        uint16_t brown;
        if (!(white & 0x800) && !(add_rand & 0x10000)) {
            brown = (uint16_t)add_rand;
        } else if (!(white & 0x800)) {
            brown = 0xffff;
        } else if (!(sub_rand & 0x10000)) {
            brown = (uint16_t)sub_rand;
        } else {
            brown = 0;
        }

        for (int i = 0; i < VOICE_COUNT; i++) {
            const zvb_voice_t* voice = &sound->voices[i];
            const uint32_t rate = (voice->env_phase == ENV_DECAY) ? voice->env_decay :
                                  (voice->env_phase == ENV_RELEASE) ? voice->env_release :
                                                                      voice->env_attack;
            const uint32_t mask = ((1u << (rate & 0xf)) - 1u) & 0x7fff;
            const bool env_step = (sound->env_counter & mask) == 0;
            voice_sample(&sound->voices[i], (voice->frequency & 1) ? brown : white, env_step);
        }
        sound->env_counter++;
        wavetable_sample(&sound->sample_table, true);
        sound->settle_clocks = SOUND_VOICE_PIPELINE_CLOCKS;
    } else if (sound->settle_clocks != 0) {
        sound->settle_clocks--;
    }

    sound->lfsr = noise_clock(sound->lfsr);
    sound->sample_clock_counter = (sound->sample_clock_counter + 1) % SOUND_SAMPLE_PERIOD_CLOCKS;
}


/* Settle changed outputs, then skip clocks with no sample or pipeline work.
 * Noise advances through the same states without visiting each master clock. */
void zvb_sound_advance(zvb_sound_t* sound, uint32_t clocks)
{
    while (clocks != 0) {
        if (sound->settle_clocks != 0 || sound->mix_state != 0 ||
            sound->sample_clock_counter >= SOUND_SAMPLE_READY_CLOCK) {
            zvb_sound_clock(sound);
            clocks--;
            continue;
        }
        uint32_t skip = SOUND_SAMPLE_READY_CLOCK - sound->sample_clock_counter;
        if (skip > clocks) {
            skip = clocks;
        }
        sound->lfsr = noise_advance(sound->lfsr, skip);
        sound->sample_clock_counter += skip;
        clocks -= skip;
    }
}


uint32_t zvb_sound_clocks_until_interrupt(const zvb_sound_t* sound)
{
    const zvb_sample_table_t* table = &sound->sample_table;
    if (!table->int_ena || table->int_pending) {
        return 0;
    }
    return (SOUND_SAMPLE_READY_CLOCK + SOUND_SAMPLE_PERIOD_CLOCKS -
            sound->sample_clock_counter) % SOUND_SAMPLE_PERIOD_CLOCKS +
            SOUND_FIFO_PIPELINE_END;
}


/* ------------------------------------------------------------------ */
/*  Register interface                                                 */
/* ------------------------------------------------------------------ */

uint8_t zvb_sound_read(zvb_sound_t* sound, uint32_t port)
{
    if (!sound) {
        return 0;
    }
    zvb_sample_table_t* tbl = &sound->sample_table;
    const bool wavetable = (sound->enabled_voices & 0x7) == SOUND_WAVETABLE_INDEX;
    zvb_voice_t* voice = &sound->voices[(sound->enabled_voices & 0x7) % VOICE_COUNT];

    switch (port) {
        case REG_FREQ_LOW:
            return wavetable ? tbl->data_read : voice->freq_low;
        case REG_FREQ_HIGH:
            return wavetable ? (tbl->pitch & 0xff) : voice->freq_high;
        case REG_WAVEFORM:
            if (wavetable) {
                return (uint8_t)((tbl->int_ena ? 0x08 : 0) |
                                 (tbl->is_signed ? 0x04 : 0) |
                                 (tbl->loop ? 0x02 : 0) |
                                 (tbl->is_u8 ? 0x01 : 0));
            }
            return (uint8_t)(((voice->wave_latch & 0x7)) |
                             ((voice->duty_latch & 0x7) << REG_WAVEFORM_DUTY_SH));
        case REG_VOICE_VOL:
            if (wavetable) {
                return tbl->int_pending ? 1 : 0;
            }
            return (uint8_t)((voice->volume_dis ? 0x80 : 0) | (voice->volume & 0x7f));
        case REG_ENV_AD:
            if (wavetable) {
                return tbl->loop_start;
            }
            /* attack in [7:4], decay in [3:0], like the hardware readback */
            return (uint8_t)(((voice->env_attack & 0xf) << 4) | (voice->env_decay & 0xf));
        case REG_ENV_S:
            if (wavetable) {
                return tbl->loop_end;
            }
            return voice->env_sustain;
        case REG_ENV_CTRL:
            if (wavetable) {
                return (uint8_t)((tbl->volume_dis ? 0x80 : 0) | (tbl->volume & 0x7f));
            }
            return (uint8_t)((voice->gate ? 0x80 : 0) |
                             (voice->env_ena ? 0x40 : 0) |
                             (voice->env_release & 0xf));
        case 0x7:
            return wavetable ? (tbl->pitch >> 8) : 0;
        case REG_MST_LEFT:  return sound->left_voices;
        case REG_MST_RIGHT: return sound->right_voices;
        case REG_MST_VOL:   return sound->master_volume;
        case REG_MST_ENA:   return sound->enabled_voices & 0x7;
        default:            return 0;
    }
}


void zvb_sound_write(zvb_sound_t* sound, uint32_t port, uint8_t value)
{
    if (!sound) {
        return;
    }
    sound->settle_clocks = SOUND_VOICE_PIPELINE_CLOCKS;
    zvb_sample_table_t* tbl = &sound->sample_table;
    const bool wavetable = (sound->enabled_voices & 0x7) == SOUND_WAVETABLE_INDEX;
    zvb_voice_t* voice = &sound->voices[(sound->enabled_voices & 0x7) % VOICE_COUNT];

    switch (port) {
        case REG_FREQ_LOW:
            if (wavetable) {
                tbl->table[tbl->wr] = value;
                tbl->data_read = value;
                tbl->wr = (tbl->wr + 1) & 0xff;
            } else {
                voice->freq_low = value;
            }
            break;

        case REG_FREQ_HIGH:
            if (wavetable) {
                tbl->pitch = (tbl->pitch & 0xff00) | value;
            } else {
                voice->freq_high = value;
                voice->need_reload = true;
            }
            break;

        case REG_WAVEFORM:
            if (wavetable) {
                tbl->is_u8     = (value & 1) != 0;
                tbl->loop      = (value & 2) != 0;
                tbl->is_signed = (value & 4) != 0;
                tbl->int_ena   = (value & 8) != 0;
            } else {
                voice->wave_latch = value & 0x7;
                voice->duty_latch = (value >> REG_WAVEFORM_DUTY_SH) & 0x7;
                voice->need_reload = true;
            }
            break;

        case REG_VOICE_VOL:
            if (wavetable) {
                if (value & 1) {
                    tbl->int_pending = false;
                }
            } else {
                voice->volume = value & 0x7f;
                voice->volume_dis = (value & SOUND_VOICE_MUTE) != 0;
            }
            break;

        case REG_ENV_AD:
            if (wavetable) {
                tbl->loop_start = value;
                /* Writing the start seeks the play pointer to that entry */
                tbl->phase = 0;
            } else {
                voice->env_attack = (value >> 4) & 0xf;
                voice->env_decay = value & 0xf;
            }
            break;

        case REG_ENV_S:
            if (wavetable) {
                tbl->loop_end = value;
            } else {
                voice->env_sustain = value & 0x7f;
            }
            break;

        case REG_ENV_CTRL:
            if (wavetable) {
                tbl->volume = value & 0x7f;
                tbl->volume_dis = (value & SOUND_VOICE_MUTE) != 0;
            } else {
                voice->env_release = value & 0xf;
                voice->env_ena = (value & 0x40) != 0;
                voice->gate = (value & 0x80) != 0;
            }
            break;

        case 0x7:
            if (wavetable) {
                tbl->pitch = (tbl->pitch & 0x00ff) | ((uint16_t)value << 8);
            }
            break;

        case REG_MST_LEFT:
            sound->left_voices = value;
            break;

        case REG_MST_RIGHT:
            sound->right_voices = value;
            break;

        case REG_MST_HOLD:
            /* Retired: 0x0d used to be a per-voice hold bitmap. Ignored. */
            break;

        case REG_MST_VOL:
            sound->master_volume = value;
            break;

        case REG_MST_ENA:
            sound->enabled_voices = value & 0x7;
            break;

        default:
            break;
    }
}
