/*
 * AKF — Ashy Kernel Format v1
 * Text-based bytecode that Ashy can WRITE (no binary encoding needed).
 * This enables the self-hosting compiler: ashyc.ashy writes AKF files.
 *
 * Format: one instruction per line, colon-separated fields.
 * The ashyvm can execute both .abf (binary) and .akf (text) files.
 *
 * Instructions:
 *   CAP:name              — capability entry point
 *   PUSHS:value           — push string literal
 *   PUSHV:varname         — push env var
 *   STORE:varname         — pop → env[varname]
 *   CALL:builtin:argc     — call builtin by name
 *   CALLC:capname         — call capability
 *   JMP:offset            — jump by line count (+ forward, - backward)
 *   JZ:offset             — jump if TOS falsy
 *   JNZ:offset            — jump if TOS truthy
 *   EACH:listvar:itemvar  — each loop start
 *   ECHD                  — each done (loops back)
 *   POP                   — discard TOS
 *   RET                   — return from capability
 *   HALT                  — stop
 *
 * Example hello world (hello.akf):
 *   CAP:main
 *   PUSHS:Hello World
 *   CALL:print:1
 *   POP
 *   RET
 *   HALT
 *
 * Size: a hello world in AKF = ~60 bytes (vs C binary 33KB)
 */

#pragma once

/* AKF instruction types (for the VM's AKF reader) */
#define AKF_CAP    0
#define AKF_PUSHS  1
#define AKF_PUSHV  2
#define AKF_STORE  3
#define AKF_CALL   4
#define AKF_CALLC  5
#define AKF_JMP    6
#define AKF_JZ     7
#define AKF_JNZ    8
#define AKF_EACH   9
#define AKF_ECHD   10
#define AKF_POP    11
#define AKF_RET    12
#define AKF_HALT   13
