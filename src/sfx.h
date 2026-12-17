#pragma once
//
// sfx.h - short one-shot sound effects on the shared I2S speaker.
// Synthesised tones, no SD files. Non-blocking (own FreeRTOS task).
// Skipped while the speaker is busy (alarm/timer chime, music) and during
// Night mode. Loudness follows the music player's volume setting.

enum class Sfx { Tag, Granted, Denied };   // Tag = NFC tag was read

void sfx_play(Sfx s);
void sfx_tick();      // every loop(): switches the amp off after a sound
bool sfx_is_busy();   // a sound is playing: no light sleep until it ends