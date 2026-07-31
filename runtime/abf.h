/*
 * ABF — Ashy Binary Format v1
 *
 * Invented format. Not ELF. Not WASM. Not Python bytecode.
 * Designed for minimum size. Every byte counts.
 *
 * File layout:
 *   [0..3]  Magic: 'A' 'B' 'F' 0x01
 *   [4..5]  String table size  (uint16_t LE)
 *   [6..7]  Code size          (uint16_t LE)
 *   [8..8+st_size-1]  String table (null-separated strings)
 *   [8+st_size..]     Code
 *
 * All integers little-endian.
 * String IDs are byte offsets into the string table.
 */

#pragma once
#include <stdint.h>

#define ABF_MAGIC0 'A'
#define ABF_MAGIC1 'B'
#define ABF_MAGIC2 'F'
#define ABF_VERSION 0x01

/* ── Opcodes ─────────────────────────────────────────────────── */
#define OP_HALT     0x00  /* 1 byte  — stop */
#define OP_PUSH_S   0x01  /* 3 bytes — push string literal: [op][strid:u16] */
#define OP_PUSH_V   0x02  /* 3 bytes — push env var:        [op][strid:u16] */
#define OP_STORE    0x03  /* 3 bytes — pop → env[str]:      [op][strid:u16] */
#define OP_CALL     0x04  /* 3 bytes — call builtin:        [op][bid:u8][argc:u8] */
#define OP_CALLC    0x05  /* 3 bytes — call capability:     [op][strid:u16] */
#define OP_JMP      0x06  /* 3 bytes — unconditional jump:  [op][off:i16] */
#define OP_JZ       0x07  /* 3 bytes — jump if falsy:       [op][off:i16] */
#define OP_JNZ      0x08  /* 3 bytes — jump if truthy:      [op][off:i16] */
#define OP_CAP      0x09  /* 3 bytes — capability entry:    [op][strid:u16] */
#define OP_RET      0x0A  /* 1 byte  — return from cap */
#define OP_POP      0x0B  /* 1 byte  — discard TOS */
#define OP_DUP      0x0C  /* 1 byte  — duplicate TOS */
#define OP_EACH     0x0D  /* 5 bytes — each loop start:     [op][liststrid:u16][varstrid:u16] */
#define OP_ECHD     0x0E  /* 3 bytes — each done/loop:      [op][off:i16] */

/* ── Builtin IDs ─────────────────────────────────────────────── */
#define B_PRINT      0x00
#define B_SET        0x01
#define B_CONCAT     0x02
#define B_SPLIT      0x03
#define B_GET_ITEM   0x04
#define B_LENGTH     0x05
#define B_EQ         0x06
#define B_NEQ        0x07
#define B_GT         0x08
#define B_LT         0x09
#define B_GTE        0x0A
#define B_LTE        0x0B
#define B_NOT        0x0C
#define B_AND        0x0D
#define B_OR         0x0E
#define B_IS_SET     0x0F
#define B_ADD        0x10
#define B_SUB        0x11
#define B_MUL        0x12
#define B_DIV        0x13
#define B_MOD        0x14
#define B_CONTAINS   0x15
#define B_TRIM       0x16
#define B_UPPER      0x17
#define B_LOWER      0x18
#define B_SUBSTR     0x19
#define B_REPLACE    0x1A
#define B_READ_FILE  0x1B
#define B_WRITE_FILE 0x1C
#define B_SRCH_BRAINS 0x1D
#define B_LIST_DIR   0x1E
#define B_APPEND     0x1F
#define B_JOIN       0x20
#define B_SEARCH_ATF 0x21
#define B_WRITE_ATF  0x22
#define B_COUNT      0x23
#define B_INDEX_OF   0x24
#define B_STARTS     0x25
#define B_ENDS       0x26
#define B_CALL_CAP   0x27  /* meta: call a capability by name string */

/* ── Header struct ───────────────────────────────────────────── */
typedef struct {
    uint8_t  magic[4];
    uint16_t st_size;   /* string table size in bytes */
    uint16_t code_size; /* code section size in bytes */
} AbfHeader;

#define ABF_HEADER_SIZE 8

/* Encode u16 LE */
static inline void abf_put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}
static inline uint16_t abf_get16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static inline int16_t abf_get16s(const uint8_t *p) {
    return (int16_t)abf_get16(p);
}
