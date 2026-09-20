/* fg_os_internal.h - what findata_os's files share: the path rules and the current directory, which the platform's
   file supplies to the portable search for a .env. Not part of the public API.
   SPDX-License-Identifier: MIT */

#ifndef FG_OS_INTERNAL_H
#define FG_OS_INTERNAL_H

#include "fg_os.h"

/* Whether c separates a path's components here, and the separator this platform writes. */
bool fg_os_is_separator(uint8_t c);
uint8_t fg_os_separator(void);

/* The length of an absolute path's root: "/", or on Windows "C:\" or "\\server\share". DD_INVALID_ARGUMENT for a
   relative path or an incomplete UNC one. */
dd_status fg_os_path_root(dd_string path, size_t* root, dd_error* error);

/* The current directory, as UTF-8, appended to out. */
dd_status fg_os_current_directory(dd_memory_file* out, dd_error* error);

#endif
