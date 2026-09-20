/* fg_cli_host.c - findata_cli's allocator, over malloc: the one file of the repository that calls the C library's
   allocator.
   SPDX-License-Identifier: MIT */

#include "fg_cli.h"

#include <stdlib.h>

static void* host_alloc(void* ctx, size_t size)
{
	(void)ctx;
	return malloc(size != 0 ? size : 1);
}

static void host_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	(void)size;
	free(p);
}

static const dd_allocator host = {host_alloc, host_free, NULL};

const dd_allocator* fg_cli_allocator(void)
{
	return &host;
}
