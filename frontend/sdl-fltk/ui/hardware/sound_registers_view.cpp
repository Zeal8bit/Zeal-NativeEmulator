/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "hardware/sound_registers_view.h"
#include <cstdint>
#include <string>
#include <vector>
#include "common/machine.h"
#include "frontend/sdl-fltk/frontend.h"
#include "hardware/hw_register_view.h"
#include "tools/tool_registry.h"
#include "widgets/panel.h"

namespace zui::hardware {


const char* const s_waves[] = { "SQUARE", "TRIANGLE", "SAWTOOTH", "NOISE", "SINE" };
const char* const s_env_phases[] = { "ATTACK", "DECAY", "SUSTAIN", "RELEASE" };
const char* const s_voice_sections[] = {
    "VOICE 0", "VOICE 1", "VOICE 2", "VOICE 3", "VOICE 4", "VOICE 5", "VOICE 6"
};

static std::vector<HwRegisterView::Chip> voice_bits(uint8_t reg)
{
    return { { "V0", (reg & 0x01) != 0 }, { "V1", (reg & 0x02) != 0 },
             { "V2", (reg & 0x04) != 0 }, { "V3", (reg & 0x08) != 0 },
             { "V4", (reg & 0x10) != 0 }, { "V5", (reg & 0x20) != 0 },
             { "V6", (reg & 0x40) != 0 }, { "WT", (reg & 0x80) != 0 } };
}

static std::vector<HwRegisterView::Chip> select_bits(unsigned selected)
{
    return { { "V0", (selected & 7) == 0 }, { "V1", (selected & 7) == 1 },
             { "V2", (selected & 7) == 2 }, { "V3", (selected & 7) == 3 },
             { "V4", (selected & 7) == 4 }, { "V5", (selected & 7) == 5 },
             { "V6", (selected & 7) == 6 }, { "WT", (selected & 7) == 7 } };
}

static widgets::Panel* make_hw_sound(int x, int y, int w, int h)
{
    return new SoundRegistersView(x, y, w, h);
}

static tools::ToolViewRegistrar s_reg(tools::TOOL_HARDWARE, 20, "Sound", make_hw_sound);

SoundRegistersView::SoundRegistersView(int X, int Y, int W, int H)
    : HwRegisterView(X, Y, W, H, "SOUND")
{}

void SoundRegistersView::build()
{
    if (fltk_machine == nullptr) {
        section("NO MACHINE");
        return;
    }
    const zvb_sound_t& s = fltk_machine->zvb.sound;

    section("MASTER");
    u8("SELECT", (unsigned) (s.enabled_voices & 7)).tip = "Voice receiving register writes; 7 = wavetable";
    chips("SELECTED", select_bits(s.enabled_voices));
    u8("LEFT", (unsigned) s.left_voices);
    chips("ROUTED L", voice_bits((uint8_t) s.left_voices));
    u8("RIGHT", (unsigned) s.right_voices);
    chips("ROUTED R", voice_bits((uint8_t) s.right_voices));
    const unsigned mv = s.master_volume;
    u8("VOLUME", mv, fmt("L %u/8  R %u/8", (mv & 7) + 1, ((mv >> 3) & 7) + 1));
    chips("MUTE", { { "LEFT", (mv & 0x40) != 0 }, { "RIGHT", (mv & 0x80) != 0 } });
    text("MEAN", fmt("L %u  R %u", (unsigned) s.mean_left, (unsigned) s.mean_right));
    u16("ENV CLOCK", s.env_counter);

    for (int i = 0; i < VOICE_COUNT; i++) {
        const zvb_voice_t& v = s.voices[i];
        const uint16_t freq_reg = (uint16_t) ((v.freq_high << 8) | v.freq_low);
        section(s_voice_sections[i]);
        u16("FREQUENCY", v.frequency,
            v.wave == WAVE_NOISE ? std::string("noise") :
            v.wave == WAVE_SINE ? std::string("sine") : fmt("%.1f Hz", (double) v.frequency * SAMPLE_RATE / 65536.0));
        Item& reg = u16("FREQ REG", freq_reg, v.need_reload ? "pending" : "");
        reg.tip = "Written value, applied at the next waveform restart";
        Item& wave = u8("WAVEFORM", v.wave, name_of(s_waves, 5, v.wave));
        wave.glyph = v.wave;
        wave.duty = 8 - (v.duty & 7);
        u8("DUTY", v.duty, v.wave == WAVE_SQUARE ? fmt("high %u/8", 8u - (v.duty & 7)) : "n/a");
        u8("VOLUME", v.volume,
           v.volume_dis ? std::string("MUTED") : fmt("%u/8", (v.volume & 7) + 1));
        chips("STATE", { { "L", ((s.left_voices >> i) & 1) != 0 },
                         { "R", ((s.right_voices >> i) & 1) != 0 },
                         { "GATE", v.gate },
                         { "SEL", (s.enabled_voices & 7) == i } });
        u8("ENV AD", (unsigned) ((v.env_decay << 4) | (v.env_attack & 0xf)));
        u8("ENV S", (unsigned) ((v.env_release << 4) | (v.env_sustain & 0xf)));
        chips("ENV", { { "ENABLE", v.env_ena }, { "PHASE", false } });
        text("ENV PHASE", name_of(s_env_phases, 4, v.env_phase));
        u8("ENV LEVEL", v.env_level);
        text("COUNTER", fmt("%u", (unsigned) v.counter));
        const uint16_t level = (uint16_t) __atomic_load_n((int*) (void*) &v.output, __ATOMIC_RELAXED);
        Item& out = u16("LEVEL", level);
        out.level = level / 65535.0f;
    }

    section("WAVETABLE");
    const zvb_sample_table_t& t = s.sample_table;
    u8("WRITE", (unsigned) t.wr, "entry");
    u16("PITCH", t.pitch, fmt("%.3f entry/sample", (double) t.pitch / 4096.0));
    u8("LOOP START", t.loop_start);
    u8("LOOP END", t.loop_end);
    u8("VOLUME", t.volume, t.volume_dis ? std::string("MUTED") : fmt("%u/8", (t.volume & 7) + 1));
    chips("FLAGS", { { "U8", t.is_u8 }, { "SIGNED", t.is_signed },
                     { "LOOP", t.loop }, { "IRQ EN", t.int_ena } });
    chips("IRQ", { { "PENDING", t.int_pending } });
    text("PHASE", fmt("$%05X", (unsigned) t.phase));
    u8("DATA READ", t.data_read);
    const uint16_t sample_level = (uint16_t) __atomic_load_n(&t.output, __ATOMIC_RELAXED);
    Item& out = u16("LEVEL", sample_level);
    out.level = sample_level / 65535.0f;
}

} // namespace zui::hardware
