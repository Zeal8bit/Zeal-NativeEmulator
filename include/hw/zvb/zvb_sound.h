/*
 * SPDX-FileCopyrightText: 2025-2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */


#pragma once

#include <stdint.h>
#include <stdbool.h>

/**
 * @file Emulation for the ZVB sound controller (firmware v1.1.0).
 *
 * Seven wave voices plus one wavetable channel, mixed to a stereo pair. One
 * sample every 1134 master clocks, i.e. 44091 Hz. Levels are 16-bit unsigned,
 * the mixer sums the eight slots and divides by 8, then the per-channel master
 * volume is applied.
 */
#define VOICE_COUNT      7
#define SAMPLE_RATE      44091

#define SAMPLE_MAX  65535
/* Two channels left and right */
#define SOUND_CHANNELS      2
#define SAMPLES_PER_FRAME   (735)
#define SAMPLE_OUTPUT_SIZE  (8192)

/* Waveform types */
#define WAVE_SQUARE   0
#define WAVE_TRIANGLE 1
#define WAVE_SAWTOOTH 2
#define WAVE_NOISE    3
#define WAVE_SINE     4

/* Envelope phases */
#define ENV_ATTACK    0
#define ENV_DECAY     1
#define ENV_SUSTAIN   2
#define ENV_RELEASE   3

/**
 * @brief I/O registers address, relative to the controller
 *
 * 0xa0-0xa7 address the voice selected by 0xaf, or the wavetable when the
 * selected index is 7. 0xa8-0xaf are the global registers.
 */
#define REG_FREQ_LOW   0x0
#define REG_FREQ_HIGH  0x1
#define REG_WAVEFORM   0x2
    /* Duty cycle starts at bit 5 */
    #define REG_WAVEFORM_DUTY_SH 5
#define REG_VOICE_VOL  0x3
#define REG_ENV_AD     0x4
#define REG_ENV_S      0x5
#define REG_ENV_CTRL   0x6

/* Wavetable registers, same window with index 7 selected */
#define REG_WT_DATA       0x0
#define REG_WT_PITCH_LOW  0x1
#define REG_WT_STAT       0x2
#define REG_WT_INT_ST     0x3
#define REG_WT_LOOP_START 0x4
#define REG_WT_LOOP_END   0x5
#define REG_WT_VOLUME     0x6
#define REG_WT_PITCH_HIGH 0x7

#define REG_MST_LEFT   0xB
#define REG_MST_RIGHT  0xC
#define REG_MST_HOLD   0xD   /* retired */
#define REG_MST_VOL    0xE
#define REG_MST_ENA    0xF   /* voice selector: 0-6 voice, 7 wavetable */

#define SOUND_WAVETABLE_INDEX 7

typedef struct {
    /* Registers written by the CPU */
    uint8_t  freq_low;
    uint8_t  freq_high;
    uint8_t  wave_latch;
    uint8_t  duty_latch;
    uint8_t  volume;
    bool     volume_dis;
    uint8_t  env_attack;
    uint8_t  env_decay;
    uint8_t  env_sustain;
    uint8_t  env_release;
    bool     env_ena;
    bool     gate;
    /* Running voice */
    uint16_t frequency;
    uint8_t  wave;
    uint8_t  duty;
    bool     need_reload;
    uint32_t counter;       /* 17-bit threshold counter */
    bool     decrementing;
    /* Envelope state */
    uint8_t  env_level;
    uint8_t  env_phase;
    /* Level after the per-voice volume, one sample behind like the hardware */
    int output;
} zvb_voice_t;


typedef struct {
    /* 256-byte sample table, written by the CPU through DATA */
    uint8_t  table[256];
    uint16_t wr;            /* Write pointer, wraps at 256 */
    /* Registers */
    uint16_t pitch;         /* 4.12 increment, 0x1000 = one entry per sample */
    uint8_t  loop_start;
    uint8_t  loop_end;
    uint8_t  volume;
    bool     volume_dis;
    bool     is_u8;
    bool     is_signed;
    bool     loop;
    bool     int_ena;
    bool     int_pending;
    /* Play position: 8 entry bits + 12 fractional bits */
    uint32_t phase;
    /* Readback of the data register */
    uint8_t  data_read;
    /* CPU clock owns the table; the host audio thread only reads this sample */
    int output;
} zvb_sample_table_t;

typedef struct {
    int16_t left;
    int16_t right;
} zvb_pcm_frame_t;

typedef struct {
    zvb_voice_t        voices[VOICE_COUNT];
    uint_fast8_t       enabled_voices;   /* VOICE_SEL */
    uint_fast8_t       left_voices;
    uint_fast8_t       right_voices;
    uint_fast8_t       master_volume;
    uint_fast16_t      env_counter;      /* Shared envelope counter */
    zvb_sample_table_t sample_table;
    uint16_t           sample_clock_counter;
    uint16_t           lfsr;
    uint8_t            mix_state;
    /* Exact clocks still needed after writes or sample events. */
    uint8_t            settle_clocks;
    uint16_t           mean_left;
    uint16_t           mean_right;
    /* Sinks supplied by the frontend and called synchronously; copy the samples
     * during the callback. Neither sink may recursively execute or destroy the
     * machine. Reset clears playback. */
    void* output_userdata;
    void (*output)(void*, zvb_pcm_frame_t);
    void (*output_reset)(void*);
} zvb_sound_t;


/**
 * @brief Initialize the sound controller
 */
void zvb_sound_init(zvb_sound_t* sound);

/**
 * @brief Bind the frontend's output sinks; pass NULL callbacks to detach.
 */
void zvb_sound_bind_output(zvb_sound_t* sound, void (*output)(void*, zvb_pcm_frame_t),
                           void (*output_reset)(void*), void* userdata);


/**
 * @brief Simulate a hardware reset on the sound controller.
 */
void zvb_sound_reset(zvb_sound_t* sound);


/**
 * @brief Function to call when a read occurs on the sound I/O controller.
 *
 * @param port Sound register to read
 */
uint8_t zvb_sound_read(zvb_sound_t* sound, uint32_t port);


/**
 * @brief Function to call when a write occurs on the sound I/O controller.
 *
 * @param port Sound register to write
 * @param value Value of the register
 */
void zvb_sound_write(zvb_sound_t* sound, uint32_t port, uint8_t value);

/* One master clock; FIFO-empty interrupts are independent of host audio. */
void zvb_sound_clock(zvb_sound_t* sound);
/* Advance between bus accesses without iterating unchanged master clocks. */
void zvb_sound_advance(zvb_sound_t* sound, uint32_t clocks);
/* Clocks until the next FIFO interrupt opportunity, or zero when inactive. */
uint32_t zvb_sound_clocks_until_interrupt(const zvb_sound_t* sound);
static inline bool zvb_sound_interrupt(const zvb_sound_t* sound)
{
    return sound->sample_table.int_ena && sound->sample_table.int_pending;
}


/**
 * @brief Deinitialize the sound controller
 */
void zvb_sound_deinit(zvb_sound_t* sound);
