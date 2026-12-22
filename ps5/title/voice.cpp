/* Local-only transcription. Audio lives in memory until this hold ends;
 * diagnostics never include audio, token IDs, model output or exception text. */
#include "voice.h"
#include "voice-file.h"
#include "voice-model.h"
#include "voice-transcribe.h"
#include "whisper.h"
#include "ggml-backend.h"
#include "ggml-vulkan.h"
#include <cerrno>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <system_error>
#include <time.h>
#include <vector>

extern "C" int sceKernelDebugOutText(int, const char *);
extern "C" int scePthreadSetprio(pthread_t, int);
extern "C" int sceAudioInInit(void);
extern "C" int sceAudioInOpen(int, unsigned, unsigned, unsigned, unsigned, unsigned);
extern "C" int sceAudioInInput(int, void *);
extern "C" int sceAudioInClose(int);
/* The driver's count of free direct memory, which everything here shares. */
extern "C" uint64_t radv_ps5_memory_available_bytes(void);

namespace {
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
pthread_t recorder, decoder;
bool threads, stopping, requested, active, finishing, capture_closed = true, nonzero;
bool capture_error, output_ready, reported_load_error;
std::atomic<bool> selected_vulkan{false};
/* Only the decoder clears this, under lock before starting a new pass.
 * Whisper checks it between encoder/decoder steps without taking the lock. */
std::atomic<bool> cancel_decode{false};
bool decode_cancelled(void *) { return cancel_decode.load(std::memory_order_relaxed); }
bool capture_pending, audio_initialized;
int pending_handle = -1, audio_init_status;
unsigned pending_generation;
unsigned generation;
std::vector<float> audio;
pw_voice_result output;

uint64_t now_us()
{
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return uint64_t(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
}
/* With the lock held; at most this long, and less when something changes. */
void wait_ms(unsigned ms)
{
    timespec until{};
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += long(ms) * 1000000;
    if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
    pthread_cond_timedwait(&changed, &lock, &until);
}
void note(const char *event, unsigned id, size_t samples, int status, size_t units, uint64_t us)
{
    char line[256];
    std::snprintf(line, sizeof(line), "voice event=%s session=%u samples=%zu status=%d text_units=%zu elapsed_ms=%llu\n",
        event, id, samples, status, units, static_cast<unsigned long long>(us / 1000));
    sceKernelDebugOutText(0, line);
}
/* Whisper and GGML messages may contain decoded text. Do not forward them,
 * including library errors or exception what() strings, into the title log. */
void quiet_log(ggml_log_level, const char *text, void *)
{
    if (std::strstr(text, "whisper_backend_init_gpu: using Vulkan"))
        selected_vulkan.store(true, std::memory_order_relaxed);
}

void *record(void *)
{
    scePthreadSetprio(pthread_self(), 767);
    pthread_mutex_lock(&lock);
    while (!stopping)
    {
        while (!capture_pending && !stopping) pthread_cond_wait(&changed, &lock);
        if (stopping) break;
        const unsigned id = pending_generation;
        const int handle = pending_handle;
        capture_pending = false;
        pending_handle = -1;
        pthread_mutex_unlock(&lock);
        bool failed = handle < 0;
        while (!failed)
        {
            pthread_mutex_lock(&lock);
            const bool keep = !stopping && generation == id && requested;
            pthread_mutex_unlock(&lock);
            if (!keep) break;
            alignas(64) int16_t block[256];
            const int rc = sceAudioInInput(handle, block);
            pthread_mutex_lock(&lock);
            if (generation == id)
            {
                if (rc < 0) { capture_error = true; failed = true; }
                else
                {
                    nonzero |= voice_pcm_nonzero(block, 256) != 0;
                    try
                    {
                        const size_t at = audio.size();
                        audio.resize(at + 256);
                        for (unsigned i = 0; i < 256; i++) audio[at + i] = block[i] / 32768.0f;
                    }
                    catch (...) { capture_error = true; failed = true; }
                }
            }
            pthread_mutex_unlock(&lock);
        }
        if (handle >= 0) sceAudioInClose(handle);
        pthread_mutex_lock(&lock);
        if (generation == id)
        {
            capture_closed = true;
            capture_error |= failed;
            requested = false;
            pthread_cond_broadcast(&changed);
        }
    }
    const int unused_handle = capture_pending ? pending_handle : -1;
    capture_pending = false;
    pending_handle = -1;
    pthread_mutex_unlock(&lock);
    if (unused_handle >= 0) sceAudioInClose(unused_handle);
    return nullptr;
}

void note_model(const char *event, unsigned id, unsigned calls, uint64_t read_us, uint64_t us)
{
    char line[192];
    std::snprintf(line, sizeof(line), "voice event=%s session=%u free_mib=%llu reads=%u read_ms=%llu elapsed_ms=%llu\n",
        event, id, static_cast<unsigned long long>(radv_ps5_memory_available_bytes() >> 20), calls,
        static_cast<unsigned long long>(read_us / 1000), static_cast<unsigned long long>(us / 1000));
    sceKernelDebugOutText(0, line);
}
bool model_file(const char *path, uint64_t bytes)
{
    struct stat st{};
    return !stat(path, &st) && static_cast<uint64_t>(st.st_size) == bytes;
}
struct model_reader { voice_file file; uint64_t us; };
whisper_context *open_model(const char *path, const whisper_context_params &params, model_reader &reader)
{
    if (!voice_file_open(&reader.file, path)) return nullptr;
    whisper_model_loader loader{};
    loader.context = &reader;
    loader.read = [](void *context, void *out, size_t size) {
        auto &from = *static_cast<model_reader *>(context);
        const uint64_t start = now_us();
        const size_t got = voice_file_read(&from.file, out, size);
        from.us += now_us() - start;
        return got;
    };
    loader.eof = [](void *context) { return static_cast<model_reader *>(context)->file.ended; };
    loader.close = [](void *context) { voice_file_close(&static_cast<model_reader *>(context)->file); };
    whisper_context *ctx = nullptr;
    try { ctx = whisper_init_with_params(&loader, params); }
    catch (...) { voice_file_close(&reader.file); throw; }
    voice_file_close(&reader.file);
    return ctx;
}
whisper_context *load_model(unsigned id)
{
    const bool previous = !model_file(FOREVER_VOICE_MODEL_PATH, FOREVER_VOICE_MODEL_BYTES);
    if (previous && !model_file(FOREVER_VOICE_PREVIOUS_MODEL_PATH, FOREVER_VOICE_PREVIOUS_MODEL_BYTES))
    {
        if (!reported_load_error) { note("model_missing", id, 0, -1, 0, 0); reported_load_error = true; }
        return nullptr;
    }
    const char *path = previous ? FOREVER_VOICE_PREVIOUS_MODEL_PATH : FOREVER_VOICE_MODEL_PATH;
    const uint64_t start = now_us();
    whisper_context *ctx = nullptr;
    model_reader reader{};
    try
    {
        ggml_backend_reg_t vk = ggml_backend_vk_reg();
        if (vk && ggml_backend_reg_dev_count(vk))
        {
            selected_vulkan.store(false, std::memory_order_relaxed);
            auto params = whisper_context_default_params();
            params.use_gpu = true;
            params.gpu_device = 0;
            ctx = open_model(path, params, reader);
            if (ctx && !selected_vulkan.load(std::memory_order_relaxed)) { whisper_free(ctx); ctx = nullptr; }
        }
    }
    catch (...) { ctx = nullptr; }
    if (ctx) note_model(previous ? "previous_model_loaded" : "model_loaded", id, reader.file.calls, reader.us, now_us() - start);
    else if (!reported_load_error) { note("model_failed", id, 0, -1, 0, now_us() - start); reported_load_error = true; }
    return ctx;
}

size_t read_text(const char *path, char *text, size_t size)
{
    std::FILE *file = std::fopen(path, "r");
    size_t length = 0;
    if (file)
    {
        length = std::fread(text, 1, size - 1, file);
        std::fclose(file);
    }
    text[length] = 0;
    return length;
}
/* Read once per hold, so a menu change applies to the next hold. */
struct session_settings
{
    voice_language language;
    char prompt[VOICE_PROMPT_BYTES];
};
void load_settings(session_settings &settings)
{
    char text[2048];
    read_text(FOREVER_VOICE_SETTING_PATH, text, sizeof(text));
    settings.language = voice_setting_language(text);
    const bool words = read_text(FOREVER_VOICE_WORDS_PATH, text, sizeof(text)) != 0;
    voice_prompt(settings.language, words ? text : nullptr, settings.prompt, sizeof(settings.prompt));
}
void note_speech(unsigned id, const voice_span &span, int language)
{
    char line[160];
    std::snprintf(line, sizeof(line), "voice event=speech session=%u samples=%zu speech=%d gain_x10=%u language=%d\n",
        id, span.end - span.begin, span.speech, static_cast<unsigned>(span.gain * 10), language);
    sceKernelDebugOutText(0, line);
}
/* Codes only: exception text can quote library state. */
void note_decode_error(unsigned id, bool final, const char *kind, int code, bool retry)
{
    char line[160];
    std::snprintf(line, sizeof(line), "voice event=decode_error session=%u final=%d kind=%s code=%d retry=%d\n",
        id, final, kind, code, retry);
    sceKernelDebugOutText(0, line);
}
void *decode(void *)
{
    scePthreadSetprio(pthread_self(), 767);
    whisper_log_set(quiet_log, nullptr);
    ggml_log_set(quiet_log, nullptr);
    whisper_context *ctx = nullptr;
    std::vector<float> snapshot, frames;
    session_settings settings{};
    unsigned loaded_attempt = 0, configured = 0, reloaded = 0;
    voice_preview preview{};
    size_t preview_end = 0;
    constexpr size_t preview_min = 2 * 16000, preview_step = 8000;
    uint64_t next = 0, used = 0;
    try { frames.resize(4096); }
    catch (...) {}
    pthread_mutex_lock(&lock);
    while (!stopping)
    {
        const uint64_t now = now_us();
        if (active || !ctx) used = now;
        bool final = finishing && capture_closed;
        /* A loaded model holds most of a gigabyte that WoW may need. The next
         * hold loads it again, while the recorder already listens. */
        if (ctx && !active && !requested)
        {
            if (!voice_model_unload(now - used, radv_ps5_memory_available_bytes()))
            {
                wait_ms(500);
                continue;
            }
            const unsigned id = generation;
            pthread_mutex_unlock(&lock);
            note_model("model_unloaded", id, 0, 0, now - used);
            try { whisper_free(ctx); }
            catch (...) {}
            ctx = nullptr;
            pthread_mutex_lock(&lock);
            continue;
        }
        if (!active || (finishing && !capture_closed))
        {
            pthread_cond_wait(&changed, &lock);
            continue;
        }
        if (!final && configured == generation && now < next)
        {
            wait_ms(50);
            continue;
        }
        const unsigned id = generation;
        if (configured != id)
        {
            configured = id;
            preview = {};
            preview_end = 0;
            pthread_mutex_unlock(&lock);
            load_settings(settings);
            pthread_mutex_lock(&lock);
            if (stopping || generation != id || !active) continue;
            final = finishing && capture_closed;
        }
        /* Loading and inference run unlocked: the independent recorder keeps
         * the pre-roll and every block arriving during a cold model load. */
        if (!ctx && loaded_attempt != id && !capture_error)
        {
            loaded_attempt = id;
            pthread_mutex_unlock(&lock);
            ctx = load_model(id);
            pthread_mutex_lock(&lock);
            if (stopping || generation != id || !active) continue;
            final = finishing && capture_closed;
        }
        if (finishing && !capture_closed) continue;
        pw_voice_result result{};
        result.generation = id;
        result.final = final;
        result.failed = capture_error || !ctx;
        result.muted = !nonzero;
        size_t samples = audio.size();
        if (!final && !result.failed && (result.muted || samples < preview_min))
        {
            next = now + 100000;
            continue;
        }
        if (!result.failed && !result.muted)
        {
            try { snapshot.assign(audio.begin(), audio.end()); }
            catch (...) { result.failed = true; }
        }
        cancel_decode.store(false, std::memory_order_relaxed);
        pthread_mutex_unlock(&lock);
        uint64_t start = now_us();
        /* A partial with nothing new to show keeps the text already typed. */
        bool publish = true, broken = false;
        if (!result.failed && !result.muted)
        {
            voice_span span{0, snapshot.size(), 1.0f, 1};
            if (!frames.empty()) span = voice_condition(snapshot.data(), snapshot.size(), frames.data(), frames.size());
            int detected = -1;
            /* Don't confirm a guess by decoding the same trailing silence
             * again. Short messages go straight to the full final pass. */
            if (span.speech && !decode_cancelled(nullptr) &&
                (final || (span.end - span.begin >= preview_min && span.end >= preview_end + preview_step)))
            {
                const voice_decode request{snapshot.data() + span.begin, span.end - span.begin, final,
                    settings.language, settings.prompt, decode_cancelled};
                const char *kind = nullptr; /* the exception type */
                int code = 0;
                try { code = voice_transcribe(ctx, &request, result.text, sizeof(result.text), &detected); }
                catch (const std::system_error &e) { kind = "system"; code = e.code().value(); result.failed = true; }
                catch (const std::bad_alloc &) { kind = "memory"; result.failed = true; }
                catch (...) { kind = "other"; result.failed = true; }
                if (code) result.failed = true;
                /* A release or a new press stops a pass on purpose; an
                 * exception never does. */
                broken = result.failed && (kind || !decode_cancelled(nullptr));
                if (broken) note_decode_error(id, final, kind ? kind : "whisper", code, reloaded != id);
                if (!final)
                {
                    preview_end = span.end;
                    if (result.failed) publish = false;
                    else voice_preview_update(&preview, result.text);
                }
            }
            if (broken)
            {
                /* Never reuse a context after a failed pass: its graphs and
                 * buffers may be half built. Reload once per recording, which
                 * also lets a failed final pass deliver its text after all. */
                try { whisper_free(ctx); }
                catch (...) {}
                ctx = nullptr;
                if (reloaded != id)
                {
                    reloaded = id;
                    loaded_attempt = 0;
                    pthread_mutex_lock(&lock);
                    next = 0;
                    continue;
                }
            }
            if (final) note_speech(id, span, detected);
            if (!result.failed && !result.text[0])
            {
                result.muted = 1;
                publish = final;
            }
            /* Bound the text by the inline IME's capacity and finish on a
             * complete UTF-8 codepoint; corrections retain this same text. */
            uint16_t bounded[VOICE_TEXT_UNITS];
            unsigned units = voice_utf16(result.text, bounded, VOICE_TEXT_UNITS - 8);
            voice_utf8(bounded, units, result.text, sizeof(result.text));
        }
        uint16_t units[VOICE_TEXT_UNITS];
        unsigned length = voice_utf16(result.text, units, VOICE_TEXT_UNITS);
        const uint64_t elapsed = now_us() - start;
        if (!decode_cancelled(nullptr))
            note(final ? "final" : "partial", id, samples, result.failed ? -1 : result.muted ? 1 : 0, length, elapsed);
        pthread_mutex_lock(&lock);
        if (publish && !stopping && generation == id && active && (final || !finishing))
        {
            output = result;
            output_ready = true;
            if (final || result.failed)
            {
                output.final = true;
                active = finishing = requested = false;
                /* Do not free the vector while a recorder appends. Capacity
                 * is reused; samples are overwritten/cleared at next press. */
                if (capture_closed) audio.clear();
                pthread_cond_broadcast(&changed);
            }
        }
        /* Previews take at most half of the GPU time the game shares. */
        next = start + (2 * elapsed > 700000 ? 2 * elapsed : 700000);
    }
    audio.clear();
    pthread_mutex_unlock(&lock);
    if (ctx) whisper_free(ctx);
    return nullptr;
}
}

/* GGML's optional debugger and libc++ path discovery must fail closed in a
 * title, never issue desktop syscalls or spawn another executable. */
extern "C" pid_t forever_voice_fork(void) { errno = ENOSYS; return -1; }
extern "C" long forever_voice_pathconf(const char *, int) { errno = ENOSYS; return -1; }

extern "C" void pw_voice_capture(int user)
{
    pthread_mutex_lock(&lock);
    if (stopping) { pthread_mutex_unlock(&lock); return; }
    cancel_decode.store(true, std::memory_order_relaxed);
    ++generation;
    if (!generation) ++generation;
    audio.clear();
    nonzero = capture_error = output_ready = active = finishing = false;
    try { if (audio.capacity() < 480000) audio.reserve(480000); }
    catch (...) { capture_error = true; }
    requested = true;
    capture_closed = false;
    if (!threads)
    {
        int rc = pthread_create(&recorder, nullptr, record, nullptr);
        if (!rc)
        {
            rc = pthread_create(&decoder, nullptr, decode, nullptr);
            if (!rc) threads = true;
            else
            {
                stopping = true;
                requested = false;
                pthread_cond_broadcast(&changed);
                pthread_mutex_unlock(&lock);
                pthread_join(recorder, nullptr);
                pthread_mutex_lock(&lock);
                stopping = false;
            }
        }
        if (rc) { requested = false; capture_closed = true; capture_error = true; }
    }
    if (threads)
    {
        /* Open on the physical press edge, not after the 400-ms classifier
         * or cold model load. The recorder exclusively owns it after wake. */
        if (capture_pending && pending_handle >= 0) sceAudioInClose(pending_handle);
        if (!audio_initialized) { audio_init_status = sceAudioInInit(); audio_initialized = true; }
        pending_handle = audio_init_status < 0 ? audio_init_status : sceAudioInOpen(user, 1, 0, 256, 16000, 0);
        pending_generation = generation;
        capture_pending = true;
    }
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}
extern "C" void pw_voice_start(void)
{
    pthread_mutex_lock(&lock);
    active = true;
    const unsigned id = generation;
    if (!threads)
    {
        output = {};
        output.generation = generation;
        output.final = output.failed = 1;
        output_ready = true;
        active = false;
    }
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    note("start", id, 0, 0, 0, 0);
}
extern "C" void pw_voice_finish(void)
{
    pthread_mutex_lock(&lock);
    requested = false;
    if (active && !finishing)
    {
        cancel_decode.store(true, std::memory_order_relaxed);
        output_ready = false; /* A queued preview must not appear on release. */
    }
    finishing = active;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}
extern "C" void pw_voice_discard(void)
{
    pthread_mutex_lock(&lock);
    cancel_decode.store(true, std::memory_order_relaxed);
    ++generation;
    requested = active = finishing = output_ready = false;
    audio.clear();
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}
extern "C" int pw_voice_poll(pw_voice_result *result)
{
    int ready = 0;
    if (pthread_mutex_trylock(&lock)) return 0;
    if (output_ready) { *result = output; output_ready = false; ready = 1; }
    pthread_mutex_unlock(&lock);
    return ready;
}
extern "C" void pw_voice_shutdown(void)
{
    pthread_mutex_lock(&lock);
    stopping = true;
    cancel_decode.store(true, std::memory_order_relaxed);
    requested = false;
    pthread_cond_broadcast(&changed);
    bool join = threads;
    pthread_mutex_unlock(&lock);
    if (join) { pthread_join(recorder, nullptr); pthread_join(decoder, nullptr); }
    pthread_mutex_lock(&lock);
    threads = false;
    std::vector<float>().swap(audio);
    pthread_mutex_unlock(&lock);
}
