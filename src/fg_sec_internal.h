/* fg_sec_internal.h - what the SEC files share: dates, HTML tags and text, and the fields they build. Not part of the
   public API.
   SPDX-License-Identifier: MIT */

#ifndef FG_SEC_INTERNAL_H
#define FG_SEC_INTERNAL_H

#include "fg_sec.h"

#include "fg_base.h"

typedef struct fg_html_tag
{
	dd_string name;
	dd_string attrs;
	size_t start;
	size_t end;
	bool closing;
	bool self_closing;
	bool special; /* a comment, a declaration or a processing instruction */
} fg_html_tag;

bool fg_sec_iequal(dd_string a, dd_string b);
dd_string fg_sec_trim(dd_string text);
bool fg_sec_space(uint8_t c);

/* html must be UTF-8 without NUL. */
dd_status fg_sec_utf8(dd_string html, dd_error* error);

/* The tag at pos, which is a '<'; its end is just past the '>'. Quotes and comments are respected. */
dd_status fg_html_tag_read(dd_string html, size_t pos, fg_html_tag* tag, dd_error* error);

/* The value of attribute name, *present saying whether it is there (present may be null). */
dd_string fg_html_attr(const fg_html_tag* tag, const char* name, bool* present);

/* The next attribute's name and raw value from *pos within attrs. */
bool fg_html_attr_next(dd_string attrs, size_t* pos, dd_string* name, dd_string* value);

bool fg_html_is(const fg_html_tag* tag, const char* name);
bool fg_html_local_is(const fg_html_tag* tag, const char* name); /* the name after any prefix: */

/* Where the element tag opens ends: *content_end at its closing tag, *after just past it. */
dd_status fg_html_close(dd_string html, const fg_html_tag* tag, size_t* content_end, size_t* after, dd_error* error);

/* The inline XBRL 1.1 namespace, whatever prefix a document binds it to. */
#define FG_IX_NAMESPACE "http://www.xbrl.org/2013/inlineXBRL"

/* An element declaring namespaces: its attributes, the span from its tag to its closing tag, and the innermost
   declaring element around it (SIZE_MAX for none). An element left unclosed declares to the end of the document. */
typedef struct fg_xml_scope
{
	dd_string attrs;
	size_t start;
	size_t end;
	size_t parent;
} fg_xml_scope;

/* A document's namespace declarations in document order, for resolving the prefix of any tag in it. */
typedef struct fg_xml_names
{
	fg_xml_scope* scopes;
	size_t count;
	size_t cap;
} fg_xml_names;

/* Every namespace declaration in html, in arena; DD_LIMIT when they nest too deep. */
dd_status fg_xml_names_read(dd_string html, dd_arena* arena, fg_xml_names* names, dd_error* error);

/* The raw URI prefix (empty for the default namespace) is bound to at offset pos; empty when it is unbound. */
dd_string fg_xml_uri(const fg_xml_names* names, size_t pos, dd_string prefix);

/* Whether the tag, at offset base + tag->start of the document names was read from, is the inline XBRL element of that
   local name (compared without case). names may be null: then nothing is. */
bool fg_xml_ix(const fg_xml_names* names, const fg_html_tag* tag, size_t base, const char* local);

/* text with its entities decoded, appended to out; on failure out keeps its length. */
dd_status fg_html_entities(dd_string text, dd_memory_file* out, dd_error* error);

/* The visible text of an HTML fragment - entities decoded, whitespace collapsed, ix:exclude, scripts and styles
   dropped - appended to out without a trailing space; on failure out keeps its length. The fragment starts at offset
   base of the document names was read from, which places its inline XBRL elements; names may be null. */
dd_status fg_html_text(dd_string text, size_t base, const fg_xml_names* names, dd_memory_file* out, dd_error* error);

/* A YYYY-MM-DD date as UTC Unix seconds; DD_MALFORMED. */
dd_status fg_sec_date(dd_string date, int64_t* out, dd_error* error);

/* object[key] = a new value in arena. */
dd_status fg_sec_set_value(fg_json* object, const char* key, fg_json* value, dd_error* error);
dd_status fg_sec_set_string(dd_arena* arena, fg_json* object, const char* key, dd_string text, dd_error* error);
dd_status fg_sec_set_i64(dd_arena* arena, fg_json* object, const char* key, int64_t value, dd_error* error);
dd_status fg_sec_set_bool(dd_arena* arena, fg_json* object, const char* key, bool value, dd_error* error);

#endif
