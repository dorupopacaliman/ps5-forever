/* Forever Launcher native add-on worker wire protocol. */
#ifndef FOREVER_ADDON_WORKER_PROTOCOL_H
#define FOREVER_ADDON_WORKER_PROTOCOL_H

/* 9142 is Savage Wind's storage broker, which outlives its game */
#define AW_PORT 9143u
#define AW_MAGIC 0x31574146u /* "FAW1" little-endian */
#define AW_VERSION 2u
#define AW_TOKEN_BYTES 64u
#define AW_OPERATION_ID_BYTES 32u
#define AW_CHALLENGE_BYTES 32u
#define AW_CHUNK_BYTES (1u << 20)
#define AW_HELLO_BYTES 8u
#define AW_CHALLENGE_REPLY_BYTES 40u
#define AW_AUTH_BYTES 32u
#define AW_AUTH_REPLY_BYTES 44u
#define AW_STARTUP_BYTES 72u
#define AW_REQUEST_BYTES 88u
#define AW_REPLY_BYTES 100u

#define AW_COMMAND_PROBE 1u
#define AW_COMMAND_STORE 2u
#define AW_COMMAND_EXTRACT 3u
#define AW_COMMAND_CLEAN 4u
#define AW_COMMAND_CLEAN_ALL 5u
#define AW_COMMAND_QUIT 6u
#define AW_COMMAND_ACTIVATE 7u
/* ACTIVATE with limit = 1 replaces nothing: an existing folder refuses all. */
/* Read only, and beside a running job. LIST answers one PROGRESS per file:
 * done = size, total = modified, files = drive, path = name. READ is asked with
 * limit = drive, expected_size = length of the name, then the name; after READY
 * (done = size, total = modified) every {u64 offset, u32 length} is answered by
 * {i32 bytes or -errno, bytes}; length 0 ends it. */
#define AW_COMMAND_USB_LIST 8u
#define AW_COMMAND_USB_READ 9u

#define AW_PHASE_READY 1u
#define AW_PHASE_PROGRESS 2u
#define AW_PHASE_COMPLETE 3u

#define AW_NATIVE_ROOT "/data/forever/prefix/drive_c/Forever/AddonStaging"
#define AW_WINDOWS_ROOT "C:\\Forever\\AddonStaging"
#define AW_USB_ROOT "/mnt" /* usb0 to usb7 */
#define AW_USB_DRIVES 8u
#define AW_USB_NAME_BYTES 255u
#define AW_RELATIVE_ELF "addon-worker.elf"

/* The same program with another startup frame, of the same size, replaces the
 * launcher's own files and ends: no service, no staging root, no token. The frame
 * is {u32 magic, u32 version, u32 command, u32 0, u64 size, sha256[32]}, the
 * rest zero. It is answered on the same connection with replies as above:
 * PROGRESS, then one COMPLETE whose path is the reason of a failure. An older or
 * newer launcher may finish the update, so the frame and the files stay as is.
 *
 * STAGE is given the release's ZIP file, STAGE_PARTS only its index, whose size
 * and hash are then in the frame. It asks for each part of the ZIP that it needs
 * with a READY: done = offset, total = length, files and write_ms = bytes asked
 * for before and in all, and the hash. The launcher answers with one byte: 1 when
 * the part is in AW_UPDATE_PART, 0 to stop, which it may also send at any time. */
#define AW_UPDATE_MAGIC 0x31505546u /* "FUP1" little-endian */
#define AW_UPDATE_VERSION 1u
#define AW_UPDATE_STAGE 1u
#define AW_UPDATE_APPLY 2u
#define AW_UPDATE_STAGE_PARTS 3u
#define AW_UPDATE_PORT 9144u /* held while it runs, so that there is one at a time */
#define AW_UPDATE_FOLDER "/data/forever/update"
#define AW_UPDATE_ARCHIVE AW_UPDATE_FOLDER "/PPSA99030.zip"
#define AW_UPDATE_INDEX AW_UPDATE_FOLDER "/PPSA99030.files"
#define AW_UPDATE_PART AW_UPDATE_FOLDER "/part"
#define AW_UPDATE_DIRECTORY ".forever-update" /* in the launcher's folder */
#define AW_UPDATE_PLAN "plan"
#define AW_UPDATE_APPLYING "applying"
#define AW_TITLE_ID "PPSA99030"

/* The index of a release (release/package.py): this text, {u64 files, u64 where
 * the ZIP's central directory begins}, the SHA-256 of the whole ZIP that it is
 * for (the launcher compares it with that of the release), one SHA-256 for each file's part of the
 * ZIP in its order, from its local header to the next one, and then the ZIP from
 * the central directory to its end. */
#define AW_INDEX_MAGIC "FUPLIST1"
#define AW_INDEX_ZIP_HASH 24u /* where that is */
#define AW_INDEX_HEADER_BYTES 56u
#define AW_INDEX_MAX_BYTES (8u << 20)

#endif
