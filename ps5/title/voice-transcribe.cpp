/* Local-only decoding: no audio, tokens or text reach any log from here. */
#include "voice-transcribe.h"
#include "whisper.h"
#include <cstdint>
#include <cstring>

static int decode(whisper_context *ctx, const voice_decode *request, const char *prompt,
                  char *text, size_t size)
{
    const bool final = request->final;
    auto params = whisper_full_default_params(final ? WHISPER_SAMPLING_BEAM_SEARCH : WHISPER_SAMPLING_GREEDY);
    params.n_threads = 2;
    params.abort_callback = request->abort_callback;
    params.language = request->language == VOICE_LANGUAGE_ENGLISH ? "en" : "auto";
    params.detect_language = false;
    params.translate = false;
    params.no_context = true;
    params.single_segment = true;
    params.no_timestamps = true;
    params.print_special = params.print_progress = params.print_realtime = params.print_timestamps = false;
    /* Captions such as [Music] or (laughs) are never chat text. */
    params.suppress_blank = true;
    params.suppress_nst = true;
    params.initial_prompt = prompt && *prompt ? prompt : nullptr;
    params.max_tokens = voice_max_tokens(request->count);
    if (final)
    {
        /* The model was trained on whole 30-s windows: a cut window is only
         * for live previews. Keep beam search, but limit low-confidence
         * fallback to two retries (0.4 and 0.8) instead of five. */
        params.audio_ctx = 0;
        params.beam_search.beam_size = 5;
        params.temperature = 0;
        params.temperature_inc = 0.4f;
    }
    else
    {
        params.audio_ctx = voice_audio_ctx(request->count);
        params.temperature = params.temperature_inc = 0;
        params.greedy.best_of = 1;
    }
    if (const int rc = whisper_full(ctx, params, request->pcm, static_cast<int>(request->count))) return rc;
    size_t used = 0;
    for (int i = 0; i < whisper_full_n_segments(ctx); i++)
    {
        const char *segment = whisper_full_get_segment_text(ctx, i);
        while (segment && *segment && used + 1 < size) text[used++] = *segment++;
        if (used + 1 < size && i + 1 < whisper_full_n_segments(ctx)) text[used++] = ' ';
    }
    text[used] = 0;
    voice_clean_text(text, request->language == VOICE_LANGUAGE_ENGLISH);
    voice_trim_repetition(text);
    return 0;
}

int voice_transcribe(whisper_context *ctx, const voice_decode *request, char *text, size_t size,
                     int *language_id)
{
    if (language_id) *language_id = -1;
    if (!size) return -1;
    text[0] = 0;
    if (!ctx || !request || request->count > INT32_MAX) return -1;
    if (const int rc = decode(ctx, request, request->prompt, text, size)) return rc;
    if (voice_prompt_echo(request->prompt, text))
    {
        /* Someone may really have said it: listen again without the prompt
         * and keep the text only if that hears much the same words. */
        char unprompted[VOICE_TEXT_BYTES] = "";
        if (request->final)
            if (const int rc = decode(ctx, request, nullptr, unprompted, sizeof(unprompted)))
            {
                text[0] = 0;
                return rc;
            }
        if (!voice_words_agree(text, unprompted)) text[0] = 0;
    }
    if (language_id) *language_id = whisper_full_lang_id(ctx);
    return 0;
}
