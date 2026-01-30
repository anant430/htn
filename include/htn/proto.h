#pragma once

#include <stddef.h>
#include <stdint.h>

/* ---- HTN wire protocol -------------------------------------------------
 * Fixed 8-byte big-endian header, then `payload_len` opaque bytes.
 *
 *   0        2      3      4                8
 *   +--------+------+------+----------------+
 *   | magic  | ver  | type |  payload_len   |
 *   +--------+------+------+----------------+
 *
 * Big-endian on the wire so a hex dump reads left-to-right and matches
 * every other network protocol; hosts of either endianness agree.
 * See docs/protocol.md for the full specification.
 * ---------------------------------------------------------------------- */

#define HTN_MAGIC 0x4854u /* 'H','T' */
#define HTN_VERSION 1u
#define HTN_HDR_SIZE 8u
#define HTN_MAX_PAYLOAD 8192u /* 8 KiB cap; reject anything larger */

typedef enum { HTN_PING = 1, HTN_PONG = 2, HTN_ECHO = 3, HTN_ERROR = 255 } htn_type_t;

typedef struct {
    uint16_t magic;
    uint8_t ver;
    uint8_t type;
    uint32_t payload_len;
} htn_header_t;

/* Serialize a header into an 8-byte big-endian buffer. */
void htn_header_encode(const htn_header_t *h, uint8_t out[HTN_HDR_SIZE]);

/* Parse an 8-byte big-endian buffer into a header.
 * Returns 0 on success, -1 if magic/ver/len are invalid. */
int htn_header_decode(const uint8_t in[HTN_HDR_SIZE], htn_header_t *out);

/* Human-readable name for a frame type ("PING", "ECHO", ... , "?"). */
const char *htn_type_name(uint8_t type);
