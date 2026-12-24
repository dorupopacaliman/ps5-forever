/* Device-independent Voice-to-Text policy; no audio, platform or Wine calls. */
#ifndef FOREVER_VOICE_STATE_H
#define FOREVER_VOICE_STATE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define VOICE_HOLD_US 400000u
#define VOICE_MOVE_UNITS 80
#define VOICE_TEXT_UNITS 512
#define VOICE_TEXT_BYTES (VOICE_TEXT_UNITS * 4 + 1)

enum voice_action
{
    VOICE_CAPTURE = 1u, VOICE_DISCARD = 2u, VOICE_START = 4u,
    VOICE_FINISH = 8u, VOICE_CLICK = 16u,
};
enum voice_hold_phase { VOICE_IDLE, VOICE_PASSTHROUGH, VOICE_DEFERRED, VOICE_DRAG, VOICE_RECORDING };
struct voice_hold
{
    enum voice_hold_phase phase;
    uint64_t pressed_us;
    int x, y;
    unsigned touches, touch_id;
    uint64_t max_move_squared;
    int enabled;
};
struct voice_hold_result
{
    unsigned actions;
    int suppress_touch, suppress_motion;
    enum voice_hold_phase ended;
};
/* enabled is sampled only at the physical down edge. Initial two-finger
 * presses are never deferred; contact changes during a press rebase motion. */
struct voice_hold_result voice_hold_update(struct voice_hold *, int down, int connected,
    unsigned touches, unsigned touch_id, int x, int y, uint64_t now_us, int enabled);
/* Maximum radial excursion, rounded up to an integer touch unit for logging. */
unsigned voice_hold_max_move(const struct voice_hold *);
int voice_setting_enabled(const char *text);
/* voice_language=en selects English; anything else, including no token, is Auto. */
enum voice_language { VOICE_LANGUAGE_AUTO, VOICE_LANGUAGE_ENGLISH };
enum voice_language voice_setting_language(const char *text);
unsigned voice_audio_ctx(size_t samples);
unsigned voice_max_tokens(size_t samples);
int voice_pcm_nonzero(const int16_t *samples, size_t count);
/* Whether to give back the memory of a model nobody is speaking to. WoW and
 * the graphics driver draw on the same pool, and WoW hangs when it runs out:
 * the less is free, the sooner. A crowd coming into view can take 1.5 GiB in
 * seconds. free_bytes 0 (unknown) counts as low. */
#define VOICE_MODEL_IDLE_US UINT64_C(300000000)
#define VOICE_MODEL_SHORT_IDLE_US UINT64_C(30000000)
#define VOICE_MODEL_SHORT_BYTES (UINT64_C(2) << 30)
#define VOICE_MODEL_LOW_BYTES (UINT64_C(1) << 30)
int voice_model_unload(uint64_t idle_us, uint64_t free_bytes);
/* Only matching words from successive previews of this hold reach chat.
 * The final transcript always replaces the draft independently. */
struct voice_preview { char previous[VOICE_TEXT_BYTES]; size_t shown; };
void voice_preview_update(struct voice_preview *, char text[VOICE_TEXT_BYTES]);

/* 16 kHz mono conditioning before Whisper. voice_condition high-passes pcm in
 * place, finds the padded span with sustained voice energy, and applies a
 * bounded gain to it. frames is scratch of frame_capacity floats (any size;
 * frames widen to fit). speech is 0 for silence or a level with no voice in it. */
#define VOICE_FRAME_SAMPLES 320u
struct voice_span { size_t begin, end; float gain; int speech; };
struct voice_span voice_condition(float *pcm, size_t count, float *frames, size_t frame_capacity);
/* Drops invalid UTF-8, controls, U+FFFD, music marks and bracketed sound
 * captions such as [BLANK_AUDIO] or (music); collapses spaces and trims.
 * latin keeps only Latin letters and common punctuation (English mode). */
void voice_clean_text(char *text, int latin);
/* Whisper's initial prompt: it continues a prompt's spelling and style.
 * English starts with chat-style game terms; words (the user's file text or
 * NULL: entries split by lines, commas or semicolons; # lines are comments)
 * follow in either mode. Returns the length; whole entries only. */
#define VOICE_PROMPT_BYTES 640
size_t voice_prompt(enum voice_language language, const char *words, char *out, size_t size);
/* Unclear speech can make Whisper repeat part of the prompt instead, usually
 * its end. True when text is only such a piece, of two words or more, starting
 * in the built-in English part: the user's own words are likely real speech. */
int voice_prompt_echo(const char *prompt, const char *text);
/* True when at least half of the words of text are also in other. */
int voice_words_agree(const char *text, const char *other);

/* Pending controls emit an ordered action list. Buttons are ScePad bits. */
enum voice_pending_action { VOICE_SEND, VOICE_CANCEL, VOICE_EDIT, VOICE_ESCAPE,
    VOICE_ENTER, VOICE_PREFIX, VOICE_RETYPE };
/* prefix 0 leaves WoW's own current channel alone; sent is the channel of the
 * last message, where the next recording starts, or 0 when only WoW knows it. */
struct voice_pending { int active, listening; unsigned prefix, previous, swallowed, sent; };
struct voice_pending_result
{
    unsigned consumed, count;
    enum voice_pending_action actions[4];
};
/* in_box: into a text box the player had selected, which keeps its channel.
 * Shoulder buttons work from recording through final edit admission.
 * Sending and editing only become available after admission. */
void voice_pending_listen(struct voice_pending *, int in_box);
void voice_pending_begin(struct voice_pending *);
void voice_pending_end(struct voice_pending *);
struct voice_pending_result voice_pending_update(struct voice_pending *, unsigned buttons,
    int keyboard, int new_hold);
const char *voice_prefix(unsigned index);
/* Any message sent, by voice or not. text is NULL for one spoken as is;
 * otherwise what was written by hand, where only a known prefix names the
 * channel. WoW remembers the rest by itself, whispers and their target
 * included, but not Yell. */
void voice_pending_sent(struct voice_pending *, const char *text);

/* UTF-16 append units and scalar Backspaces; common prefixes never split a
 * surrogate pair. Invalid UTF-8 becomes U+FFFD. CR/LF become spaces. */
struct voice_delta { unsigned erase, length; uint16_t text[VOICE_TEXT_UNITS]; };
unsigned voice_utf16(const char *, uint16_t *, unsigned capacity);
size_t voice_utf8(const uint16_t *, unsigned length, char *, size_t capacity);
void voice_text_delta(const uint16_t *old, unsigned old_length,
    const uint16_t *text, unsigned length, struct voice_delta *);
/* In-place, consecutive repeated word n-grams only; preserves other prose. */
void voice_trim_repetition(char *text);
#ifdef __cplusplus
}
#endif
#endif
