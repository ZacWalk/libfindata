/* fg_base.h - what libfindata's own files share: the trap, failures with words, appending to a growing file, and
   views of text. Not part of the public API.
   SPDX-License-Identifier: MIT */

#ifndef FG_BASE_H
#define FG_BASE_H

#include "fg.h"

/* A broken invariant: a bug, never malformed input. Reports what failed and where, then stops the program. */
_Noreturn void fg_trap(const char* what, const char* file, int line);

#define FG_CHECK(condition) ((condition) ? (void)0 : fg_trap(#condition, __FILE__, __LINE__))

/* Fills error, when it is not null, with status and the NUL-terminated text, and returns status. Inline, and returning
   status itself rather than dd_fail's answer, so that every caller - the analyzer too, however deep the call - sees a
   failure come back as one. */
static inline dd_status fg_fail(dd_error* error, dd_status status, const char* text)
{
	(void)dd_fail(error, status, dd_string_cstr(text)); /* returns status, as this does */
	return status;
}

/* The status a dd_memory_file write gave, as a failure with words. */
dd_status fg_fail_write(dd_error* error, dd_status status);

/* Appends to out; on failure out keeps the length it had. */
dd_status fg_put(dd_memory_file* out, dd_view_u8 bytes, dd_error* error);
dd_status fg_put_string(dd_memory_file* out, dd_string text, dd_error* error);
dd_status fg_put_cstr(dd_memory_file* out, const char* text, dd_error* error);
dd_status fg_put_byte(dd_memory_file* out, uint8_t byte, dd_error* error);

/* The bytes of out as text, valid until it next grows. */
dd_string fg_text(const dd_memory_file* m);

/* text[begin, end), clamped to text. */
dd_string fg_slice(dd_string text, size_t begin, size_t end);

/* Whether text is exactly literal. */
bool fg_equal(dd_string text, const char* literal);

/* A copy of text in arena with a zero byte after it; empty, with fg_arena_refusal's status in *status, when refused. */
dd_string fg_copy(dd_arena* arena, dd_string text, dd_status* status);

/* What arena refusing a piece means, as dd.h's growing files say: DD_NO_MEMORY when its allocator refused, DD_LIMIT
   when it is fixed and its budget ran out. */
static inline dd_status fg_arena_refusal(const dd_arena* arena)
{
	return arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT;
}

/* Byte i of text as a char, for the comparisons with literals the parsers make. */
static inline char fg_at(dd_string text, size_t i)
{
	return (char)text.p[i];
}

/* A JSON number lexeme's exact conversions, without building a tree: as fg_json_u64 and fg_json_double, and
   DD_MALFORMED for text that is not exactly one JSON number. */
dd_status fg_number_u64(dd_string text, uint64_t* out, dd_error* error);
dd_status fg_number_double(dd_string text, double* out, dd_error* error);

#endif
