/* fg_os.h - findata_os: what libfindata asks of the operating system, filled from it - the network through WinHTTP on
   Windows and libcurl elsewhere, and the monotonic clock - and the file reads its applications make: a whole file, and
   a .env found upward from a directory. A target of its own beside findata, which makes no system call: applications
   and the tests link both.
   SPDX-License-Identifier: MIT */

#ifndef FG_OS_H
#define FG_OS_H

#include "fg_data.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	FG_OS_MAX_FILE = 256 * 1024 * 1024,   /* fg_os_read_file's limit when it is given 0 */
	FG_OS_MAX_ENV_FILE = 4 * 1024 * 1024, /* the largest .env fg_os_env_load_upward reads */
	FG_OS_ENV_LEVELS = 8                  /* the directories it searches when it is given 0 */
};

/* The system's HTTP client as a transport: WinHTTP on Windows, libcurl elsewhere. It follows no redirect, keeps no
   cookie, uses no proxy and no credential of the system's, keeps certificate and host-name checks, and decodes a
   compressed body: gzip and deflate on WinHTTP, any encoding libcurl was built with. Each request passes
   fg_request_check first, and its deadline is the request's timeout_ms: a request that runs past it is DD_TIMEOUT,
   another failure DD_IO with the system's or libcurl's code in the words. Its session comes from alloc, which must
   outlive it, and so does each request's working memory, given back when the request returns; *out's ctx is the
   session. A transport is used by one thread at a time. */
dd_status fg_os_transport_open(const dd_allocator* alloc, fg_transport* out, dd_error* error);

/* Closes what fg_os_transport_open opened, giving its session back to alloc, and zeroes the table; a table it did not
   open is ignored. */
void fg_os_transport_close(fg_transport* transport, const dd_allocator* alloc);

/* The system's monotonic clock, in milliseconds, and its sleep; their ctx is unused. */
fg_clock fg_os_clock(void);

/* The whole file at path, UTF-8, into arena, *out a view of it: at most max_bytes (0: FG_OS_MAX_FILE), DD_LIMIT past
   it. DD_NOT_FOUND when there is none, DD_IO when it cannot be read - a directory included - and DD_INVALID_ARGUMENT
   for an empty path or one that is not UTF-8 or holds a NUL. On failure arena is as it was. */
dd_status fg_os_read_file(dd_string path, size_t max_bytes, dd_arena* arena, dd_string* out, dd_error* error);

/* fg_env_parse of the first .env in directory and its parents, at most max_levels (0: FG_OS_ENV_LEVELS) directories
   and FG_OS_MAX_ENV_FILE bytes a file, into arena. directory must be absolute (DD_INVALID_ARGUMENT); empty is the
   current directory. DD_NOT_FOUND when there is none within them; a .env that does not parse fails (DD_MALFORMED).
   With nonempty selected, write the NUL-terminated path of the selected file, including on read or parse failure,
   or an empty string if no file was selected. DD_LIMIT if the selected path does not fit. Pass {0} to omit it.
   The paths and the file's text live in scratch, which must not be arena, until the call returns. It reads files
   alone, never the process's environment. */
dd_status fg_os_env_load_upward(dd_string directory, size_t max_levels, dd_arena* arena, dd_arena* scratch, fg_env* out,
                                dd_slice_u8 selected, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
