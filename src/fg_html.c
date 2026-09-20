/* fg_html.c - HTML as SEC filings write it: tags, attributes, entities and visible text, and the conversion to
   Markdown. Nothing here recurses: a script or style inside an element is skipped by a scan of its own.
   SPDX-License-Identifier: MIT */

#include "fg_sec_internal.h"

static uint8_t lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

bool fg_sec_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

bool fg_sec_iequal(dd_string a, dd_string b)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		if (lower(a.p[i]) != lower(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

dd_string fg_sec_trim(dd_string text)
{
	size_t begin = 0;
	size_t end = text.len;
	while (begin < end && fg_sec_space(text.p[begin]))
	{
		begin += 1;
	}
	while (end > begin && fg_sec_space(text.p[end - 1]))
	{
		end -= 1;
	}
	return fg_slice(text, begin, end);
}

dd_status fg_sec_utf8(dd_string html, dd_error* error)
{
	size_t i = 0;
	if (html.p == NULL && html.len != 0)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing HTML input");
	}
	while (i < html.len)
	{
		uint32_t c = html.p[i];
		uint32_t cp;
		uint32_t min;
		size_t n;
		i += 1;
		if (c == 0)
		{
			return fg_fail(error, DD_MALFORMED, "NUL in HTML input");
		}
		if (c < 128)
		{
			continue;
		}
		if (c >= 0xc2 && c <= 0xdf)
		{
			cp = c & 31u;
			n = 1;
			min = 128;
		}
		else if (c >= 0xe0 && c <= 0xef)
		{
			cp = c & 15u;
			n = 2;
			min = 2048;
		}
		else if (c >= 0xf0 && c <= 0xf4)
		{
			cp = c & 7u;
			n = 3;
			min = 65536;
		}
		else
		{
			return fg_fail(error, DD_MALFORMED, "Invalid HTML UTF-8");
		}
		if (n > html.len - i)
		{
			return fg_fail(error, DD_MALFORMED, "Truncated HTML UTF-8");
		}
		while (n > 0)
		{
			c = html.p[i];
			i += 1;
			n -= 1;
			if ((c & 0xc0u) != 0x80u)
			{
				return fg_fail(error, DD_MALFORMED, "Invalid HTML UTF-8 continuation");
			}
			cp = (cp << 6) | (c & 63u);
		}
		if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
		{
			return fg_fail(error, DD_MALFORMED, "Invalid HTML Unicode scalar");
		}
	}
	return DD_OK;
}

/* Whether text is at s[i]. */
static bool at(dd_string s, size_t i, const char* text)
{
	size_t n = strlen(text);
	return i <= s.len && n <= s.len - i && (n == 0 || memcmp(s.p + i, text, n) == 0);
}

static size_t find(dd_string s, size_t i, const char* text)
{
	for (; i < s.len; ++i)
	{
		if (at(s, i, text))
		{
			return i;
		}
	}
	return s.len;
}

static bool namechar(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ':' || c == '_' ||
	       c == '-' || c == '.';
}

static bool tag_start(dd_string s, size_t i)
{
	uint8_t c;
	if (i + 1 >= s.len || s.p[i] != '<')
	{
		return false;
	}
	c = s.p[i + 1];
	return (lower(c) >= 'a' && lower(c) <= 'z') || c == '!' || c == '?' || c == '/';
}

dd_status fg_html_tag_read(dd_string html, size_t pos, fg_html_tag* t, dd_error* error)
{
	size_t i = pos + 1;
	size_t start;
	size_t attrs;
	uint8_t quote = 0;
	memset(t, 0, sizeof *t);
	t->start = pos;
	if (pos >= html.len || html.p[pos] != '<')
	{
		return fg_fail(error, DD_MALFORMED, "Expected HTML tag");
	}
	if (at(html, pos, "<!--"))
	{
		/* It ends where browsers end it: at the first "-->", whose dashes may be the opener's own ("<!-->", "<!--->":
		   an abruptly closed empty comment), or at a "--!>" after the opener (an incorrectly closed comment). */
		for (i = pos + 2; i < html.len; ++i)
		{
			if (at(html, i, "-->"))
			{
				t->end = i + 3;
				break;
			}
			if (i >= pos + 4 && at(html, i, "--!>"))
			{
				t->end = i + 4;
				break;
			}
		}
		if (i == html.len)
		{
			return fg_fail(error, DD_MALFORMED, "Unterminated HTML comment");
		}
		t->special = true;
		return DD_OK;
	}
	if (i < html.len && (html.p[i] == '!' || html.p[i] == '?'))
	{
		t->special = true;
	}
	if (i < html.len && html.p[i] == '/')
	{
		t->closing = true;
		i += 1;
	}
	start = i;
	while (i < html.len && namechar(html.p[i]))
	{
		i += 1;
	}
	t->name = fg_slice(html, start, i);
	attrs = i;
	if (!t->special && t->name.len == 0)
	{
		return fg_fail(error, DD_MALFORMED, "Empty HTML tag name");
	}
	for (; i < html.len; ++i)
	{
		uint8_t c = html.p[i];
		if (quote != 0)
		{
			if (c == quote)
			{
				quote = 0;
			}
			continue;
		}
		if (c == '"' || c == '\'')
		{
			quote = c;
		}
		else if (c == '>')
		{
			size_t last = i;
			while (last > attrs && fg_sec_space(html.p[last - 1]))
			{
				last -= 1;
			}
			t->self_closing = last > attrs && html.p[last - 1] == '/';
			t->attrs = fg_slice(html, attrs, t->self_closing ? last - 1 : i);
			t->end = i + 1;
			return DD_OK;
		}
	}
	return fg_fail(error, DD_MALFORMED, "Unterminated HTML tag or attribute");
}

bool fg_html_attr_next(dd_string a, size_t* pos, dd_string* name, dd_string* text)
{
	size_t i = *pos;
	while (i < a.len)
	{
		size_t start;
		size_t end;
		size_t value;
		size_t value_end;
		uint8_t quote = 0;
		while (i < a.len && fg_sec_space(a.p[i]))
		{
			i += 1;
		}
		start = i;
		while (i < a.len && namechar(a.p[i]))
		{
			i += 1;
		}
		end = i;
		if (i == start)
		{
			i += 1;
			continue;
		}
		while (i < a.len && fg_sec_space(a.p[i]))
		{
			i += 1;
		}
		value = i;
		value_end = i;
		if (i < a.len && a.p[i] == '=')
		{
			i += 1;
			while (i < a.len && fg_sec_space(a.p[i]))
			{
				i += 1;
			}
			if (i < a.len && (a.p[i] == '"' || a.p[i] == '\''))
			{
				quote = a.p[i];
				i += 1;
			}
			value = i;
			while (i < a.len && (quote != 0 ? a.p[i] != quote : !fg_sec_space(a.p[i])))
			{
				i += 1;
			}
			value_end = i;
			if (quote != 0 && i < a.len)
			{
				i += 1;
			}
		}
		*pos = i;
		*name = fg_slice(a, start, end);
		*text = fg_slice(a, value, value_end);
		return true;
	}
	*pos = a.len;
	return false;
}

dd_string fg_html_attr(const fg_html_tag* t, const char* name, bool* present)
{
	size_t pos = 0;
	dd_string key;
	dd_string value;
	if (present != NULL)
	{
		*present = false;
	}
	while (fg_html_attr_next(t->attrs, &pos, &key, &value))
	{
		if (fg_sec_iequal(key, dd_string_cstr(name)))
		{
			if (present != NULL)
			{
				*present = true;
			}
			return value;
		}
	}
	return dd_string_make(NULL, 0);
}

bool fg_html_is(const fg_html_tag* t, const char* name)
{
	return fg_sec_iequal(t->name, dd_string_cstr(name));
}

bool fg_html_local_is(const fg_html_tag* t, const char* name)
{
	size_t i;
	dd_string n = t->name;
	for (i = 0; i < n.len; ++i)
	{
		if (n.p[i] == ':')
		{
			return fg_sec_iequal(fg_slice(n, i + 1, n.len), dd_string_cstr(name));
		}
	}
	return fg_sec_iequal(n, dd_string_cstr(name));
}

static bool raw_text(const fg_html_tag* t)
{
	return fg_html_is(t, "script") || fg_html_is(t, "style");
}

/* The end of a script or style element: its first closing tag of the same name, nothing inside read as markup. */
static dd_status raw_close(dd_string html, const fg_html_tag* t, size_t* end, size_t* after, dd_error* error)
{
	size_t i = t->end;
	if (t->self_closing)
	{
		*end = t->end;
		*after = t->end;
		return DD_OK;
	}
	while (i < html.len)
	{
		fg_html_tag n;
		if (!tag_start(html, i) || !at(html, i, "</") || fg_html_tag_read(html, i, &n, NULL) != DD_OK)
		{
			i += 1;
			continue;
		}
		i = n.end;
		if (n.closing && fg_sec_iequal(t->name, n.name))
		{
			*end = n.start;
			*after = n.end;
			return DD_OK;
		}
	}
	return fg_fail(error, DD_MALFORMED, "Unterminated HTML element");
}

dd_status fg_html_close(dd_string html, const fg_html_tag* t, size_t* end, size_t* after, dd_error* error)
{
	size_t i = t->end;
	size_t depth = 1;
	if (raw_text(t))
	{
		return raw_close(html, t, end, after, error);
	}
	if (t->self_closing)
	{
		*end = t->end;
		*after = t->end;
		return DD_OK;
	}
	while (i < html.len)
	{
		fg_html_tag n;
		dd_status s;
		if (!tag_start(html, i))
		{
			i += 1;
			continue;
		}
		s = fg_html_tag_read(html, i, &n, error);
		if (s != DD_OK)
		{
			return s;
		}
		i = n.end;
		if (fg_sec_iequal(t->name, n.name))
		{
			if (n.closing)
			{
				depth -= 1;
				if (depth == 0)
				{
					*end = n.start;
					*after = n.end;
					return DD_OK;
				}
			}
			else if (!n.self_closing)
			{
				depth += 1;
				if (depth > 256)
				{
					return fg_fail(error, DD_LIMIT, "HTML nesting limit");
				}
			}
		}
		else if (!n.closing && raw_text(&n))
		{
			size_t ignored;
			s = raw_close(html, &n, &ignored, &i, error);
			if (s != DD_OK)
			{
				return s;
			}
		}
	}
	return fg_fail(error, DD_MALFORMED, "Unterminated HTML element");
}

/* ---- Namespaces --------------------------------------------------------------------------------------------- */

enum
{
	MAX_NAMESPACE_DEPTH = 128
};

static bool void_tag(const fg_html_tag* t);

/* An xmlns attribute binds the default namespace or the exact, case-sensitive prefix. */
static bool xmlns_prefix(dd_string attr, dd_string* prefix)
{
	if (fg_equal(attr, "xmlns"))
	{
		*prefix = dd_string_make(NULL, 0);
		return true;
	}
	if (attr.len > 6 && memcmp(attr.p, "xmlns:", 6) == 0)
	{
		*prefix = fg_slice(attr, 6, attr.len);
		return true;
	}
	return false;
}

static bool declares(dd_string attrs)
{
	size_t pos = 0;
	dd_string key;
	dd_string value;
	dd_string prefix;
	while (fg_html_attr_next(attrs, &pos, &key, &value))
	{
		if (xmlns_prefix(key, &prefix))
		{
			return true;
		}
	}
	return false;
}

static dd_status scope_push(fg_xml_names* names, dd_arena* arena, fg_xml_scope scope, dd_error* error)
{
	if (names->count == names->cap)
	{
		size_t cap = names->cap != 0 ? names->cap * 2 : 8;
		size_t old_bytes;
		size_t new_bytes;
		void* p;
		if (cap < names->cap || !dd_mul_size(names->cap, sizeof(fg_xml_scope), &old_bytes) ||
		    !dd_mul_size(cap, sizeof(fg_xml_scope), &new_bytes))
		{
			return fg_fail(error, DD_LIMIT, "Too many XML namespace declarations");
		}
		p = dd_arena_grow(arena, names->scopes, old_bytes, new_bytes, 8);
		if (p == NULL)
		{
			return fg_fail(error, fg_arena_refusal(arena), "Allocating XML namespaces");
		}
		names->scopes = (fg_xml_scope*)p;
		names->cap = cap;
	}
	names->scopes[names->count] = scope;
	names->count += 1;
	return DD_OK;
}

dd_status fg_xml_names_read(dd_string html, dd_arena* arena, fg_xml_names* names, dd_error* error)
{
	size_t i = 0;
	size_t open = SIZE_MAX; /* the innermost declaring element still open */
	memset(names, 0, sizeof *names);
	while (i < html.len)
	{
		fg_html_tag t;
		fg_xml_scope scope;
		size_t depth = 1;
		size_t k;
		size_t after;
		dd_status s;
		if (!tag_start(html, i))
		{
			i += 1;
			continue;
		}
		s = fg_html_tag_read(html, i, &t, error);
		if (s != DD_OK)
		{
			return s;
		}
		i = t.end;
		if (t.special || t.closing)
		{
			continue;
		}
		if (raw_text(&t))
		{
			size_t ignored;
			s = raw_close(html, &t, &ignored, &i, error);
			if (s != DD_OK)
			{
				return s;
			}
			continue;
		}
		if (!declares(t.attrs))
		{
			continue;
		}
		while (open != SIZE_MAX && t.start >= names->scopes[open].end)
		{
			open = names->scopes[open].parent;
		}
		for (k = open; k != SIZE_MAX; k = names->scopes[k].parent)
		{
			depth += 1;
		}
		if (depth > MAX_NAMESPACE_DEPTH)
		{
			return fg_fail(error, DD_LIMIT, "XML namespace nesting limit");
		}
		scope.attrs = t.attrs;
		scope.start = t.start;
		scope.parent = open;
		if (void_tag(&t))
		{
			scope.end = t.end;
		}
		else if (fg_html_close(html, &t, &scope.end, &after, NULL) != DD_OK)
		{
			scope.end = html.len;
		}
		/* Misnested elements are held inside the one around them, so the scopes nest. */
		if (open != SIZE_MAX && scope.end > names->scopes[open].end)
		{
			scope.end = names->scopes[open].end;
		}
		s = scope_push(names, arena, scope, error);
		if (s != DD_OK)
		{
			return s;
		}
		open = names->count - 1;
	}
	return DD_OK;
}

/* The innermost declaring element holding pos: the last to start at or before it, or the nearest around that. */
static size_t scope_at(const fg_xml_names* names, size_t pos)
{
	size_t lo = 0;
	size_t hi = names->count;
	size_t i;
	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2;
		if (names->scopes[mid].start <= pos)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	i = lo != 0 ? lo - 1 : SIZE_MAX;
	while (i != SIZE_MAX && pos >= names->scopes[i].end)
	{
		i = names->scopes[i].parent;
	}
	return i;
}

dd_string fg_xml_uri(const fg_xml_names* names, size_t pos, dd_string prefix)
{
	size_t i = names != NULL ? scope_at(names, pos) : SIZE_MAX;
	for (; i != SIZE_MAX; i = names->scopes[i].parent)
	{
		size_t at_attr = 0;
		dd_string key;
		dd_string value;
		dd_string bound;
		while (fg_html_attr_next(names->scopes[i].attrs, &at_attr, &key, &value))
		{
			if (xmlns_prefix(key, &bound) && dd_string_eq(prefix, bound))
			{
				return value;
			}
		}
	}
	return dd_string_make(NULL, 0);
}

bool fg_xml_ix(const fg_xml_names* names, const fg_html_tag* t, size_t base, const char* local)
{
	static const char ix[] = FG_IX_NAMESPACE;
	uint8_t buffer[sizeof ix];
	dd_memory_file uri;
	dd_string prefix = dd_string_make(NULL, 0);
	size_t i;
	if (names == NULL || t->special || !fg_html_local_is(t, local))
	{
		return false;
	}
	for (i = 0; i < t->name.len; ++i)
	{
		if (t->name.p[i] == ':')
		{
			prefix = fg_slice(t->name, 0, i);
			break;
		}
	}
	dd_memory_file_fixed(&uri, (dd_slice_u8){buffer, sizeof buffer}, 0);
	return fg_html_entities(fg_xml_uri(names, base + t->start, prefix), &uri, NULL) == DD_OK &&
	       fg_equal(fg_text(&uri), ix);
}

/* ---- Entities and text -------------------------------------------------------------------------------------- */

/* cp as UTF-8 into b, an invalid one as U+FFFD and a no-break space as a space; the bytes written. */
static size_t codepoint(uint32_t cp, uint8_t* b)
{
	if (cp == 0 || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
	{
		cp = 0xfffd;
	}
	if (cp == 160)
	{
		cp = ' ';
	}
	if (cp < 128)
	{
		b[0] = (uint8_t)cp;
		return 1;
	}
	if (cp < 2048)
	{
		b[0] = (uint8_t)(0xc0u | (cp >> 6));
		b[1] = (uint8_t)(0x80u | (cp & 63u));
		return 2;
	}
	if (cp < 65536)
	{
		b[0] = (uint8_t)(0xe0u | (cp >> 12));
		b[1] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
		b[2] = (uint8_t)(0x80u | (cp & 63u));
		return 3;
	}
	b[0] = (uint8_t)(0xf0u | (cp >> 18));
	b[1] = (uint8_t)(0x80u | ((cp >> 12) & 63u));
	b[2] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
	b[3] = (uint8_t)(0x80u | (cp & 63u));
	return 4;
}

typedef struct html_entity
{
	const char* name;
	uint32_t cp;
} html_entity;

static const html_entity entities[] = {{"amp", 38},     {"lt", 60},       {"gt", 62},      {"quot", 34},
                                       {"apos", 39},    {"nbsp", 160},    {"mdash", 8212}, {"ndash", 8211},
                                       {"bull", 8226},  {"trade", 8482},  {"reg", 174},    {"copy", 169},
                                       {"sect", 167},   {"para", 182},    {"deg", 176},    {"lsquo", 8216},
                                       {"rsquo", 8217}, {"ldquo", 8220},  {"rdquo", 8221}, {"hellip", 8230},
                                       {"eacute", 233}, {"agrave", 224},  {"uuml", 252},   {"ouml", 246},
                                       {"times", 215},  {"minus", 8722},  {"frac12", 189}, {"frac14", 188},
                                       {"frac34", 190}, {"euro", 8364},   {"pound", 163},  {"yen", 165},
                                       {"cent", 162},   {"plusmn", 177},  {"divide", 247}, {"middot", 183},
                                       {"shy", 173},    {"thinsp", 8201}, {"ensp", 8194},  {"emsp", 8195},
                                       {"laquo", 171},  {"raquo", 187},   {"micro", 181},  {"sup2", 178},
                                       {"sup3", 179},   {"acute", 180}};

/* The text decoded at text[i]: an entity, a UTF-8 no-break space as a space, or the byte. Writes the bytes into b and
   returns how many, *next the position after what was read. */
static size_t decode_at(dd_string text, size_t i, uint8_t* b, size_t* next)
{
	if (text.p[i] == '&')
	{
		size_t semi = i + 1;
		while (semi < text.len && semi - i < 40 && text.p[semi] != ';')
		{
			semi += 1;
		}
		if (semi < text.len && text.p[semi] == ';')
		{
			dd_string name = fg_slice(text, i + 1, semi);
			if (name.len != 0 && name.p[0] == '#')
			{
				uint32_t base = 10;
				uint32_t cp = 0;
				bool valid = true;
				bool overflow = false;
				size_t j = 1;
				if (j < name.len && (name.p[j] == 'x' || name.p[j] == 'X'))
				{
					j += 1;
					base = 16;
				}
				if (j == name.len)
				{
					valid = false;
				}
				for (; j < name.len && valid; ++j)
				{
					uint8_t c = lower(name.p[j]);
					uint32_t d = c >= '0' && c <= '9' ? (uint32_t)(c - '0')
					                                  : (c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a' + 10) : 99u);
					if (d >= base)
					{
						valid = false;
						break;
					}
					if (cp > (0x10ffffu - d) / base)
					{
						overflow = true;
					}
					if (!overflow)
					{
						cp = cp * base + d;
					}
				}
				if (valid)
				{
					*next = semi + 1;
					return codepoint(overflow ? 0xfffdu : cp, b);
				}
			}
			else
			{
				size_t j;
				for (j = 0; j < sizeof entities / sizeof entities[0]; ++j)
				{
					if (fg_equal(name, entities[j].name))
					{
						*next = semi + 1;
						return codepoint(entities[j].cp, b);
					}
				}
			}
		}
	}
	if (at(text, i, "\xc2\xa0"))
	{
		b[0] = ' ';
		*next = i + 2;
		return 1;
	}
	b[0] = text.p[i];
	*next = i + 1;
	return 1;
}

dd_status fg_html_entities(dd_string text, dd_memory_file* out, dd_error* error)
{
	size_t i = 0;
	size_t base = out->len;
	while (i < text.len)
	{
		uint8_t b[4];
		size_t next = i;
		size_t n = decode_at(text, i, b, &next);
		dd_status s = fg_put(out, dd_view_u8_make(b, n), error);
		if (s != DD_OK)
		{
			out->len = base;
			return s;
		}
		i = next;
	}
	return DD_OK;
}

/* Whitespace collapsing, a byte at a time: a run becomes one space, written only before the next byte and only where
   out does not already end in a space or a newline. In a table cell a | is escaped. */
typedef struct normalizer
{
	bool space;
	bool cell;
} normalizer;

static bool ends_blank(const dd_memory_file* out)
{
	return out->len == 0 || out->p[out->len - 1] == ' ' || out->p[out->len - 1] == '\n';
}

static dd_status norm_byte(dd_memory_file* out, normalizer* n, uint8_t c, dd_error* error)
{
	dd_status s = DD_OK;
	if (fg_sec_space(c))
	{
		n->space = true;
		return DD_OK;
	}
	if (n->space && !ends_blank(out))
	{
		s = fg_put_byte(out, ' ', error);
	}
	n->space = false;
	if (s == DD_OK && n->cell && c == '|')
	{
		s = fg_put_byte(out, '\\', error);
	}
	return s == DD_OK ? fg_put_byte(out, c, error) : s;
}

/* A run that ended in whitespace leaves its one space. */
static dd_status norm_flush(dd_memory_file* out, normalizer* n, dd_error* error)
{
	bool space = n->space;
	n->space = false;
	return space && !ends_blank(out) ? fg_put_byte(out, ' ', error) : DD_OK;
}

/* text with its entities decoded, through the normalizer. */
static dd_status decode_normalized(dd_string text, dd_memory_file* out, normalizer* n, dd_error* error)
{
	size_t i = 0;
	dd_status s = DD_OK;
	while (i < text.len && s == DD_OK)
	{
		uint8_t b[4];
		size_t next = i;
		size_t count = decode_at(text, i, b, &next);
		size_t k;
		for (k = 0; k < count && s == DD_OK; ++k)
		{
			s = norm_byte(out, n, b[k], error);
		}
		i = next;
	}
	return s;
}

dd_status fg_html_text(dd_string text, size_t base, const fg_xml_names* names, dd_memory_file* out, dd_error* error)
{
	normalizer n;
	size_t i = 0;
	size_t rollback = out->len;
	dd_status s = DD_OK;
	n.space = false;
	n.cell = false;
	while (i < text.len && s == DD_OK)
	{
		size_t start = i;
		fg_html_tag t;
		if (!tag_start(text, i))
		{
			do
			{
				i += 1;
			} while (i < text.len && !tag_start(text, i));
			s = decode_normalized(fg_slice(text, start, i), out, &n, error);
			continue;
		}
		s = fg_html_tag_read(text, i, &t, error);
		if (s != DD_OK)
		{
			break;
		}
		i = t.end;
		if (!t.closing && (fg_xml_ix(names, &t, base, "exclude") || raw_text(&t)))
		{
			size_t end;
			s = fg_html_close(text, &t, &end, &i, error);
		}
		else if (fg_html_is(&t, "br") || fg_html_is(&t, "p") || fg_html_is(&t, "div"))
		{
			s = norm_byte(out, &n, ' ', error);
		}
	}
	if (s == DD_OK)
	{
		s = norm_flush(out, &n, error);
	}
	if (s != DD_OK)
	{
		out->len = rollback;
	}
	else if (out->len != 0 && out->p[out->len - 1] == ' ')
	{
		out->len -= 1;
	}
	return s;
}

/* ---- Stripping ---------------------------------------------------------------------------------------------- */

static bool hidden(const fg_html_tag* t)
{
	dd_string style = fg_html_attr(t, "style", NULL);
	bool present = false;
	size_t i = 0;
	(void)fg_html_attr(t, "hidden", &present);
	if (present)
	{
		return true;
	}
	/* CSS declarations are compared without their whitespace, not as arbitrary substrings. */
	while (i < style.len)
	{
		char compact[128];
		size_t n = 0;
		while (i < style.len && style.p[i] != ';')
		{
			if (!fg_sec_space(style.p[i]) && n + 1 < sizeof compact)
			{
				compact[n] = (char)lower(style.p[i]);
				n += 1;
			}
			i += 1;
		}
		if (i < style.len)
		{
			i += 1;
		}
		compact[n] = 0;
		if (strcmp(compact, "display:none") == 0 || strcmp(compact, "display:none!important") == 0 ||
		    strcmp(compact, "visibility:hidden") == 0 || strcmp(compact, "visibility:hidden!important") == 0)
		{
			return true;
		}
	}
	return false;
}

static bool void_tag(const fg_html_tag* t)
{
	static const char* const names[] = {"area",  "base", "br",   "col",   "embed",  "hr",    "img",
	                                    "input", "link", "meta", "param", "source", "track", "wbr"};
	size_t i;
	for (i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (fg_html_is(t, names[i]))
		{
			return true;
		}
	}
	return false;
}

static bool remove_tag(const fg_html_tag* t, const fg_xml_names* names)
{
	return fg_html_is(t, "head") || raw_text(t) || fg_xml_ix(names, t, 0, "header") ||
	       fg_xml_ix(names, t, 0, "hidden") || fg_xml_ix(names, t, 0, "references") ||
	       fg_xml_ix(names, t, 0, "resources") || fg_html_local_is(t, "context") || fg_html_local_is(t, "unit") ||
	       hidden(t);
}

/* html without its comments, declarations, and the elements nobody sees; names places its inline XBRL elements. */
static dd_status strip(dd_string html, const fg_xml_names* names, dd_memory_file* out, dd_error* error)
{
	size_t i = 0;
	size_t start = 0;
	dd_status s;
	while (i < html.len)
	{
		fg_html_tag t;
		if (!tag_start(html, i))
		{
			i += 1;
			continue;
		}
		s = fg_put_string(out, fg_slice(html, start, i), error);
		if (s != DD_OK)
		{
			return s;
		}
		s = fg_html_tag_read(html, i, &t, error);
		if (s != DD_OK)
		{
			return s;
		}
		i = t.end;
		if (!t.special && !t.closing && remove_tag(&t, names))
		{
			size_t end;
			if (!void_tag(&t))
			{
				s = fg_html_close(html, &t, &end, &i, error);
				if (s != DD_OK)
				{
					return s;
				}
			}
		}
		else if (!t.special)
		{
			s = fg_put_string(out, fg_slice(html, t.start, t.end), error);
			if (s != DD_OK)
			{
				return s;
			}
		}
		start = i;
	}
	return fg_put_string(out, fg_slice(html, start, html.len), error);
}

/* ---- Tables ------------------------------------------------------------------------------------------------- */

enum
{
	MAX_COLUMNS = 1024
};

typedef struct md_row
{
	dd_string* cells;
	size_t count;
	size_t cap;
} md_row;

/* The table being read, in the scratch arena: its finished cells are copies there, and the cell being read is one
   growing file, reused for every cell. */
typedef struct md_table
{
	md_row* rows;
	size_t count;
	size_t cap;
	md_row row;
	dd_memory_file cell;
	size_t span;
	bool in_cell;
	dd_arena* arena;
} md_table;

static void table_start(md_table* t, dd_arena* arena)
{
	memset(t, 0, sizeof *t);
	t->arena = arena;
	dd_memory_file_growable(&t->cell, arena);
}

/* Ready for the next table, the cell file kept for reuse. */
static void table_reset(md_table* t)
{
	dd_memory_file cell = t->cell;
	dd_arena* arena = t->arena;
	memset(t, 0, sizeof *t);
	t->arena = arena;
	t->cell = cell;
	t->cell.len = 0;
}

/* Room for one more item in an array of size-byte items growing in arena. */
static dd_status grow(dd_arena* arena, void** items, size_t* cap, size_t count, size_t size, dd_error* error)
{
	size_t n;
	size_t old_bytes;
	size_t new_bytes;
	void* p;
	if (count < *cap)
	{
		return DD_OK;
	}
	n = *cap != 0 ? *cap * 2 : 8;
	if (n < *cap || !dd_mul_size(*cap, size, &old_bytes) || !dd_mul_size(n, size, &new_bytes))
	{
		return fg_fail(error, DD_LIMIT, "HTML table too large");
	}
	p = dd_arena_grow(arena, *items, old_bytes, new_bytes, 8);
	if (p == NULL)
	{
		return fg_fail(error, fg_arena_refusal(arena), "Allocating HTML table");
	}
	*items = p;
	*cap = n;
	return DD_OK;
}

static dd_status end_cell(md_table* t, dd_error* error)
{
	size_t i;
	size_t read;
	size_t write = 0;
	bool space = false;
	dd_string text = dd_string_make(NULL, 0);
	if (!t->in_cell)
	{
		return DD_OK;
	}
	for (read = 0; read < t->cell.len; ++read)
	{
		if (fg_sec_space(t->cell.p[read]))
		{
			space = true;
			continue;
		}
		if (space && write != 0)
		{
			t->cell.p[write] = ' ';
			write += 1;
		}
		space = false;
		t->cell.p[write] = t->cell.p[read];
		write += 1;
	}
	t->cell.len = write;
	if (write != 0)
	{
		text = dd_arena_string(t->arena, fg_text(&t->cell));
		if (text.p == NULL)
		{
			return fg_fail(error, fg_arena_refusal(t->arena), "Allocating HTML table");
		}
	}
	t->cell.len = 0;
	for (i = 0; i < t->span; ++i)
	{
		void* cells = t->row.cells;
		dd_status s;
		if (t->row.count >= MAX_COLUMNS)
		{
			return fg_fail(error, DD_LIMIT, "Too many HTML table columns");
		}
		s = grow(t->arena, &cells, &t->row.cap, t->row.count, sizeof(dd_string), error);
		if (s != DD_OK)
		{
			return s;
		}
		t->row.cells = (dd_string*)cells;
		t->row.cells[t->row.count] = i == 0 ? text : dd_string_make(NULL, 0);
		t->row.count += 1;
	}
	t->in_cell = false;
	return DD_OK;
}

static dd_status end_row(md_table* t, dd_error* error)
{
	dd_status s = end_cell(t, error);
	size_t i;
	bool content = false;
	if (s != DD_OK)
	{
		return s;
	}
	for (i = 0; i < t->row.count; ++i)
	{
		if (t->row.cells[i].len != 0)
		{
			content = true;
		}
	}
	if (content)
	{
		void* rows = t->rows;
		s = grow(t->arena, &rows, &t->cap, t->count, sizeof(md_row), error);
		if (s != DD_OK)
		{
			return s;
		}
		t->rows = (md_row*)rows;
		t->rows[t->count] = t->row;
		t->count += 1;
	}
	memset(&t->row, 0, sizeof t->row);
	return DD_OK;
}

static dd_status repeat(dd_memory_file* out, uint8_t c, size_t n, dd_error* error)
{
	uint8_t b[128];
	memset(b, c, sizeof b);
	while (n != 0)
	{
		size_t take = n < sizeof b ? n : sizeof b;
		dd_status s = fg_put(out, dd_view_u8_make(b, take), error);
		if (s != DD_OK)
		{
			return s;
		}
		n -= take;
	}
	return DD_OK;
}

/* Cells are padded by code points, not bytes, so ones holding ’, — or € stay aligned. */
static size_t text_width(dd_string cell)
{
	size_t i;
	size_t n = 0;
	for (i = 0; i < cell.len; ++i)
	{
		if ((cell.p[i] & 0xc0u) != 0x80u)
		{
			n += 1;
		}
	}
	return n;
}

static dd_status emit_table(md_table* t, dd_memory_file* out, dd_error* error)
{
	size_t widths[MAX_COLUMNS];
	size_t cols = 0;
	size_t r;
	size_t c;
	size_t pass;
	dd_status s = end_row(t, error);
	if (s != DD_OK || t->count == 0)
	{
		return s;
	}
	for (r = 0; r < t->count; ++r)
	{
		if (t->rows[r].count > cols)
		{
			cols = t->rows[r].count;
		}
	}
	for (c = 0; c < cols; ++c)
	{
		widths[c] = 3;
		for (r = 0; r < t->count; ++r)
		{
			if (c < t->rows[r].count)
			{
				size_t w = text_width(t->rows[r].cells[c]);
				if (w > widths[c])
				{
					widths[c] = w;
				}
			}
		}
	}
	s = fg_put_byte(out, '\n', error);
	for (pass = 0; pass < t->count + 1 && s == DD_OK; ++pass)
	{
		r = pass > 1 ? pass - 1 : 0;
		s = fg_put_byte(out, '|', error);
		for (c = 0; c < cols && s == DD_OK; ++c)
		{
			dd_string cell = c < t->rows[r].count ? t->rows[r].cells[c] : dd_string_make(NULL, 0);
			s = fg_put_byte(out, ' ', error);
			if (s == DD_OK && pass == 1)
			{
				s = repeat(out, '-', widths[c], error);
			}
			else if (s == DD_OK)
			{
				s = fg_put_string(out, cell, error);
				if (s == DD_OK)
				{
					s = repeat(out, ' ', widths[c] - text_width(cell), error);
				}
			}
			if (s == DD_OK)
			{
				s = fg_put_cstr(out, " |", error);
			}
		}
		if (s == DD_OK)
		{
			s = fg_put_byte(out, '\n', error);
		}
	}
	return s == DD_OK ? fg_put_byte(out, '\n', error) : s;
}

/* A run of text, its entities decoded and its whitespace collapsed. */
static dd_status decode_normal(dd_string text, dd_memory_file* out, bool cell, dd_error* error)
{
	normalizer n;
	dd_status s;
	n.space = false;
	n.cell = cell;
	s = decode_normalized(text, out, &n, error);
	return s == DD_OK ? norm_flush(out, &n, error) : s;
}

/* HTML's rules for a non-negative integer, as browsers apply them: leading space and '+' are skipped and trailing text
   ignored; an invalid, negative or zero span is 1, and a larger one is clamped to 1000. The row's column limit in
   end_cell still bounds what spans may add. */
static size_t colspan(const fg_html_tag* t)
{
	dd_string v = fg_html_attr(t, "colspan", NULL);
	size_t i = 0;
	size_t n = 0;
	while (i < v.len && fg_sec_space(v.p[i]))
	{
		i += 1;
	}
	if (i < v.len && v.p[i] == '+')
	{
		i += 1;
	}
	for (; i < v.len && v.p[i] >= '0' && v.p[i] <= '9'; ++i)
	{
		n = n * 10 + (size_t)(v.p[i] - '0');
		if (n > 1000)
		{
			return 1000;
		}
	}
	return n != 0 ? n : 1;
}

static bool heading_tag(const fg_html_tag* t)
{
	return t->name.len == 2 && lower(t->name.p[0]) == 'h' && t->name.p[1] >= '1' && t->name.p[1] <= '6';
}

/* What a structural tag outside a table writes, and inside one (a space); null for none. */
static const char* insert_for(const fg_html_tag* t, size_t depth)
{
	if (fg_html_is(t, "br"))
	{
		return depth != 0 ? " " : "\n";
	}
	if (fg_html_is(t, "hr"))
	{
		return depth != 0 ? " " : "\n---\n";
	}
	if (fg_html_is(t, "p") || fg_html_is(t, "div") || fg_html_is(t, "section") || fg_html_is(t, "article") ||
	    fg_html_is(t, "blockquote") || fg_html_is(t, "ul") || fg_html_is(t, "ol"))
	{
		return depth != 0 ? " " : "\n";
	}
	if (fg_html_is(t, "li"))
	{
		return depth != 0 ? " " : (t->closing ? "\n" : "\n- ");
	}
	if (depth > 1 && (fg_html_is(t, "td") || fg_html_is(t, "tr")))
	{
		return " ";
	}
	return NULL;
}

static dd_status walk(dd_string html, dd_arena* scratch, dd_memory_file* out, dd_error* error)
{
	md_table table;
	size_t i = 0;
	size_t depth = 0;
	dd_status s = DD_OK;
	table_start(&table, scratch);
	while (i < html.len && s == DD_OK)
	{
		fg_html_tag t;
		size_t start = i;
		const char* insert = NULL;
		if (!tag_start(html, i))
		{
			do
			{
				i += 1;
			} while (i < html.len && !tag_start(html, i));
			if (depth == 0 || table.in_cell)
			{
				s = decode_normal(fg_slice(html, start, i), table.in_cell ? &table.cell : out, table.in_cell, error);
			}
			continue;
		}
		s = fg_html_tag_read(html, i, &t, error);
		if (s != DD_OK)
		{
			break;
		}
		i = t.end;
		if (fg_html_is(&t, "table"))
		{
			if (!t.closing)
			{
				depth += 1;
				if (depth > 256)
				{
					s = fg_fail(error, DD_LIMIT, "HTML table nesting limit");
				}
				else if (depth > 1 && table.in_cell)
				{
					s = fg_put_byte(&table.cell, ' ', error);
				}
			}
			else if (depth != 0)
			{
				depth -= 1;
				if (depth == 0)
				{
					s = emit_table(&table, out, error);
					table_reset(&table);
				}
			}
		}
		else if (depth == 1 && fg_html_is(&t, "tr"))
		{
			s = end_row(&table, error);
		}
		else if (depth == 1 && (fg_html_is(&t, "td") || fg_html_is(&t, "th")))
		{
			s = end_cell(&table, error);
			if (s == DD_OK && !t.closing)
			{
				table.span = colspan(&t);
				table.in_cell = true;
			}
		}
		else if (heading_tag(&t) && depth == 0 && !t.closing)
		{
			s = fg_put_byte(out, '\n', error);
			if (s == DD_OK)
			{
				s = repeat(out, '#', (size_t)(t.name.p[1] - '0'), error);
			}
			if (s == DD_OK)
			{
				s = fg_put_byte(out, ' ', error);
			}
		}
		else if (heading_tag(&t))
		{
			insert = depth != 0 ? " " : "\n";
		}
		else
		{
			insert = insert_for(&t, depth);
		}
		if (s == DD_OK && insert != NULL && (depth == 0 || table.in_cell))
		{
			dd_memory_file* target = table.in_cell ? &table.cell : out;
			if (strcmp(insert, "\n") != 0 || target->len == 0 || target->p[target->len - 1] != '\n')
			{
				s = fg_put_cstr(target, insert, error);
			}
		}
	}
	if (s == DD_OK && depth != 0)
	{
		s = emit_table(&table, out, error);
	}
	return s;
}

/* ---- Lines -------------------------------------------------------------------------------------------------- */

static bool contains(dd_string s, const char* needle)
{
	return find(s, 0, needle) != s.len;
}

static bool starts(dd_string s, const char* prefix)
{
	return at(s, 0, prefix);
}

static dd_string line_at(dd_string text, size_t* pos)
{
	size_t a = *pos;
	size_t b = a;
	while (b < text.len && text.p[b] != '\n')
	{
		b += 1;
	}
	*pos = b < text.len ? b + 1 : b;
	return fg_sec_trim(fg_slice(text, a, b));
}

static dd_string bare_line(dd_string line)
{
	size_t i = 0;
	while (i < line.len && (line.p[i] == '#' || line.p[i] == ' '))
	{
		i += 1;
	}
	return fg_slice(line, i, line.len);
}

static bool cover_end(dd_string bare)
{
	return starts(bare, "PART ") || contains(bare, "TABLE OF CONTENTS") || contains(bare, "Table of Contents");
}

/* A cover is dropped only up to an end it recognises. Without one (an 8-K, or a 10-Q with "Part I" and "INDEX") every
   line is kept rather than lost. */
static bool cover_ends_later(dd_string text, size_t pos)
{
	while (pos < text.len)
	{
		if (cover_end(bare_line(line_at(text, &pos))))
		{
			return true;
		}
	}
	return false;
}

/* What kind of heading a line is, by SEC's conventions: null for none. */
static const char* line_heading(dd_string line)
{
	size_t j;
	size_t letters = 0;
	size_t upper = 0;
	if (line.p[0] == '|' || line.p[0] == '#')
	{
		return NULL;
	}
	if (starts(line, "PART "))
	{
		return "## ";
	}
	if (starts(line, "Item ") || starts(line, "ITEM "))
	{
		return "### ";
	}
	if (line.len <= 15)
	{
		return NULL;
	}
	for (j = 0; j < line.len; ++j)
	{
		uint8_t c = line.p[j];
		if (c >= 'A' && c <= 'Z')
		{
			letters += 1;
			upper += 1;
		}
		else if (c >= 'a' && c <= 'z')
		{
			letters += 1;
		}
	}
	return letters > 10 && (double)upper / (double)letters > 0.70 ? "#### " : NULL;
}

static dd_status finish_lines(dd_string text, dd_memory_file* out, size_t base, dd_error* error)
{
	size_t pos = 0;
	size_t blanks = 0;
	bool cover = false;
	bool past_cover = false;
	while (pos < text.len)
	{
		dd_string line = line_at(text, &pos);
		dd_string bare = bare_line(line);
		const char* heading;
		dd_status s = DD_OK;
		if (!past_cover && !cover && contains(bare, "UNITED STATES"))
		{
			size_t look = pos;
			dd_string next = dd_string_make(NULL, 0);
			while (look < text.len && next.len == 0)
			{
				next = line_at(text, &look);
			}
			if (contains(next, "SECURITIES AND EXCHANGE COMMISSION"))
			{
				if (cover_end(bare) || cover_ends_later(text, pos))
				{
					cover = true;
				}
				else
				{
					past_cover = true;
				}
			}
		}
		if (cover)
		{
			if (!cover_end(bare))
			{
				continue;
			}
			cover = false;
			past_cover = true;
		}
		if (line.len < 80 && line.len != 0 && line.p[0] != '|' && contains(line, "Form 10-") && contains(line, "|"))
		{
			continue;
		}
		if (line.len == 0)
		{
			if (blanks < 2)
			{
				blanks += 1;
			}
			continue;
		}
		if (out->len > base)
		{
			s = repeat(out, '\n', blanks, error);
		}
		blanks = 0;
		heading = line_heading(line);
		if (s == DD_OK && heading != NULL)
		{
			s = fg_put_cstr(out, heading, error);
		}
		if (s == DD_OK)
		{
			s = fg_put_string(out, line, error);
		}
		if (s == DD_OK)
		{
			s = fg_put_byte(out, '\n', error);
		}
		if (s != DD_OK)
		{
			return s;
		}
	}
	return DD_OK;
}

dd_status fg_html_to_markdown(dd_string html, dd_arena* scratch, dd_memory_file* out, dd_error* error)
{
	dd_memory_file stripped;
	dd_memory_file walked;
	fg_xml_names names;
	dd_arena_mark mark;
	size_t base;
	dd_status s;
	if (out == NULL || scratch == NULL || out->arena == scratch)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing Markdown output or scratch arena, or one shared by both");
	}
	s = fg_sec_utf8(html, error);
	if (s != DD_OK)
	{
		return s;
	}
	base = out->len;
	mark = dd_arena_save(scratch);
	dd_memory_file_growable(&stripped, scratch);
	dd_memory_file_growable(&walked, scratch);
	s = fg_xml_names_read(html, scratch, &names, error);
	if (s == DD_OK)
	{
		s = strip(html, &names, &stripped, error);
	}
	if (s == DD_OK)
	{
		s = walk(fg_text(&stripped), scratch, &walked, error);
	}
	if (s == DD_OK)
	{
		s = finish_lines(fg_text(&walked), out, base, error);
	}
	if (s != DD_OK)
	{
		out->len = base;
	}
	dd_arena_restore(scratch, mark);
	return s;
}
