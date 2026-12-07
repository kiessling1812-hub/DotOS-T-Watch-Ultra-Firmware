// sfx.cpp - see sfx.h. Same I2S/amp handling as alarm.cpp's chime task.
#include "sfx.h"
#include "alarm.h"          // alarm_chime_is_active(): speaker owned by alarm/timer
#include "music_player.h"   // music busy + volume setting
#include "night_mode.h"
#include <LilyGoLib.h>
#include <driver/i2s.h>
#include <math.h>
#include <string.h>

namespace {

const uint32_t RATE   = 16000;   // Hz, mono 16-bit (as the alarm chime)
const int      CHUNK  = 256;     // samples per I2S write
const int      ENV_MS = 4;       // soft attack/release: no clicks
const float    PEAK   = 20000.0f;
const float    kTwoPi = 6.28318530718f;

struct Note { uint16_t hz; uint16_t ms; bool square; };   // hz 0 = silence

// "pi-pi-piu" up: A5, D6, G6
const Note GRANTED[] = {
    { 880,  70, false }, { 0, 25, false },
    { 1175, 70, false }, { 0, 25, false },
    { 1568, 180, false },
};
// low double buzz down: G3, D3
const Note DENIED[] = {
    { 196, 170, true }, { 0, 60, false },
    { 147, 320, true },
};

volatile bool s_busy = false;
const Note   *s_seq  = nullptr;
int           s_len  = 0;
float         s_amp  = 0.0f;

void write_note(const Note &n, int16_t *buf)
{
    int total = (int)((uint32_t)n.ms * RATE / 1000);
    int env   = ENV_MS * (int)RATE / 1000;
    if (env * 2 > total) env = total / 2;
    float phase  = 0.0f;
    float dphase = kTwoPi * (float)n.hz / (float)RATE;
    float a      = n.square ? s_amp * 0.45f : s_amp;   // square is louder: tame it

    for (int done = 0; done < total; ) {
        int k = (total - done < CHUNK) ? (total - done) : CHUNK;
        for (int i = 0; i < k; i++) {
            float s = 0.0f;
            if (n.hz) {
                int   idx = done + i;
                float e   = 1.0f;
                if (env > 0) {
                    if (idx < env)                e = (float)idx / (float)env;
                    else if (idx >= total - env)  e = (float)(total - 1 - idx) / (float)env;
                }
                float w = sinf(phase);
                if (n.square) w = (w >= 0.0f) ? 1.0f : -1.0f;
                s = w * a * e;
                phase += dphase;
                if (phase >= kTwoPi) phase -= kTwoPi;
            }
            buf[i] = (int16_t)s;
        }
        instance.player.write(buf, k * sizeof(int16_t));
        done += k;
    }
}

void sfx_task(void *)
{
    instance.powerControl(POWER_SPEAK, true);
    vTaskDelay(pdMS_TO_TICKS(20));   // let the amp settle
    i2s_set_clk(I2S_NUM_1, RATE, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_MONO);

    int16_t buf[CHUNK];
    for (int i = 0; i < s_len; i++) write_note(s_seq[i], buf);

    memset(buf, 0, sizeof buf);      // trailing silence: no pop on power-off
    instance.player.write(buf, sizeof buf);
    vTaskDelay(pdMS_TO_TICKS(30));

    instance.powerControl(POWER_SPEAK, false);
    s_busy = false;
    vTaskDelete(NULL);
}

}  // namespace

void sfx_play(Sfx s)
{
    if (s_busy) return;
    if (alarm_chime_is_active())                                 return;  // alarm/timer owns I2S
    if (music_player_is_playing() || music_player_is_paused())   return;  // music owns I2S
    if (night_mode_active())                                     return;  // quiet hours

    int vol = music_player_get_volume();   // read here (main loop): may touch SD once
    if (vol <= 0) return;
    s_amp = PEAK * (float)vol / 100.0f;

    if (s == Sfx::Granted) { s_seq = GRANTED; s_len = sizeof GRANTED / sizeof GRANTED[0]; }
    else                   { s_seq = DENIED;  s_len = sizeof DENIED  / sizeof DENIED[0];  }

    s_busy = true;
    if (xTaskCreatePinnedToCore(sfx_task, "sfx", 4096, NULL, 1, NULL, 0) != pdPASS)
        s_busy = false;
}