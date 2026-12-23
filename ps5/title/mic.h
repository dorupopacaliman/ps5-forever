/* The controller's microphone, shared by Voice-to-Text and WoW's own voice
 * chat. One thread owns the console port: it is open only while somebody
 * listens, and every listener gets every sample. 16-kHz signed-16 mono. */
#ifndef FOREVER_TITLE_MIC_H
#define FOREVER_TITLE_MIC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Starts listening from now on. Returns a listener, or -1. The port opens on
 * the microphone's thread; if that fails, reading reports it. */
int pw_mic_open(int user);
/* Copies up to count samples and returns how many. Waits up to wait_ms for the
 * first one and then returns 0. Negative: the microphone failed; close it. */
int pw_mic_read(int listener, int16_t *samples, unsigned count, unsigned wait_ms);
void pw_mic_close(int listener);
/* WoW's voice chat, through Wine (wine_ps5_title_runtime.microphone). Called
 * from the game's sound thread, so it never waits for anything. */
int pw_title_microphone(int16_t *samples, unsigned int count, int wanted);
/* Ends the thread; waits for it, but never long enough to hold up the exit. */
void pw_mic_shutdown(void);
#ifdef __cplusplus
}
#endif
#endif
