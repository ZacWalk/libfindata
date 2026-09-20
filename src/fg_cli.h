/* fg_cli.h - findata_cli: libfindata's commands - SEC, FRED, CFTC, FINRA and the local conversions - over the
   transport, clock, allocator, environment and streams its caller gives. The application's header, not the
   library's.
   SPDX-License-Identifier: MIT */

#ifndef FG_CLI_H
#define FG_CLI_H

#include "fg.h"

#include <stdio.h>

/* A variable of the process's environment: its value, empty when it is not set; valid for the run. */
typedef dd_string (*fg_cli_lookup)(void* ctx, const char* name);

typedef struct fg_cli_env
{
	const fg_transport* transport; /* null: the system's, from findata_os */
	fg_clock clock;                /* a null now_ms: the system's */
	const dd_allocator* alloc;     /* required: every allocation the run makes */
	fg_cli_lookup environment;     /* null: an empty environment */
	void* environment_ctx;
	FILE* output;
	FILE* errors;
} fg_cli_env;

/* Runs one command line - argv[0] the program's name, every argument UTF-8 - writing its results to env->output and,
   on failure, one line to env->errors that names the status alone: never a URL, a body or an argument. Returns the
   exit code: 0, or the dd_status that failed. */
int fg_cli_run(int argc, char** argv, const fg_cli_env* env);

/* fg_cli_host.c: an allocator over malloc. */
const dd_allocator* fg_cli_allocator(void);

#endif
