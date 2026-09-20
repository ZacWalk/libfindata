/* fg_os_posix.c - fg_os.h's files, clock and path rules on POSIX. Fenced: the system's calls, and the feature macros
   that expose them. The transport is fg_os_curl.c's.
   SPDX-License-Identifier: MIT

   Paths are UTF-8 bytes, passed as they are; a path's NUL-terminated copy lives in the arena until the file is open. */

#define _GNU_SOURCE 1
#define _FILE_OFFSET_BITS 64

#include "fg_os.h"

#include "fg_os_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

enum
{
	FILE_BLOCK = 65536,    /* what a file's buffer grows by */
	MAX_READ = 0x40000000, /* the most one read is asked for */
	CWD_FIRST = 256        /* the first guess at the current directory's length */
};

static dd_status fail(dd_error* error, dd_status status, const char* text)
{
	return dd_fail(error, status, dd_string_cstr(text));
}

static dd_status os_fail(dd_error* error, dd_status status, const char* operation, int code)
{
	char text[256];
	(void)snprintf(text, sizeof text, "%s failed (OS error %d)", operation, code);
	return dd_fail(error, status, dd_string_cstr(text));
}

/* ---- Paths -------------------------------------------------------------------------------------------------- */

bool fg_os_is_separator(uint8_t c)
{
	return c == '/';
}

uint8_t fg_os_separator(void)
{
	return '/';
}

dd_status fg_os_path_root(dd_string path, size_t* root, dd_error* error)
{
	if (path.len != 0 && path.p[0] == '/')
	{
		*root = 1;
		return DD_OK;
	}
	return fail(error, DD_INVALID_ARGUMENT, "Environment search directory must be absolute");
}

/* Each try's buffer is left in out's arena, beside out. */
dd_status fg_os_current_directory(dd_memory_file* out, dd_error* error)
{
	size_t capacity = CWD_FIRST;
	if (out->arena == NULL)
	{
		return fail(error, DD_INVALID_ARGUMENT, "The current directory needs a growing output");
	}
	for (;;)
	{
		char* directory = (char*)dd_arena_alloc(out->arena, capacity, 1);
		int code;
		if (directory == NULL)
		{
			return fail(error, out->arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT,
			            "Cannot allocate current directory");
		}
		if (getcwd(directory, capacity) != NULL)
		{
			size_t n = strlen(directory);
			dd_status s = dd_memory_file_write_at(out, (uint64_t)out->len,
			                                      dd_view_u8_make((const uint8_t*)directory, n));
			return s == DD_OK
			           ? DD_OK
			           : fail(error, s == DD_NO_MEMORY ? DD_NO_MEMORY : DD_LIMIT, "Cannot hold current directory");
		}
		code = errno;
		if (code != ERANGE)
		{
			return os_fail(error, DD_IO, "Current directory", code);
		}
		if (capacity > SIZE_MAX / 2)
		{
			return fail(error, DD_LIMIT, "Current directory path too long");
		}
		capacity *= 2;
	}
}

/* ---- The clock ---------------------------------------------------------------------------------------------- */

static uint64_t clock_now_ms(void* ctx)
{
	struct timespec value;
	(void)ctx;
	if (clock_gettime(CLOCK_MONOTONIC, &value) != 0 || value.tv_sec < 0 || value.tv_nsec < 0)
	{
		return UINT64_MAX;
	}
	return (uint64_t)value.tv_sec * 1000 + (uint64_t)value.tv_nsec / 1000000;
}

static void clock_sleep_ms(void* ctx, uint32_t ms)
{
	struct timespec duration;
	struct timespec left;
	(void)ctx;
	duration.tv_sec = (time_t)(ms / 1000);
	duration.tv_nsec = (long)((ms % 1000) * UINT32_C(1000000));
	while (nanosleep(&duration, &left) != 0 && errno == EINTR)
	{
		duration = left;
	}
}

fg_clock fg_os_clock(void)
{
	fg_clock c;
	c.now_ms = clock_now_ms;
	c.sleep_ms = clock_sleep_ms;
	c.ctx = NULL;
	return c;
}

/* ---- Files -------------------------------------------------------------------------------------------------- */

static dd_status file_room(dd_memory_file* text, size_t need, dd_error* error)
{
	dd_status s = dd_memory_file_reserve(text, (uint64_t)need);
	if (s == DD_OK)
	{
		return DD_OK;
	}
	return fail(error, s == DD_NO_MEMORY ? DD_NO_MEMORY : DD_LIMIT, "Cannot allocate file contents");
}

/* What is left of fd, at most limit bytes in all, into text growing in arena, with a zero byte after it. */
static dd_status read_all(int fd, size_t limit, dd_arena* arena, dd_memory_file* text, dd_error* error)
{
	struct stat st;
	size_t first = FILE_BLOCK;
	dd_status s;
	dd_memory_file_growable(text, arena);
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0)
	{
		if ((uint64_t)st.st_size > (uint64_t)limit)
		{
			return fail(error, DD_LIMIT, "File exceeds configured byte limit");
		}
		first = (size_t)st.st_size + 1;
	}
	s = file_room(text, first, error);
	while (s == DD_OK)
	{
		size_t room;
		ssize_t got;
		if (text->len == text->cap)
		{
			s = file_room(text, text->len + FILE_BLOCK, error);
			if (s != DD_OK)
			{
				break;
			}
		}
		room = text->cap - text->len;
		got = read(fd, text->p + text->len, room > (size_t)MAX_READ ? (size_t)MAX_READ : room);
		if (got < 0)
		{
			int code = errno;
			if (code != EINTR)
			{
				s = os_fail(error, DD_IO, "File read", code);
			}
		}
		else if (got == 0)
		{
			break;
		}
		else if ((size_t)got > limit - text->len)
		{
			s = fail(error, DD_LIMIT, "File exceeds configured byte limit");
		}
		else
		{
			text->len += (size_t)got;
		}
	}
	if (s == DD_OK)
	{
		s = file_room(text, text->len + 1, error);
	}
	if (s == DD_OK)
	{
		text->p[text->len] = 0;
	}
	return s;
}

dd_status fg_os_read_file(dd_string path, size_t max_bytes, dd_arena* arena, dd_string* out, dd_error* error)
{
	dd_arena_mark mark;
	dd_string name;
	dd_memory_file text;
	size_t limit = max_bytes != 0 ? max_bytes : (size_t)FG_OS_MAX_FILE;
	int fd = -1;
	dd_status s = DD_OK;
	if (out == NULL || arena == NULL || path.len == 0 || !fg_utf8_valid(path, false))
	{
		return fail(error, DD_INVALID_ARGUMENT, "Invalid UTF-8 file path or output");
	}
	mark = dd_arena_save(arena);
	name = dd_arena_string(arena, path);
	if (name.p == NULL)
	{
		s = fail(error, arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT, "Cannot allocate file path");
	}
	else
	{
		fd = open((const char*)name.p, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
		{
			int code = errno;
			s = os_fail(error, code == ENOENT || code == ENOTDIR ? DD_NOT_FOUND : DD_IO, "File open", code);
		}
	}
	dd_arena_restore(arena, mark);
	if (s != DD_OK)
	{
		return s;
	}
	s = read_all(fd, limit, arena, &text, error);
	if (close(fd) != 0 && s == DD_OK)
	{
		s = os_fail(error, DD_IO, "File close", errno);
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return s;
	}
	*out = dd_string_make(text.p, text.len);
	return DD_OK;
}
