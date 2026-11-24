#include "rumble.h"

#include <math.h>

// Defaults: SDL's Joy-Con 2 carriers are 0x187 (high) and 0x112 (low); assuming they mean
// Switch 1's 320 Hz and 160 Hz gives 117 steps per octave. To be confirmed by feel.
// Amplitude 1.0 maps to SDL's own cap (29000/65535 of 0x3FF = 0x1C4).
rumble_tuning_t g_rumble_tuning = {
    .freq_base = 274.0f,  // 0x112
    .freq_per_octave = 117.0f,
    .amp_gain = 452.0f,  // 0x1C4
    .amp_cap = 0x1C4,
};

// Switch 1 amplitude per code 0..100, in thousandths (Nintendo's table via dekuNukem's notes, as in
// Bluepad32's uni_hid_parser_switch.c rumble_amps[]: high-band byte = 2 * code, low band = code / 2 + 0x40).
static const uint16_t amp_milli[101] = {0, 10, 12, 14, 17, 20, 24, 28, 33, 40, 47, 56, 67, 80, 95, 112, 117, 123, 128, 134, 140, 146, 152, 159, 166, 173, 181, 189, 198, 206, 215, 225, 230, 235, 240, 245, 251, 256, 262, 268, 273, 279, 286, 292, 298, 305, 311, 318, 325, 332, 340, 347, 355, 362, 370, 378, 387, 395, 404, 413, 422, 431, 440, 450, 460, 470, 480, 491, 501, 512, 524, 535, 547, 559, 571, 584, 596, 609, 623, 636, 650, 665, 679, 694, 709, 725, 741, 757, 773, 790, 808, 825, 843, 862, 881, 900, 920, 940, 960, 981, 1003};

void rumble_init(void) {}
static float amp_from_code(int c) {
    if (c <= 0)
        return 0.0f;
    if (c > 100)
        c = 100;
    return amp_milli[c] / 1000.0f;
}

void rumble_decode_switch1(const uint8_t b[4], rumble_bands_t* out) {
    // byte0 + bit0 of byte1: high-band frequency (9 bits) = (encoded - 0x60) * 4
    // byte1 bits 1-7: high-band amplitude code * 2
    // byte2 bits 0-6: low-band frequency = encoded - 0x40; bit 7: low bit of the low-band amplitude code
    // byte3: low-band amplitude = code / 2 + 0x40
    // encoded frequency = round(log2(f / 10) * 32)
    unsigned hf_code = b[0] | ((b[1] & 0x01u) << 8);
    float hf_enc = hf_code / 4.0f + 96.0f;
    out->hf_hz = 10.0f * exp2f(hf_enc / 32.0f);
    out->hf_amp = amp_from_code((b[1] & 0xFE) >> 1);

    float lf_enc = (float)(b[2] & 0x7F) + 64.0f;
    out->lf_hz = 10.0f * exp2f(lf_enc / 32.0f);
    int lcode = b[3] >= 0x40 ? ((b[3] - 0x40) * 2 + (b[2] >> 7)) : 0;
    out->lf_amp = amp_from_code(lcode);
}

static uint16_t freq_field(float hz) {
    if (hz < 1.0f)
        hz = 1.0f;
    float v = g_rumble_tuning.freq_base + g_rumble_tuning.freq_per_octave * log2f(hz / 160.0f);
    if (v < 0.0f)
        v = 0.0f;
    if (v > 1023.0f)
        v = 1023.0f;
    return (uint16_t)lroundf(v);
}

static uint16_t amp_field(float a) {
    float v = a * g_rumble_tuning.amp_gain;
    if (v < 0.0f)
        v = 0.0f;
    if (v > g_rumble_tuning.amp_cap)
        v = g_rumble_tuning.amp_cap;
    return (uint16_t)lroundf(v);
}

void rumble_pack_switch2(uint16_t hf, uint16_t ha, uint16_t lf, uint16_t la, uint8_t frame[5]) {
    // 40-bit little-endian: bits 0-9 high freq, 10-19 high amp, 20-29 low freq, 30-39 low amp.
    uint64_t packed = (uint64_t)(hf & 0x3FF) | ((uint64_t)(ha & 0x3FF) << 10) | ((uint64_t)(lf & 0x3FF) << 20) |
                      ((uint64_t)(la & 0x3FF) << 30);
    for (int i = 0; i < 5; i++)
        frame[i] = (uint8_t)(packed >> (8 * i));
}

bool rumble_encode_switch2(const rumble_bands_t* in, uint8_t frame[5]) {
    uint16_t ha = amp_field(in->hf_amp);
    uint16_t la = amp_field(in->lf_amp);
    rumble_pack_switch2(freq_field(in->hf_hz), ha, freq_field(in->lf_hz), la, frame);
    return ha != 0 || la != 0;
}
