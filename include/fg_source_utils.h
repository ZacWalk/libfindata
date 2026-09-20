/* fg_source_utils.h - helpers for sources an application writes over the client: field access, dates, decimals, query
   strings, a JSON fetch with redacted errors, and pagination tokens.
   SPDX-License-Identifier: MIT

   JSON, string and file views are borrowed. No helper reads a credential, and none puts a response body, a URL's query
   or a credential in an error's words. */

#ifndef FG_SOURCE_UTILS_H
#define FG_SOURCE_UTILS_H

#include "fg_data.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	FG_S_TIME_TEXT = 21,        /* the bytes fg_s_format_time writes: an RFC 3339 UTC second and a zero */
	FG_S_MAX_TOKEN = 64 * 1024, /* the longest pagination token */
	FG_S_MAX_TOKENS = 5000      /* the most tokens one pagination follows */
};

/* object's member key, a C string. */
const fg_json* fg_s_get(const fg_json* object, const char* key);

/* Whether text holds no control byte and, with required, is not empty. */
bool fg_s_valid(dd_string text, bool required);
bool fg_s_equal(dd_string text, const char* literal);
bool fg_s_iequal(dd_string a, dd_string b); /* ASCII letters without case */
dd_string fg_s_trim(dd_string text);        /* without leading and trailing spaces, tabs, CRs and LFs */

/* Strict Gregorian YYYY-MM-DD, and RFC 3339 with nanoseconds and UTC offsets, as UTC Unix seconds. DD_MALFORMED. */
dd_status fg_s_date(dd_string text, int64_t* out, dd_error* error);
dd_status fg_s_timestamp(dd_string text, int64_t* out, uint32_t* nanoseconds, dd_error* error);

/* time as "YYYY-MM-DDTHH:MM:SSZ", or with date_only "YYYY-MM-DD", NUL-terminated, into out, which holds at least
   FG_S_TIME_TEXT bytes (DD_TOO_SMALL); years 0001 to 9999 (DD_INVALID_ARGUMENT). */
dd_status fg_s_format_time(int64_t time, dd_slice_u8 out, bool date_only, dd_error* error);

/* object's string member key: with optional, a missing or null member is an empty string, and a present one may be empty
   but must hold no control bytes; without optional it must be a nonempty string without control bytes (DD_MALFORMED). */
dd_status fg_s_string(const fg_json* object, const char* key, bool optional, dd_string* out, dd_error* error);

/* A finite double from a JSON number, or from a decimal's text through the same exact parser. */
dd_status fg_s_double(const fg_json* value, double* out, dd_error* error);
dd_status fg_s_decimal(dd_string text, double* out, dd_error* error);

/* A grouped source number, as CFTC and FINRA write one: thousands separators in groups of three after a first group of
   one to three digits, then an optional decimal part of digits. The integer part is a lone 0 or starts with a nonzero
   digit, so a leading zero is malformed; spaces, tabs, CRs and LFs around the number are trimmed. A count is an exact
   uint64: its decimal part, if any, must be zeros. A decimal is approximate beside its text. Malformed text, a decimal
   part in a count that is not zeros, and a count beyond uint64 are DD_MALFORMED; a decimal beyond a double's range is
   DD_LIMIT. *out is untouched on failure, and the working digits live in scratch until the caller restores it. */
dd_status fg_s_grouped_count(dd_string text, dd_arena* scratch, uint64_t* out, dd_error* error);
dd_status fg_s_grouped_decimal(dd_string text, dd_arena* scratch, double* out, dd_error* error);

/* Appends &name=value, percent-encoded, to a URL that already has a query; name is a trusted literal. */
dd_status fg_s_query(dd_memory_file* url, const char* name, dd_string value, dd_error* error);
dd_status fg_s_uquery(dd_memory_file* url, const char* name, uint64_t value, dd_error* error);

/* GETs url and parses its body into a tree in arena. A failure's words are replaced with "Source request or JSON
   response failed", its status kept: the transport's and parser's words may hold the URL. The response is held in
   scratch until the call returns; scratch may be arena, which then keeps the response beside the tree. On failure
   both are as they were. */
dd_status fg_s_fetch(fg_client* client, dd_string url, fg_header_list headers, dd_arena* arena, dd_arena* scratch,
                     fg_json** out, dd_error* error);

/* Replaces error's words with text, keeping status; returns status. */
dd_status fg_s_redact(dd_error* error, dd_status status, const char* text);

/* The tokens a pagination has followed, copied into an arena, so that a cycle is refused. */
typedef struct fg_s_tokens
{
	dd_string* p;
	size_t len;
	size_t cap;
	dd_arena* arena;
} fg_s_tokens;

/* No tokens yet, kept in arena, which must outlive the list. */
void fg_s_tokens_init(fg_s_tokens* tokens, dd_arena* arena);

/* The tree's required next_page_token - a string, or null at the end - into *next, empty at the end. A token seen
   before (a cycle), one longer than FG_S_MAX_TOKEN, or more than FG_S_MAX_TOKENS are refused. *next lives as long as
   the list's arena. */
dd_status fg_s_next(const fg_json* tree, fg_s_tokens* tokens, dd_string* next, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
