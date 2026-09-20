/* fg_data.h - the formats every source shares: JSON trees, RFC 4180 CSV, and .env files.
   SPDX-License-Identifier: MIT

   A JSON tree lives in the dd_arena it was parsed or built in, and is valid until the caller restores or frees that
   arena; nothing in it is freed alone. Text is UTF-8 throughout, and every dd_string honours its length. */

#ifndef FG_DATA_H
#define FG_DATA_H

#include "fg.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- JSON --------------------------------------------------------------------------------------------------- */

enum
{
	FG_JSON_MAX_DEPTH = 128 /* the deepest tree parsed or built: levels of values, the root's included */
};

typedef struct fg_json fg_json;

typedef enum fg_json_kind
{
	FG_JSON_NULL,
	FG_JSON_BOOL,
	FG_JSON_NUMBER,
	FG_JSON_STRING,
	FG_JSON_ARRAY,
	FG_JSON_OBJECT
} fg_json_kind;

/* Parses text into a tree in arena, copying every byte it keeps. Duplicate keys, invalid UTF-8, NUL, trailing data and
   more than FG_JSON_MAX_DEPTH levels fail (DD_MALFORMED, or DD_LIMIT for the depth); *out is untouched on failure. */
dd_status fg_json_parse(dd_string text, dd_arena* arena, fg_json** out, dd_error* error);

/* A value's kind; FG_JSON_NULL for null. */
fg_json_kind fg_json_type(const fg_json* value);

/* Lookups borrow from the tree: null for a missing member, or a container of the wrong kind. */
const fg_json* fg_json_get(const fg_json* object, dd_string key);
const fg_json* fg_json_at(const fg_json* array, size_t index);
size_t fg_json_size(const fg_json* value);                  /* an array's or object's count; otherwise 0 */
dd_string fg_json_key(const fg_json* object, size_t index); /* in sorted UTF-8 byte order */
dd_string fg_json_string(const fg_json* value);             /* empty for another kind */
dd_string fg_json_number_text(const fg_json* value);        /* the number's exact lexeme; empty for another kind */
dd_status fg_json_bool(const fg_json* value, bool* out, dd_error* error);

/* Exact integer conversions, integral decimal and exponent forms included: a fraction is DD_INVALID_ARGUMENT, a value
   out of range DD_LIMIT, and *out is untouched on failure. */
dd_status fg_json_i64(const fg_json* value, int64_t* out, dd_error* error);
dd_status fg_json_u64(const fg_json* value, uint64_t* out, dd_error* error);

/* The nearest double, correctly rounded - an approximation by nature: use the integer conversions for timestamps and
   counts, or the lexeme for exact decimals. Out of range is DD_LIMIT. */
dd_status fg_json_double(const fg_json* value, double* out, dd_error* error);

/* Appends value to out as compact, deterministic JSON - sorted keys, the original number lexemes. On failure out keeps
   the length it had. */
dd_status fg_json_write(const fg_json* value, dd_memory_file* out, dd_error* error);

/* Builds values in arena, copying what they are given; arena must outlive them, and the containers grow in it. new takes
   NULL, BOOL (false), ARRAY and OBJECT; a number's text must be exactly one JSON number. */
dd_status fg_json_new(fg_json_kind kind, dd_arena* arena, fg_json** out, dd_error* error);
dd_status fg_json_new_string(dd_string text, dd_arena* arena, fg_json** out, dd_error* error);
dd_status fg_json_new_number(dd_string text, dd_arena* arena, fg_json** out, dd_error* error);
dd_status fg_json_new_i64(int64_t value, dd_arena* arena, fg_json** out, dd_error* error);
dd_status fg_json_new_u64(uint64_t value, dd_arena* arena, fg_json** out, dd_error* error);
dd_status fg_json_new_bool(bool value, dd_arena* arena, fg_json** out, dd_error* error);

/* Puts value in object under key, replacing - and detaching - any value already there; appends value to array. value
   must be a root in the same arena as the container, held by no container and neither the container nor one of its
   ancestors (DD_INVALID_ARGUMENT). The tree it makes must stay within FG_JSON_MAX_DEPTH (DD_LIMIT). */
dd_status fg_json_set(fg_json* object, dd_string key, fg_json* value, dd_error* error);
dd_status fg_json_append(fg_json* array, fg_json* value, dd_error* error);

/* ---- CSV ---------------------------------------------------------------------------------------------------- */

/* One record. fields and their bytes are valid only until the callback returns; row_index counts from 0. A status other
   than DD_OK stops the parse, which returns it with the callback's error. */
typedef dd_status (*fg_csv_callback)(void* user, dd_view_string fields, size_t row_index, dd_error* error);

/* Parses all of text: RFC 4180 quoting, CRLF or LF record endings; a bare CR outside quotes, malformed quoting, NUL and
   invalid UTF-8 fail. Blank physical records are skipped (a quoted empty one is not); a trailing comma adds an empty
   field; a UTF-8 BOM is skipped. Fields with doubled quotes are decoded in scratch, which is restored after each
   record; the others are views of text. Earlier records are not undone when a later one is malformed. */
dd_status fg_csv_parse(dd_string text, dd_arena* scratch, fg_csv_callback callback, void* user, dd_error* error);

/* A copy of a header record in arena, checked: every name valid UTF-8, none repeated (DD_MALFORMED). */
dd_status fg_csv_header_copy(dd_view_string fields, dd_arena* arena, dd_view_string* out, dd_error* error);

/* The index of the column named exactly name in header; DD_NOT_FOUND when there is none. */
dd_status fg_csv_column(dd_view_string header, dd_string name, size_t* out, dd_error* error);

/* fields[column]; DD_NOT_FOUND when the record is shorter. */
dd_status fg_csv_field(dd_view_string fields, size_t column, dd_string* out, dd_error* error);

/* ---- .env files --------------------------------------------------------------------------------------------- */

typedef struct fg_env_entry
{
	dd_string key;
	dd_string value;
} fg_env_entry;

/* A parsed .env file: its entries sorted by key, each key once. */
typedef struct fg_env
{
	const fg_env_entry* p;
	size_t len;
} fg_env;

/* Parses text into an env in arena, copying every byte it keeps: a UTF-8 BOM, CRLF or LF, blank lines, # comment lines,
   KEY = VALUE and single- or double-quoted values. Keys are [A-Za-z_][A-Za-z0-9_]*; values are literal - no
   interpolation or escapes, a # inside a value kept - and a quoted one may be followed by spaces and a # comment. A key
   assigned twice keeps its last value. NUL, invalid UTF-8, a missing '=' and unclosed or stray quotes fail
   (DD_MALFORMED). It never reads or changes the process's environment. */
dd_status fg_env_parse(dd_string text, dd_arena* arena, fg_env* out, dd_error* error);

/* The value of key; DD_NOT_FOUND when env has none. */
dd_status fg_env_get(const fg_env* env, dd_string key, dd_string* out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
