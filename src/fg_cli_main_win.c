/* fg_cli_main_win.c - findata_cli's entry on Windows. Fenced: wmain, and the conversion of its UTF-16 arguments and
   environment.
   SPDX-License-Identifier: MIT */

#include "fg_cli.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <limits.h>
#include <stdio.h>
#include <string.h>

/* A variable of the process's environment as UTF-8, in the arena ctx is; empty when it is unset or will not convert.
   The names asked for are ASCII. */
static dd_string process_environment(void* ctx, const char* name)
{
	dd_arena* arena = (dd_arena*)ctx;
	wchar_t wide_name[128];
	wchar_t* value;
	char* utf8;
	DWORD need;
	DWORD length;
	int bytes;
	size_t i;
	for (i = 0; name[i] != '\0' && i + 1 < sizeof wide_name / sizeof wide_name[0]; ++i)
	{
		wide_name[i] = (wchar_t)(uint8_t)name[i];
	}
	wide_name[i] = 0;
	need = GetEnvironmentVariableW(wide_name, NULL, 0);
	if (need == 0)
	{
		return dd_string_make(NULL, 0);
	}
	value = (wchar_t*)dd_arena_array(arena, (size_t)need, sizeof(wchar_t), sizeof(wchar_t));
	if (value == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	length = GetEnvironmentVariableW(wide_name, value, need);
	if (length == 0 || length >= need || length > (DWORD)INT_MAX)
	{
		return dd_string_make(NULL, 0);
	}
	bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, (int)length, NULL, 0, NULL, NULL);
	if (bytes <= 0)
	{
		return dd_string_make(NULL, 0);
	}
	utf8 = (char*)dd_arena_alloc(arena, (size_t)bytes, 1);
	if (utf8 == NULL ||
	    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, (int)length, utf8, bytes, NULL, NULL) == 0)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make((const uint8_t*)utf8, (size_t)bytes);
}

/* The arguments as UTF-8, in arena. */
static dd_status arguments(int argc, wchar_t** wide, dd_arena* arena, char*** out)
{
	char** argv;
	int i;
	if (argc < 1 || wide == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	argv = (char**)dd_arena_array(arena, (size_t)argc + 1, sizeof(char*), sizeof(char*));
	if (argv == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (i = 0; i < argc; ++i)
	{
		int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[i], -1, NULL, 0, NULL, NULL);
		if (length <= 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		argv[i] = (char*)dd_arena_alloc(arena, (size_t)length, 1);
		if (argv[i] == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[i], -1, argv[i], length, NULL, NULL) == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	*out = argv;
	return DD_OK;
}

int wmain(int argc, wchar_t** wide)
{
	fg_cli_env env;
	dd_arena arena;
	char** argv = NULL;
	int result;
	dd_status s;
	memset(&env, 0, sizeof env);
	env.alloc = fg_cli_allocator();
	env.environment = process_environment;
	env.environment_ctx = &arena;
	env.output = stdout;
	env.errors = stderr;
	dd_arena_init_growable(&arena, env.alloc, 0);
	s = arguments(argc, wide, &arena, &argv);
	if (s == DD_OK)
	{
		result = fg_cli_run(argc, argv, &env);
	}
	else
	{
		dd_string name = dd_status_name(s);
		result = (int)s;
		if (fprintf(stderr, "libfindata: %.*s; command-line conversion failed\n", (int)name.len, (const char*)name.p) <
		        0 ||
		    fflush(stderr) == EOF || ferror(stderr) != 0)
		{
			result = (int)DD_IO;
		}
	}
	dd_arena_free(&arena);
	return result;
}
