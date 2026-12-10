#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Serial screen protocol
 * ----------------------
 * Every message is:  "P4SC" | u8 type | u16 seq | u32 len | payload
 *
 *   type 1 FRM   payload: u16 delay_ms | JPEG bytes (already 800x1280)
 *   type 2 PLAY  payload: u16 loops (0 = forever)
 *   type 3 STOP  payload: -
 *   type 4 CLEAR payload: -            (stop playback, black screen)
 *   type 5 RESET payload: -            (stop playback, empty the frame pool)
 *   type 6 STREAM_START payload: u32 frame_interval_us | u16 prebuffer_frames
 *   type 7 SFRM  payload: JPEG bytes   (stream frame, seq = send counter)
 *   type 8 STREAM_END payload: -
 *   type 9 STANDBY payload: -          (stop, black screen, panel DISPOFF)
 *   type 10 WAKE payload: -            (panel DISPON, black screen)
 *
 * STREAM_START, PLAY and FRM automatically leave standby (WAKE) before they
 * run, so a normal host stream does not need an explicit WAKE.
 *
 * Full specification (credits, events): docs/stream_protocol.md.
 *
 * All replies travel back over the USB CDC channel, one text line each:
 *   "OK <type> <seq> frames=<n> free=<bytes>"   after messages 1-5, 8-10
 *   "OK 6 <seq> slots=<n> slot_bytes=<b>"       after STREAM_START
 *   "CR <consumed> <slots>"                     stream credits
 *   "EVT stats ..." / "EVT sstats ..."          pool / stream statistics
 *   "EVT done" / "EVT empty" / "EVT stream_done" / "EVT underrun ..." / "EVT stall"
 *
 * Both modes play from the board's own clock: USB jitter never affects the
 * frame timing.
 */

/** Send one text line to the host (thread safe, printf style). */
void screen_reply(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/** Start the protocol parser + player (also starts the PSRAM frame pool). */
void screen_proto_start(void);

/** Enter standby (black + panel off / backlight off) programmatically. */
void screen_proto_standby(void);

/** True between STANDBY and WAKE (also set by the boot-time standby mode). */
bool screen_proto_in_standby(void);

/** Free heap of the JPEG frame pool, in bytes. */
size_t screen_pool_free(void);
