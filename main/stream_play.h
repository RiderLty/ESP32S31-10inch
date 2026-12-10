/*
 * Streaming playback (protocol v2, docs/stream_protocol.md section 2).
 *
 * The PSRAM pool is split into fixed-size slots, one JPEG per slot.  The
 * protocol task is the only producer (it reads frames straight into slots),
 * the stream task the only consumer (decodes + shows at a fixed frame rate).
 * The host is flow-controlled with "CR <consumed> <slots>" credit lines.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Hand the shared PSRAM pool to the stream player (once, at start-up). */
void stream_init(uint8_t *pool, size_t pool_size);

/** True between STREAM_START and STOP / end of playback. */
bool stream_active(void);

/** STREAM_START: drop any running stream, start a new one and reply
 *  "OK 6 <seq> slots=.. slot_bytes=.." + the initial "CR 0 <slots>". */
void stream_start(uint16_t seq, uint32_t frame_interval_us, uint16_t prebuffer_frames);

/** Maximum accepted SFRM payload (JPEG bytes); larger lengths are protocol
 *  errors and must not be drained blindly. */
uint32_t stream_max_frame_len(void);

/** SFRM step 1: slot to read `len` JPEG bytes into, or NULL if the frame must
 *  be drained and dropped (no stream, too big, host ignored its credits). */
uint8_t *stream_frame_begin(uint32_t len);

/** SFRM step 2: the slot returned by stream_frame_begin() is filled. */
void stream_frame_commit(uint16_t seq, uint32_t len);

/** SFRM that was drained instead of stored (counts as consumed). */
void stream_frame_reject(uint16_t seq);

/** STREAM_END: play out what is buffered, then "EVT stream_done". */
void stream_end(void);

/** Stop immediately and drop the buffer; blocks until the task is gone. */
void stream_stop(void);
