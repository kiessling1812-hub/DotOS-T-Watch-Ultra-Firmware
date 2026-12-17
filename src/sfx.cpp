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
const float    PEAK   = 30000.0f;
const float    kTwoPi = 6.28318530718f;

struct Note { uint16_t hz; uint16_t ms; bool square; };   // hz 0 = silence

// Bell notes: each one starts at its own time and rings out over the next ones.
struct Bell { uint16_t hz; uint16_t at_ms; uint16_t decay_ms; float level; };
const int MAX_BELLS = 4;

// Tag read: short, dry "ta-dum" - C6, G6
const Bell TAG[] = {
    { 1047,  0,  45, 0.95f },
    { 1568, 90,  80, 1.10f },
};
// Granted: warm major chord rolled upwards - G5, C6, E6, G6
const Bell GRANTED[] = {
    {  784,   0, 220, 0.60f },
    { 1047, 110, 240, 0.60f },
    { 1319, 220, 260, 0.60f },
    { 1568, 330, 300, 0.50f },
};
const int TAG_MS     = 420;    // total length, the tail fades to silence
const int GRANTED_MS = 1300;

// low double buzz down: G3, D3
const Note DENIED[] = {
    { 196, 170, true }, { 0, 60, false },
    { 147, 320, true },
};

// The I2S driver queues 4 x 1024 samples (~256 ms, PDM.cpp): the amp must stay
// on until they are played, or the end of the sound is cut off.
const int DMA_SAMPLES = 4 * 1024;

// The amp rail is switched over I2C (PMU), so only from the main loop - never from
// sfx_task: two tasks on Wire can corrupt the PMU register that holds ALL rails.
volatile bool s_busy = false;    // from sfx_play() until the amp is off
volatile bool s_done = false;    // task finished, sfx_tick() may cut the amp
Sfx           s_what = Sfx::Tag;
volatile int  s_next = -1;       // sound asked for while another one was playing
float         s_amp  = 0.0f;

void write_note(const Note &n, int16_t *buf)
{
    int total = (int)((uint32_t)n.ms * RATE / 1000);
    int env   = ENV_MS * (int)RATE / 1000;
    if (env * 2 > total) env = total / 2;
    float phase  = 0.0f;
    float dphase = kTwoPi * (float)n.hz / (float)RATE;
    float a      = n.square ? s_amp * 0.30f : s_amp;   // square is louder: tame it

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

void write_bells(const Bell *bells, int n, int total_ms, int16_t *buf)
{
    struct Voice { float phase, dphase, env, k; int start; } v[MAX_BELLS];
    if (n > MAX_BELLS) n = MAX_BELLS;
    for (int b = 0; b < n; b++) {
        v[b].phase  = 0.0f;
        v[b].dphase = kTwoPi * (float)bells[b].hz / (float)RATE;
        v[b].env    = 1.0f;
        v[b].k      = expf(-1000.0f / ((float)bells[b].decay_ms * (float)RATE));
        v[b].start  = (int)((uint32_t)bells[b].at_ms * RATE / 1000);
    }
    const int total  = (int)((uint32_t)total_ms * RATE / 1000);
    const int attack = ENV_MS * (int)RATE / 1000;
    const int fade   = 40 * (int)RATE / 1000;          // last 40 ms down to zero

    for (int done = 0; done < total; ) {
        int k = (total - done < CHUNK) ? (total - done) : CHUNK;
        for (int i = 0; i < k; i++) {
            int   idx = done + i;
            float mix = 0.0f;
            for (int b = 0; b < n; b++) {
                int t = idx - v[b].start;
                if (t < 0) continue;
                float e = v[b].env;
                // overtones die faster than the base tone: bell, not beep
                float w = 0.72f * sinf(v[b].phase)
                        + 0.20f * e * sinf(2.0f * v[b].phase)
                        + 0.08f * e * e * sinf(3.0f * v[b].phase);
                if (t < attack) w *= (float)t / (float)attack;
                mix += w * e * bells[b].level;
                v[b].env   *= v[b].k;
                v[b].phase += v[b].dphase;
                if (v[b].phase >= kTwoPi) v[b].phase -= kTwoPi;
            }
            if (idx >= total - fade) mix *= (float)(total - 1 - idx) / (float)fade;
            buf[i] = (int16_t)(mix * s_amp);
        }
        instance.player.write(buf, k * sizeof(int16_t));
        done += k;
    }
}

void sfx_task(void *)
{
    vTaskDelay(pdMS_TO_TICKS(20));   // let the amp settle
    i2s_set_clk(I2S_NUM_1, RATE, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_MONO);

    int16_t buf[CHUNK];
    for (;;) {
        switch (s_what) {
        case Sfx::Tag:     write_bells(TAG, sizeof TAG / sizeof TAG[0], TAG_MS, buf); break;
        case Sfx::Granted: write_bells(GRANTED, sizeof GRANTED / sizeof GRANTED[0], GRANTED_MS, buf); break;
        case Sfx::Denied:  for (const Note &n : DENIED) write_note(n, buf); break;
        }
        // A full queue of silence: returns only when the sound itself has been played
        memset(buf, 0, sizeof buf);
        for (int i = 0; i < DMA_SAMPLES; i += CHUNK) instance.player.write(buf, sizeof buf);
        if (s_next < 0) break;
        s_what = (Sfx)s_next;        // e.g. the verdict came during the tag sound
        s_next = -1;
    }

    s_done = true;
    vTaskDelete(NULL);
}

}  // namespace

void sfx_tick()
{
    if (!s_done) return;
    s_done = false;
    // Alarm or music may have taken the speaker meanwhile: the amp is theirs now
    if (!alarm_chime_is_active() && !music_player_is_playing())
        instance.powerControl(POWER_SPEAK, false);
    s_busy = false;
    if (s_next >= 0) { Sfx n = (Sfx)s_next; s_next = -1; sfx_play(n); }   // came at the very end
}

bool sfx_is_busy() { return s_busy; }

void sfx_play(Sfx s)
{
    if (s_busy) { s_next = (int)s; return; }   // play it right after the current one
    if (alarm_chime_is_active())                                 return;  // alarm/timer owns I2S
    if (music_player_is_playing() || music_player_is_paused())   return;  // music owns I2S
    if (night_mode_active())                                     return;  // quiet hours

    int vol = music_player_get_volume();   // read here (main loop): may touch SD once
    if (vol <= 0) return;
    s_amp = PEAK * (float)vol / 100.0f;

    s_what = s;
    s_next = -1;
    s_busy = true;
    instance.powerControl(POWER_SPEAK, true);
    if (xTaskCreatePinnedToCore(sfx_task, "sfx", 4096, NULL, 1, NULL, 0) != pdPASS)
        s_done = true;            // sfx_tick() switches the amp off again
}