/* The speech model's file, read in large pieces. Whisper's own reader goes
 * through a std::ifstream, which with this libc++ reads 4 KiB at a time: some
 * 140,000 calls for the model. No platform calls, so the host can test it. */
#ifndef FOREVER_VOICE_FILE_H
#define FOREVER_VOICE_FILE_H
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define VOICE_FILE_BUFFER ((size_t)1 << 20)
#define VOICE_FILE_PIECE ((size_t)4 << 20) /* the most asked for in one call */
struct voice_file
{
    int fd;
    bool ended; /* a read ran past the end, as std::ios::eofbit */
    size_t at, have;
    unsigned char *buffer;
    unsigned calls;
};

static inline void voice_file_close(struct voice_file *file)
{
    if (file->fd >= 0) close(file->fd);
    free(file->buffer);
    file->fd = -1;
    file->buffer = NULL;
    file->at = file->have = 0;
}
static inline bool voice_file_open(struct voice_file *file, const char *path)
{
    memset(file, 0, sizeof(*file));
    file->fd = open(path, O_RDONLY);
    file->buffer = (unsigned char *)malloc(VOICE_FILE_BUFFER);
    if (file->fd >= 0 && file->buffer) return true;
    voice_file_close(file);
    return false;
}
static inline size_t voice_file_fetch(struct voice_file *file, unsigned char *out, size_t size)
{
    ssize_t got;
    if (size > VOICE_FILE_PIECE) size = VOICE_FILE_PIECE;
    do { file->calls++; got = read(file->fd, out, size); } while (got < 0 && errno == EINTR);
    if (got <= 0) file->ended = true;
    return got > 0 ? (size_t)got : 0;
}
/* The bytes read: fewer than size only at the end or after an error, and the
 * rest of out is then zero, so a short file never yields leftover memory. */
static inline size_t voice_file_read(struct voice_file *file, void *output, size_t size)
{
    unsigned char *out = (unsigned char *)output;
    size_t done = 0;
    while (done < size && !file->ended)
    {
        if (file->at < file->have)
        {
            const size_t left = file->have - file->at, part = left < size - done ? left : size - done;
            memcpy(out + done, file->buffer + file->at, part);
            file->at += part;
            done += part;
        }
        else if (size - done >= VOICE_FILE_BUFFER) done += voice_file_fetch(file, out + done, size - done);
        else
        {
            file->at = 0;
            file->have = voice_file_fetch(file, file->buffer, VOICE_FILE_BUFFER);
        }
    }
    if (done < size) memset(out + done, 0, size - done);
    return done;
}
#endif
