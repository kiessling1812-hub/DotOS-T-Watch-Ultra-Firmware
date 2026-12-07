#pragma once
//
// sfx.h - short one-shot sound effects on the shared I2S speaker.
// Synthesised tones, no SD files. Non-blocking (own FreeRTOS task).
// Skipped while the speaker is busy (alarm/timer chime, music) and during
// Night mode. Loudness follows the music player's volume setting.

enum class Sfx { Granted, Denied };

void sfx_play(Sfx s);