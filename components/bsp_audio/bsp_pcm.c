#include "bsp_pcm.h"

size_t bsp_pcm_left_to_mono(const int16_t *stereo, size_t frames, unsigned decimation,
                            int gain, int16_t *mono)
{
    if (decimation == 0) decimation = 1;
    const size_t out = frames / decimation;
    for (size_t i = 0; i < out; ++i) {
        int32_t sum = 0;
        for (unsigned k = 0; k < decimation; ++k) sum += stereo[(i * decimation + k) * 2];
        mono[i] = bsp_pcm_saturate(sum * gain / (int32_t)decimation);
    }
    return out;
}

void bsp_pcm_mono_to_stereo(const int16_t *mono, size_t samples, int16_t *stereo)
{
    /* 从尾部往前复制：允许 mono 和 stereo 的开头重叠 */
    for (size_t i = samples; i-- > 0;) {
        stereo[i * 2] = mono[i];
        stereo[i * 2 + 1] = mono[i];
    }
}

void bsp_pcm_volume(int16_t *samples, size_t count, unsigned percent)
{
    if (percent >= 100) return;
    for (size_t i = 0; i < count; ++i) {
        samples[i] = (int16_t)((int32_t)samples[i] * (int32_t)percent / 100);
    }
}
