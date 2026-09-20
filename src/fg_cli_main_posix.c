/* fg_cli_main_posix.c - findata_cli's entry where the arguments and the environment already are UTF-8 bytes. Fenced:
   main, and getenv.
   SPDX-License-Identifier: MIT */

#include "fg_cli.h"

#include <stdlib.h>
#include <string.h>

static dd_string process_environment(void* ctx, const char* name)
{
	(void)ctx;
	return dd_string_cstr(getenv(name));
}

int main(int argc, char** argv)
{
	fg_cli_env env;
	memset(&env, 0, sizeof env);
	env.alloc = fg_cli_allocator();
	env.environment = process_environment;
	env.output = stdout;
	env.errors = stderr;
	return fg_cli_run(argc, argv, &env);
}
