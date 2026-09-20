/* fg_base.c - the trap, failures with words, and appending to a growing file.
   SPDX-License-Identifier: MIT */

#include "fg_base.h"

#include <stdio.h>
#include <stdlib.h>

_Noreturn void fg_trap(const char* what, const char* file, int line)
{
	(void)fprintf(stderr, "findata: check failed: %s at %s:%d\n", what, file, line);
	(void)fflush(stderr);
	abort();
}

dd_status fg_fail_write(dd_error* error, dd_status status)
{
	switch (status)
	{
	case DD_TOO_SMALL: return fg_fail(error, DD_TOO_SMALL, "The output buffer is full");
	case DD_TOO_LARGE: return fg_fail(error, DD_LIMIT, "The output size overflows");
	case DD_NO_MEMORY: return fg_fail(error, DD_NO_MEMORY, "The arena refused memory for the output");
	case DD_OK:
	case DD_INVALID_ARGUMENT:
	case DD_UNSUPPORTED:
	case DD_MALFORMED:
	case DD_TRUNCATED:
	case DD_LIMIT:
	case DD_NOT_FOUND:
	case DD_EXISTS:
	case DD_ACCESS_DENIED:
	case DD_IS_DIRECTORY:
	case DD_NOT_DIRECTORY:
	case DD_NOT_EMPTY:
	case DD_CHANGED:
	case DD_IO:
	case DD_REFUSED:
	case DD_CANCELLED:
	case DD_TIMEOUT: break;
	}
	return fg_fail(error, status, "The output could not be written");
}

dd_status fg_put(dd_memory_file* out, dd_view_u8 bytes, dd_error* error)
{
	dd_status s;
	if (out == NULL || (bytes.p == NULL && bytes.len != 0))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid output or input");
	}
	if (bytes.len > SIZE_MAX - out->len)
	{
		return fg_fail(error, DD_LIMIT, "The output size overflows");
	}
	s = dd_memory_file_write_at(out, (uint64_t)out->len, bytes);
	return s == DD_OK ? DD_OK : fg_fail_write(error, s);
}

dd_status fg_put_string(dd_memory_file* out, dd_string text, dd_error* error)
{
	return fg_put(out, dd_string_bytes(text), error);
}

dd_status fg_put_cstr(dd_memory_file* out, const char* text, dd_error* error)
{
	return fg_put(out, dd_string_bytes(dd_string_cstr(text)), error);
}

dd_status fg_put_byte(dd_memory_file* out, uint8_t byte, dd_error* error)
{
	return fg_put(out, dd_view_u8_make(&byte, 1), error);
}

dd_string fg_text(const dd_memory_file* m)
{
	return dd_string_make(m->p, m->len);
}

dd_string fg_slice(dd_string text, size_t begin, size_t end)
{
	if (end > text.len)
	{
		end = text.len;
	}
	if (begin > end)
	{
		begin = end;
	}
	return dd_string_make(text.p != NULL ? text.p + begin : NULL, end - begin);
}

bool fg_equal(dd_string text, const char* literal)
{
	return dd_string_eq(text, dd_string_cstr(literal));
}

dd_string fg_copy(dd_arena* arena, dd_string text, dd_status* status)
{
	dd_string copy = dd_arena_string(arena, text);
	if (copy.p == NULL && text.len != 0)
	{
		*status = fg_arena_refusal(arena);
	}
	return copy;
}
