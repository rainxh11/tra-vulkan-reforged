#include <stddef.h>
#include <stdint.h>

/* Crystal Dynamics IMA uses the standard step table scaled by four and
 * saturated at 32764, with a predictor sample replacing the first nibble.
 * Reference: vgmstream, src/coding/ima_decoder.c, decode_cd_ima.
 */
static const uint16_t steps[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494,
    544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552,
    1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
    4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086,
    29794, 32767
};
static const int8_t index_change[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static int clamp(int value, int low, int high)
{
    if (value < low)
        return low;
    if (value > high)
        return high;
    return value;
}

__declspec(dllexport)
void tra_decode_ima(const uint8_t *input, size_t frames, size_t channels, int16_t *output)
{
    for (size_t channel = 0; channel < channels; ++channel) {
        for (size_t frame = 0; frame < frames; ++frame) {
            const uint8_t *source = input + 36 * (channel * frames + frame);
            int16_t *dest = output + 64 * frame * channels + channel;
            int history = (int16_t)(source[0] | (source[1] << 8));
            int index = clamp(source[2], 0, 88);
            dest[0] = (int16_t)history;
            for (size_t sample = 1; sample < 64; ++sample) {
                int code = (source[4 + sample / 2] >> (4 * (sample % 2))) & 15;
                int step = clamp(4 * steps[index], 0, 32764);
                int magnitude = step * (2 * (code & 7) + 1);
                int delta = (code & 8) ? -((magnitude + 31) / 32) : magnitude / 32;
                history = clamp(history + delta, -32768, 32767);
                index = clamp(index + index_change[code & 7], 0, 88);
                dest[sample * channels] = (int16_t)history;
            }
        }
    }
}
