// haptic.cpp - see haptic.h.
#include "haptic.h"

#include <Arduino.h>
#include <Preferences.h>
#include <LilyGoLib.h>   // instance, setHapticEffects()

namespace {

const char *const NS = "argushaptic";
uint8_t s_pct = HAPTIC_DEFAULT_PCT;
bool    s_night = false;   // Night time: play the silent effect instead of the saved buzz

// Map 0..100% onto the DRV2605 "Buzz" effects of library 1 (ERM), which the
// firmware selects at init. The ladder is graded 20/40/60/80/100%; 0 selects
// effect 0, which plays nothing (silent). Buzz reads as a clear, even vibration
// for a wrist alert, unlike the sharp stock effect.
uint8_t effect_for(uint8_t pct)
{
    if (pct == 0)   return 0;    // silent
    if (pct <= 25)  return 51;   // Buzz 5 - 20%
    if (pct <= 45)  return 50;   // Buzz 4 - 40%
    if (pct <= 65)  return 49;   // Buzz 3 - 60%
    if (pct <= 85)  return 48;   // Buzz 2 - 80%
    return 47;                   // Buzz 1 - 100%
}

// Set while the stronger library is loaded for a "tag read" / "timer" buzz.
bool     s_strong_lib = false;
uint32_t s_strong_ms  = 0;      // when it started
uint32_t s_strong_len = 0;      // when the normal library may come back

// Two pulses of one ROM effect with a pause. The DRV2605 plays it by itself.
void play_strong(uint8_t effect, uint8_t pause_10ms, uint32_t len_ms)
{
    if (!(instance.getDeviceProbe() & HW_DRV_ONLINE)) return;
    instance.drv.selectLibrary(2);           // tuned for 3 V motors (1 = 1.3 V, weaker)
    instance.drv.setWaveform(0, effect);
    instance.drv.setWaveform(1, 0x80 | pause_10ms);
    instance.drv.setWaveform(2, effect);
    instance.drv.setWaveform(3, 0);          // end
    instance.drv.run();
    s_strong_lib = true;
    s_strong_ms  = millis();
    s_strong_len = len_ms;
}

void apply() { instance.setHapticEffects(s_night ? 0 : effect_for(s_pct)); }

}  // namespace

void haptic_boot_restore()
{
    Preferences p;
    if (p.begin(NS, true)) { s_pct = p.getUChar("pct", HAPTIC_DEFAULT_PCT); p.end(); }
    if (s_pct > 100) s_pct = 100;
    apply();
}

void haptic_set_intensity(uint8_t pct)
{
    if (pct > 100) pct = 100;
    s_pct = pct;
    apply();
    Preferences p;
    if (p.begin(NS, false)) { p.putUChar("pct", s_pct); p.end(); }
}

uint8_t haptic_get_intensity() { return s_pct; }

void haptic_reapply() { apply(); }

void haptic_force_max() { instance.setHapticEffects(47); }   // Buzz 1 / 100%

// DRV2605 ROM library 1 effect 7 = "Soft Bump 100%": a single soft nudge rather
// than the sustained Buzz, so a ringing alarm or an incoming call feels calm.
static constexpr uint8_t SOFT_ALERT_EFFECT = 7;

void haptic_force_gentle() { instance.setHapticEffects(SOFT_ALERT_EFFECT); }

void haptic_set_night(bool on)
{
    s_night = on;
    apply();
}

// The DRV2605 plays the whole sequence by itself (play_strong). All I2C stays on the main loop:
// Wire reads are not safe from two tasks, and a mixed-up read once switched the
// display, haptic and SD rails off.
void haptic_tag_read()
{
    if (s_night || s_pct == 0 || s_strong_lib) return;
    play_strong(14, 12, 1500);               // Strong Buzz 100%, 120 ms pause
}

void haptic_timer_buzz()
{
    if (s_pct == 0) return;
    play_strong(15, 15, 2200);               // 750 ms Alert 100%, 150 ms pause
}

void haptic_stop()
{
    if (!s_strong_lib) return;
    instance.drv.stop();
    instance.drv.selectLibrary(1);
    s_strong_lib = false;
}

void haptic_tick()
{
    if (!s_strong_lib || millis() - s_strong_ms < s_strong_len) return;
    instance.drv.selectLibrary(1);           // everything else feels as before
    s_strong_lib = false;
}

void haptic_alert_soft()
{
    if (s_night) return;   // Night time: an incoming call stays silent too
    instance.setHapticEffects(SOFT_ALERT_EFFECT);
    instance.vibrator();
    apply();   // restore the user's configured buzz for everything else
}
