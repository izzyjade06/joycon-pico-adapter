// HD rumble translation: Switch 1 Joy-Con frames (what Steam sends) to Joy-Con 2 frames.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float hf_hz, hf_amp;  // high band: frequency in Hz, amplitude 0..1
    float lf_hz, lf_amp;  // low band
} rumble_bands_t;

// Joy-Con 2 frequency field = freq_base + freq_per_octave * log2(f / 160 Hz)  (hypothesis, tunable)
// Joy-Con 2 amplitude field = amp_gain * amplitude (0..1), capped at amp_cap
typedef struct {
    float freq_base;        // field value for 160 Hz
    float freq_per_octave;  // field steps per doubling of frequency
    float amp_gain;
    uint16_t amp_cap;
} rumble_tuning_t;

extern rumble_tuning_t g_rumble_tuning;

void rumble_init(void);
// Decodes a 4-byte Switch 1 HD rumble frame (dekuNukem's encoding, as SDL writes it).
void rumble_decode_switch1(const uint8_t b[4], rumble_bands_t* out);
// Encodes a 5-byte Joy-Con 2 subframe. Returns false if both amplitudes are zero (silence).
bool rumble_encode_switch2(const rumble_bands_t* in, uint8_t frame[5]);
void rumble_pack_switch2(uint16_t hf, uint16_t ha, uint16_t lf, uint16_t la, uint8_t frame[5]);
