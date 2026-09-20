/* fg_os_env.c - the search for a .env upward from a directory, over the platform's path rules in fg_os_internal.h.
   SPDX-License-Identifier: MIT */

#include "fg_os.h"

#include "fg_os_internal.h"

static dd_status fail(dd_error* error, dd_status status, const char* text)
{
	return dd_fail(error, status, dd_string_cstr(text));
}

static dd_status put(dd_memory_file* out, dd_view_u8 bytes, dd_error* error)
{
	dd_status s = dd_memory_file_write_at(out, (uint64_t)out->len, bytes);
	if (s == DD_OK)
	{
		return DD_OK;
	}
	return fail(error, s == DD_NO_MEMORY ? DD_NO_MEMORY : DD_LIMIT, "Cannot hold the environment search path");
}

/* The .env in path, parsed into arena; its name and text in scratch, which the caller restores. */
static dd_status read_directory(const dd_memory_file* path, dd_arena* arena, dd_arena* scratch, fg_env* out,
                                dd_slice_u8 selected, dd_error* error)
{
	static const uint8_t name[] = {'.', 'e', 'n', 'v'};
	dd_memory_file candidate;
	dd_string text;
	uint8_t separator = fg_os_separator();
	dd_status s;
	dd_memory_file_growable(&candidate, scratch);
	s = put(&candidate, dd_memory_file_bytes(path), error);
	if (s != DD_OK)
	{
		return s;
	}
	if (!fg_os_is_separator(path->p[path->len - 1]))
	{
		s = put(&candidate, dd_view_u8_make(&separator, 1), error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	s = put(&candidate, dd_view_u8_make(name, sizeof name), error);
	if (s != DD_OK)
	{
		return s;
	}
	s = fg_os_read_file(dd_string_make(candidate.p, candidate.len), FG_OS_MAX_ENV_FILE, scratch, &text, error);
	if (s != DD_NOT_FOUND && selected.len != 0)
	{
		if (candidate.len >= selected.len)
		{
			return fail(error, DD_LIMIT, "Selected .env path does not fit the output buffer");
		}
		memcpy(selected.p, candidate.p, candidate.len);
		selected.p[candidate.len] = 0;
	}
	if (s != DD_OK)
	{
		return s;
	}
	return fg_env_parse(text, arena, out, error);
}

/* The .env in path, parsed into arena, through scratch, restored before it returns. */
static dd_status try_directory(const dd_memory_file* path, dd_arena* arena, dd_arena* scratch, fg_env* out,
                               dd_slice_u8 selected, dd_error* error)
{
	dd_arena_mark mark = dd_arena_save(scratch);
	dd_status s = read_directory(path, arena, scratch, out, selected, error);
	dd_arena_restore(scratch, mark);
	return s;
}

dd_status fg_os_env_load_upward(dd_string directory, size_t max_levels, dd_arena* arena, dd_arena* scratch, fg_env* out,
                                dd_slice_u8 selected, dd_error* error)
{
	dd_memory_file path;
	dd_arena_mark mark;
	size_t root = 0;
	size_t level;
	dd_status s;
	if (selected.len != 0)
	{
		if (selected.p == NULL)
		{
			return fail(error, DD_INVALID_ARGUMENT, "Missing selected .env path buffer");
		}
		selected.p[0] = 0;
	}
	if (out == NULL || arena == NULL || scratch == NULL || arena == scratch)
	{
		return fail(error, DD_INVALID_ARGUMENT, "Missing environment output, or one arena for both");
	}
	if (!fg_utf8_valid(directory, false))
	{
		return fail(error, DD_INVALID_ARGUMENT, "Invalid UTF-8 environment search directory");
	}
	mark = dd_arena_save(scratch);
	dd_memory_file_growable(&path, scratch);
	if (directory.len != 0)
	{
		s = put(&path, dd_string_bytes(directory), error);
	}
	else
	{
		s = fg_os_current_directory(&path, error);
	}
	if (s == DD_OK)
	{
		s = fg_os_path_root(dd_string_make(path.p, path.len), &root, error);
	}
	if (s != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return s;
	}
	while (path.len > root && fg_os_is_separator(path.p[path.len - 1]))
	{
		path.len -= 1;
	}
	if (max_levels == 0)
	{
		max_levels = FG_OS_ENV_LEVELS;
	}
	s = DD_NOT_FOUND;
	for (level = 0; level < max_levels && s == DD_NOT_FOUND; ++level)
	{
		s = try_directory(&path, arena, scratch, out, selected, error);
		if (s != DD_NOT_FOUND || path.len == root)
		{
			break;
		}
		while (path.len > root && !fg_os_is_separator(path.p[path.len - 1]))
		{
			path.len -= 1;
		}
		while (path.len > root && fg_os_is_separator(path.p[path.len - 1]))
		{
			path.len -= 1;
		}
	}
	dd_arena_restore(scratch, mark);
	if (s == DD_NOT_FOUND)
	{
		return fail(error, DD_NOT_FOUND, "No .env within environment search depth");
	}
	return s;
}
