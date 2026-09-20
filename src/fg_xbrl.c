/* fg_xbrl.c - a filing's inline XBRL facts as JSON: its contexts and continuations indexed in scratch, each fact's
   text collected across its continuations, and numbers kept as exact decimal text.
   SPDX-License-Identifier: MIT */

#include "fg_sec_internal.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
	MAX_CONTINUATIONS = 1024, /* links one fact may follow */
	MAX_POWER = 100000,       /* the largest scale, precision or combined exponent */
	MAX_NAMESPACE_SCOPES = 128
};

typedef struct namespace_scope
{
	dd_string attrs;
	size_t end;
} namespace_scope;

typedef enum numeric_kind
{
	NUM_PLAIN,
	NUM_DECIMAL,
	NUM_GROUPED,
	NUM_LEGACY_GROUPED,
	NUM_HYPHEN,
	NUM_DASH,
	NUM_FIXED_ZERO,
	NUM_UNSUPPORTED
} numeric_kind;

typedef struct numeric_format
{
	numeric_kind kind;
	uint8_t decimal;
	bool punctuation;
	bool space;
} numeric_format;

/* One extraction: the facts go to arena; the indexes, and each fact's working text while it is read, to scratch. */
typedef struct xbrl
{
	dd_string html;
	dd_arena* arena;
	dd_arena* scratch;
	fg_json* contexts;      /* id: the context's dates */
	fg_json* continuations; /* id: the offset of its ix:continuation tag */
	dd_memory_file temp;    /* decoded ids and dates while indexing, reused */
} xbrl;

static const fg_json* get(const fg_json* v, const char* key)
{
	return fg_json_get(v, dd_string_cstr(key));
}

static bool begins(dd_string s, const char* prefix)
{
	size_t n = strlen(prefix);
	return s.len >= n && memcmp(s.p, prefix, n) == 0;
}

static bool markup(dd_string s, size_t i)
{
	uint8_t c;
	if (i + 1 >= s.len || s.p[i] != '<')
	{
		return false;
	}
	c = s.p[i + 1];
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '/' || c == '!' || c == '?';
}

/* The next element tag from *pos, comments and declarations passed over and scripts and styles skipped whole; *found
   false at the end. */
static dd_status scan_tag(dd_string html, size_t* pos, fg_html_tag* t, bool* found, dd_error* error)
{
	*found = false;
	while (*pos < html.len)
	{
		dd_status s;
		size_t ignored;
		if (!markup(html, *pos))
		{
			*pos += 1;
			continue;
		}
		s = fg_html_tag_read(html, *pos, t, error);
		if (s != DD_OK)
		{
			return s;
		}
		*pos = t->end;
		if (t->special)
		{
			continue;
		}
		if (!t->closing && (fg_html_is(t, "script") || fg_html_is(t, "style")))
		{
			s = fg_html_close(html, t, &ignored, pos, error);
			if (s != DD_OK)
			{
				return s;
			}
			continue;
		}
		*found = true;
		return DD_OK;
	}
	return DD_OK;
}

/* ---- Indexes ------------------------------------------------------------------------------------------------ */

static dd_status date_field(xbrl* x, fg_json* context, const char* key, dd_string html, dd_error* error)
{
	int64_t epoch = 0;
	dd_status s;
	if (get(context, key) != NULL)
	{
		return fg_fail(error, DD_MALFORMED, "Duplicate XBRL period date");
	}
	x->temp.len = 0;
	s = fg_html_text(html, &x->temp, error);
	if (s == DD_OK)
	{
		s = fg_sec_date(fg_text(&x->temp), &epoch, error);
	}
	if (s == DD_OK)
	{
		s = fg_sec_set_string(x->scratch, context, key, fg_text(&x->temp), error);
	}
	if (s == DD_OK)
	{
		s = fg_sec_set_i64(x->scratch, context, strcmp(key, "start") == 0 ? "period_start" : "period_end", epoch,
		                   error);
	}
	return s;
}

static dd_status period_check(const fg_json* context, dd_error* error)
{
	bool instant = get(context, "instant") != NULL;
	bool start = get(context, "start") != NULL;
	bool finish = get(context, "end") != NULL;
	bool forever = get(context, "forever") != NULL;
	int64_t a = 0;
	int64_t b = 0;
	dd_status s;
	if ((instant && (start || finish || forever)) || (forever && (start || finish)) || start != finish ||
	    (!instant && !start && !forever))
	{
		return fg_fail(error, DD_MALFORMED, "Invalid XBRL context period");
	}
	if (!start)
	{
		return DD_OK;
	}
	s = fg_json_i64(get(context, "period_start"), &a, error);
	if (s == DD_OK)
	{
		s = fg_json_i64(get(context, "period_end"), &b, error);
	}
	if (s == DD_OK && a > b)
	{
		s = fg_fail(error, DD_MALFORMED, "XBRL period starts after end");
	}
	return s;
}

/* The context element tag opens, as an object of its period's dates; *after just past its closing tag. */
static dd_status context_parse(xbrl* x, const fg_html_tag* tag, fg_json** out, size_t* after, dd_error* error)
{
	size_t end = 0;
	size_t pos = tag->end;
	size_t period_depth = 0;
	fg_json* context = NULL;
	bool found = true;
	dd_status s = fg_html_close(x->html, tag, &end, after, error);
	if (s == DD_OK)
	{
		s = fg_json_new(FG_JSON_OBJECT, x->scratch, &context, error);
	}
	while (s == DD_OK && pos < end)
	{
		fg_html_tag t;
		size_t content_end;
		size_t next;
		const char* key = NULL;
		s = scan_tag(fg_slice(x->html, 0, end), &pos, &t, &found, error);
		if (s != DD_OK || !found)
		{
			break;
		}
		if (fg_html_local_is(&t, "period"))
		{
			if (!t.closing)
			{
				period_depth += 1;
			}
			else if (period_depth != 0)
			{
				period_depth -= 1;
			}
			continue;
		}
		if (t.closing || period_depth == 0)
		{
			continue;
		}
		if (fg_html_local_is(&t, "startDate"))
		{
			key = "start";
		}
		else if (fg_html_local_is(&t, "endDate"))
		{
			key = "end";
		}
		else if (fg_html_local_is(&t, "instant"))
		{
			key = "instant";
		}
		else if (fg_html_local_is(&t, "forever"))
		{
			s = fg_sec_set_bool(x->scratch, context, "forever", true, error);
		}
		if (s != DD_OK || key == NULL)
		{
			continue;
		}
		s = fg_html_close(x->html, &t, &content_end, &next, error);
		if (s == DD_OK)
		{
			s = date_field(x, context, key, fg_slice(x->html, t.end, content_end), error);
			pos = next;
		}
	}
	if (s == DD_OK)
	{
		s = period_check(context, error);
	}
	if (s == DD_OK)
	{
		*out = context;
	}
	return s;
}

/* map[the tag's decoded id] = value; a missing or repeated id fails. */
static dd_status put_id(xbrl* x, fg_json* map, const fg_html_tag* t, fg_json* value, dd_error* error)
{
	dd_status s;
	x->temp.len = 0;
	s = fg_html_entities(fg_html_attr(t, "id", NULL), &x->temp, error);
	if (s == DD_OK && (x->temp.len == 0 || fg_json_get(map, fg_text(&x->temp)) != NULL))
	{
		s = fg_fail(error, DD_MALFORMED, "Missing or duplicate XBRL id");
	}
	return s == DD_OK ? fg_json_set(map, fg_text(&x->temp), value, error) : s;
}

static dd_status indexes(xbrl* x, dd_error* error)
{
	size_t pos = 0;
	bool found = true;
	dd_status s = DD_OK;
	while (s == DD_OK)
	{
		fg_html_tag t;
		fg_json* value = NULL;
		s = scan_tag(x->html, &pos, &t, &found, error);
		if (s != DD_OK || !found)
		{
			break;
		}
		if (t.closing)
		{
			continue;
		}
		if (fg_html_local_is(&t, "context"))
		{
			s = context_parse(x, &t, &value, &pos, error);
			if (s == DD_OK)
			{
				s = put_id(x, x->contexts, &t, value, error);
			}
		}
		else if (fg_html_is(&t, "ix:continuation"))
		{
			s = fg_json_new_u64((uint64_t)t.start, x->scratch, &value, error);
			if (s == DD_OK)
			{
				s = put_id(x, x->continuations, &t, value, error);
			}
		}
	}
	return s;
}

/* ---- Facts -------------------------------------------------------------------------------------------------- */

/* The text of the element tag opens and of every continuation it links to, in order, into out; scratch holds the
   record of links followed. */
static dd_status collect_text(xbrl* x, const fg_html_tag* tag, dd_memory_file* out, dd_error* error)
{
	fg_html_tag current = *tag;
	fg_json* seen = NULL;
	dd_memory_file id;
	size_t links = 0;
	bool more = true;
	dd_status s = fg_json_new(FG_JSON_OBJECT, x->scratch, &seen, error);
	dd_memory_file_growable(&id, x->scratch);
	while (s == DD_OK && more)
	{
		size_t end;
		size_t after;
		dd_string key;
		const fg_json* offset;
		uint64_t pos = 0;
		fg_json* mark = NULL;
		s = fg_html_close(x->html, &current, &end, &after, error);
		if (s == DD_OK)
		{
			s = fg_html_text(fg_slice(x->html, current.end, end), out, error);
		}
		if (s == DD_OK)
		{
			id.len = 0;
			s = fg_html_entities(fg_html_attr(&current, "continuedAt", NULL), &id, error);
		}
		if (s != DD_OK || id.len == 0)
		{
			more = false;
			continue;
		}
		key = fg_text(&id);
		offset = fg_json_get(x->continuations, key);
		if (offset == NULL || fg_json_get(seen, key) != NULL || links >= MAX_CONTINUATIONS)
		{
			s = fg_fail(error, DD_MALFORMED, "Missing, cyclic or excessive XBRL continuation");
			continue;
		}
		links += 1;
		s = fg_json_new_bool(true, x->scratch, &mark, error);
		if (s == DD_OK)
		{
			s = fg_json_set(seen, key, mark, error);
		}
		if (s == DD_OK)
		{
			s = fg_json_u64(offset, &pos, error);
		}
		if (s == DD_OK && pos >= (uint64_t)x->html.len)
		{
			s = fg_fail(error, DD_MALFORMED, "Invalid continuation offset");
		}
		if (s == DD_OK)
		{
			s = fg_html_tag_read(x->html, (size_t)pos, &current, error);
		}
		if (s == DD_OK && out->len != 0)
		{
			s = fg_put_byte(out, ' ', error);
		}
	}
	return s;
}

/* An optional signed decimal attribute of at most MAX_POWER in magnitude; 0 when empty. */
static dd_status signed_integer(dd_string text, int32_t* out, dd_error* error)
{
	size_t i = 0;
	int32_t n = 0;
	bool negative = false;
	if (text.len == 0)
	{
		*out = 0;
		return DD_OK;
	}
	if (text.p[0] == '-' || text.p[0] == '+')
	{
		negative = text.p[0] == '-';
		i = 1;
	}
	if (i == text.len)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid XBRL integer attribute");
	}
	for (; i < text.len; ++i)
	{
		uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return fg_fail(error, DD_MALFORMED, "Invalid XBRL integer attribute");
		}
		if (n > MAX_POWER)
		{
			return fg_fail(error, DD_LIMIT, "XBRL integer attribute exceeds limit");
		}
		n = n * 10 + (int32_t)(c - '0');
	}
	if (n > MAX_POWER)
	{
		return fg_fail(error, DD_LIMIT, "XBRL scale/precision exceeds 100000");
	}
	*out = negative ? -n : n;
	return DD_OK;
}

/* An xmlns attribute binds the default namespace or the exact, case-sensitive prefix. */
static bool namespace_prefix(dd_string attr, dd_string* prefix)
{
	if (fg_equal(attr, "xmlns"))
	{
		*prefix = dd_string_make(NULL, 0);
		return true;
	}
	if (attr.len > 6 && begins(attr, "xmlns:"))
	{
		*prefix = fg_slice(attr, 6, attr.len);
		return true;
	}
	return false;
}

static bool declares_namespace(dd_string attrs)
{
	size_t pos = 0;
	dd_string key;
	dd_string value;
	dd_string prefix;
	while (fg_html_attr_next(attrs, &pos, &key, &value))
	{
		if (namespace_prefix(key, &prefix))
		{
			return true;
		}
	}
	return false;
}

static dd_string namespace_uri(const namespace_scope* scopes, size_t count, dd_string prefix)
{
	while (count != 0)
	{
		size_t pos = 0;
		dd_string key;
		dd_string value;
		dd_string bound;
		count -= 1;
		while (fg_html_attr_next(scopes[count].attrs, &pos, &key, &value))
		{
			if (namespace_prefix(key, &bound) && dd_string_eq(prefix, bound))
			{
				return value;
			}
		}
	}
	return dd_string_make(NULL, 0);
}

static numeric_format registry_format(dd_string uri, dd_string name)
{
	static const char registry[] = "http://www.xbrl.org/inlineXBRL/transformation/";
	if (begins(uri, registry))
	{
		dd_string version = fg_slice(uri, sizeof registry - 1, uri.len);
		if (fg_equal(version, "2020-02-12") || fg_equal(version, "2022-02-16"))
		{
			if (fg_equal(name, "num-dot-decimal"))
			{
				return (numeric_format){NUM_DECIMAL, '.', true, true};
			}
			if (fg_equal(name, "num-comma-decimal"))
			{
				return (numeric_format){NUM_DECIMAL, ',', true, true};
			}
			if (fg_equal(name, "fixed-zero"))
			{
				return (numeric_format){.kind = NUM_FIXED_ZERO};
			}
		}
		else if (fg_equal(version, "2011-07-31") || fg_equal(version, "2015-02-26"))
		{
			if (fg_equal(name, "numdotdecimal"))
			{
				return (numeric_format){NUM_GROUPED, '.', true, true};
			}
			if (fg_equal(name, "numcommadecimal"))
			{
				return (numeric_format){NUM_GROUPED, ',', true, true};
			}
			if (fg_equal(name, "zerodash"))
			{
				return (numeric_format){.kind = NUM_DASH};
			}
		}
		else if (fg_equal(version, "2010-04-20"))
		{
			if (fg_equal(name, "numcommadot") || fg_equal(name, "numspacedot"))
			{
				bool space = fg_equal(name, "numspacedot");
				return (numeric_format){NUM_LEGACY_GROUPED, '.', !space, space};
			}
			if (fg_equal(name, "numdotcomma") || fg_equal(name, "numspacecomma"))
			{
				bool space = fg_equal(name, "numspacecomma");
				return (numeric_format){NUM_LEGACY_GROUPED, ',', !space, space};
			}
			if (fg_equal(name, "numdash"))
			{
				return (numeric_format){.kind = NUM_HYPHEN};
			}
		}
	}
	return (numeric_format){.kind = NUM_UNSUPPORTED};
}

static dd_status resolve_format(dd_string name, bool present, const namespace_scope* scopes, size_t count,
                                dd_memory_file* temp, numeric_format* out, dd_error* error)
{
	dd_string prefix = dd_string_make(NULL, 0);
	size_t i;
	dd_status s;
	if (!present)
	{
		*out = (numeric_format){.kind = NUM_PLAIN, .decimal = '.'};
		return DD_OK;
	}
	name = fg_sec_trim(name);
	for (i = 0; i < name.len; ++i)
	{
		if (name.p[i] == ':')
		{
			if (i == 0)
			{
				*out = (numeric_format){.kind = NUM_UNSUPPORTED};
				return DD_OK;
			}
			prefix = fg_slice(name, 0, i);
			name = fg_slice(name, i + 1, name.len);
			break;
		}
	}
	temp->len = 0;
	s = fg_html_entities(namespace_uri(scopes, count, prefix), temp, error);
	if (s == DD_OK)
	{
		*out = registry_format(fg_text(temp), name);
	}
	return s;
}

/* Validates the selected lexical form while copying digits and a canonical decimal point. */
static dd_status number_digits(dd_string text, numeric_format format, dd_memory_file* clean, int32_t* power,
                               dd_error* error)
{
	size_t i;
	size_t integral = 0;
	size_t fraction = 0;
	size_t group = 0;
	bool grouped = false;
	bool decimal = false;
	bool legacy = format.kind == NUM_LEGACY_GROUPED;
	bool grouped_format = legacy || format.kind == NUM_GROUPED;
	uint8_t punctuation = format.decimal == '.' ? (uint8_t)',' : (uint8_t)'.';
	for (i = 0; i < text.len; ++i)
	{
		uint8_t c = text.p[i];
		uint8_t put = c;
		dd_status s;
		bool nbsp = c == 0xc2 && i + 1 < text.len && text.p[i + 1] == 0xa0;
		bool space = format.space && (c == ' ' || nbsp);
		if (format.kind == NUM_PLAIN && (c == 'e' || c == 'E'))
		{
			int32_t exponent = 0;
			dd_string suffix = fg_slice(text, i + 1, text.len);
			if (suffix.len == 0 || (integral == 0 && fraction == 0))
			{
				return fg_fail(error, DD_MALFORMED, "Invalid XBRL numeric exponent");
			}
			s = signed_integer(suffix, &exponent, error);
			if (s != DD_OK)
			{
				return s;
			}
			*power += exponent;
			if (*power > MAX_POWER || *power < -MAX_POWER)
			{
				return fg_fail(error, DD_LIMIT, "XBRL scaled exponent exceeds 100000");
			}
			return DD_OK;
		}
		if (space || (format.punctuation && c == punctuation && !decimal))
		{
			if (grouped_format)
			{
				if (decimal || group == 0 || (grouped && group % 3 != 0))
				{
					return fg_fail(error, DD_MALFORMED, "Invalid XBRL digit group");
				}
				grouped = true;
				group = 0;
			}
			i += nbsp ? 1u : 0u;
			continue;
		}
		if (c == format.decimal)
		{
			if (decimal || (grouped && (group == 0 || group % 3 != 0)))
			{
				return fg_fail(error, DD_MALFORMED, "Invalid XBRL decimal separator or digit group");
			}
			decimal = true;
			put = '.';
		}
		else if (c >= '0' && c <= '9')
		{
			if (decimal)
			{
				fraction += 1;
			}
			else
			{
				integral += 1;
				group += 1;
				if (legacy && group > 3)
				{
					return fg_fail(error, DD_MALFORMED, "Invalid XBRL digit group");
				}
			}
		}
		else
		{
			return fg_fail(error, DD_MALFORMED, "Invalid XBRL numeric text");
		}
		s = fg_put_byte(clean, put, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	if ((integral == 0 && fraction == 0) || (grouped_format && integral == 0) ||
	    (grouped && (group == 0 || group % 3 != 0)) || (format.kind != NUM_PLAIN && decimal && fraction == 0))
	{
		return fg_fail(error, DD_MALFORMED, "Incomplete XBRL number or digit group");
	}
	return DD_OK;
}

/* text as an exact JSON number into number: its sign - parentheses, '-' or U+2212 make it negative, and a sign
   attribute of '-' inverts that - its leading zeros dropped, and power as an exponent. */
static dd_status number_text(dd_string text, bool invert, numeric_format format, int32_t power, dd_arena* scratch,
                             dd_memory_file* number, dd_error* error)
{
	dd_memory_file clean;
	size_t first = 0;
	bool negative = false;
	dd_status s;
	if (format.kind == NUM_PLAIN && text.len >= 2 && text.p[0] == '(' && text.p[text.len - 1] == ')')
	{
		negative = true;
		text = fg_sec_trim(fg_slice(text, 1, text.len - 1));
	}
	if (format.kind == NUM_PLAIN && text.len != 0 && (text.p[0] == '-' || text.p[0] == '+'))
	{
		if (text.p[0] == '-')
		{
			negative = true;
		}
		text = fg_slice(text, 1, text.len);
	}
	else if (format.kind == NUM_PLAIN && begins(text, "\xe2\x88\x92"))
	{
		negative = true;
		text = fg_slice(text, 3, text.len);
	}
	if (invert)
	{
		negative = !negative;
	}
	dd_memory_file_growable(&clean, scratch);
	s = number_digits(text, format, &clean, &power, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (negative)
	{
		s = fg_put_byte(number, '-', error);
	}
	while (first + 1 < clean.len && clean.p[first] == '0' && clean.p[first + 1] != '.')
	{
		first += 1;
	}
	if (s == DD_OK && clean.p[first] == '.')
	{
		s = fg_put_byte(number, '0', error);
	}
	if (s == DD_OK)
	{
		s = fg_put_string(number, fg_slice(fg_text(&clean), first, clean.len), error);
	}
	if (s == DD_OK && number->p[number->len - 1] == '.')
	{
		s = fg_put_byte(number, '0', error);
	}
	if (s == DD_OK && power != 0)
	{
		char exponent[32];
		(void)snprintf(exponent, sizeof exponent, "e%" PRId32, power);
		s = fg_put_cstr(number, exponent, error);
	}
	return s;
}

static bool format_is(dd_string format, const char* name)
{
	return fg_sec_iequal(format, dd_string_cstr(name));
}

static bool dash_text(dd_string text)
{
	static const dd_string dashes[] = {DD_STR("-"),
	                                   DD_STR("\xd6\x8a"),
	                                   DD_STR("\xd6\xbe"),
	                                   DD_STR("\xe2\x80\x90"),
	                                   DD_STR("\xe2\x80\x91"),
	                                   DD_STR("\xe2\x80\x92"),
	                                   DD_STR("\xe2\x80\x93"),
	                                   DD_STR("\xe2\x80\x94"),
	                                   DD_STR("\xe2\x80\x95"),
	                                   DD_STR("\xef\xb9\x98"),
	                                   DD_STR("\xef\xb9\xa3"),
	                                   DD_STR("\xef\xbc\x8d")};
	size_t i;
	for (i = 0; i < sizeof dashes / sizeof dashes[0]; ++i)
	{
		if (dd_string_eq(text, dashes[i]))
		{
			return true;
		}
	}
	return false;
}

/* fact.value for an ix:nonFraction: the exact number, or null for nil, missing, dash or unsupported text. */
static dd_status numeric_value(xbrl* x, fg_json* fact, numeric_format format, bool nil, dd_error* error)
{
	dd_string text = fg_sec_trim(fg_json_string(get(fact, "text")));
	dd_string sign = fg_json_string(get(fact, "sign"));
	dd_string decimals = fg_json_string(get(fact, "decimals"));
	int32_t power = 0;
	int32_t precision = 0; /* checked, never applied: decimals states precision, not rounding */
	bool zero = false;
	fg_json* value = NULL;
	dd_memory_file number;
	dd_status s = signed_integer(fg_json_string(get(fact, "scale")), &power, error);
	if (s == DD_OK && decimals.len != 0 && !format_is(decimals, "INF"))
	{
		s = signed_integer(decimals, &precision, error);
	}
	if (s == DD_OK && sign.len != 0 && !fg_equal(sign, "-") && !fg_equal(sign, "+"))
	{
		s = fg_fail(error, DD_MALFORMED, "Invalid XBRL sign");
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (nil || format.kind == NUM_UNSUPPORTED || (text.len == 0 && format.kind != NUM_FIXED_ZERO) ||
	    (format.kind == NUM_PLAIN && (dash_text(text) || format_is(text, "N/A"))))
	{
		s = fg_json_new(FG_JSON_NULL, x->arena, &value, error);
	}
	else
	{
		if (format.kind == NUM_HYPHEN || format.kind == NUM_DASH)
		{
			zero = format.kind == NUM_HYPHEN ? fg_equal(text, "-") : dash_text(text);
			if (!zero)
			{
				return fg_fail(error, DD_MALFORMED, "Invalid XBRL zero-dash value");
			}
		}
		if (zero || format.kind == NUM_FIXED_ZERO)
		{
			text = dd_string_cstr("0");
			format = (numeric_format){.kind = NUM_PLAIN, .decimal = '.'};
		}
		dd_memory_file_growable(&number, x->scratch);
		s = number_text(text, fg_equal(sign, "-"), format, power, x->scratch, &number, error);
		if (s == DD_OK)
		{
			s = fg_json_new_number(fg_text(&number), x->arena, &value, error);
		}
	}
	return s == DD_OK ? fg_sec_set_value(fact, "value", value, error) : s;
}

static dd_status context_copy(dd_arena* arena, fg_json* fact, const fg_json* context, dd_error* error)
{
	static const char* const strings[] = {"start", "end", "instant"};
	static const char* const times[] = {"period_start", "period_end"};
	size_t i;
	dd_status s = DD_OK;
	for (i = 0; i < sizeof strings / sizeof strings[0] && s == DD_OK; ++i)
	{
		const fg_json* v = get(context, strings[i]);
		if (v != NULL)
		{
			s = fg_sec_set_string(arena, fact, strings[i], fg_json_string(v), error);
		}
	}
	for (i = 0; i < sizeof times / sizeof times[0] && s == DD_OK; ++i)
	{
		const fg_json* v = get(context, times[i]);
		int64_t value = 0;
		if (v != NULL)
		{
			s = fg_json_i64(v, &value, error);
			if (s == DD_OK)
			{
				s = fg_sec_set_i64(arena, fact, times[i], value, error);
			}
		}
	}
	if (s == DD_OK && get(context, "forever") != NULL)
	{
		s = fg_sec_set_bool(arena, fact, "forever", true, error);
	}
	return s;
}

/* fact[key] = the tag's attribute attr, its entities decoded through text, which it reuses. */
static dd_status attr_string(xbrl* x, fg_json* fact, const char* key, const fg_html_tag* t, const char* attr,
                             dd_memory_file* text, dd_error* error)
{
	dd_status s;
	text->len = 0;
	s = fg_html_entities(fg_html_attr(t, attr, NULL), text, error);
	return s == DD_OK ? fg_sec_set_string(x->arena, fact, key, fg_text(text), error) : s;
}

static dd_status nil_attr(const fg_html_tag* t, bool* nil, dd_error* error)
{
	dd_string text = fg_html_attr(t, "xsi:nil", NULL);
	*nil = false;
	if (text.len == 0)
	{
		return DD_OK;
	}
	if (format_is(text, "true") || fg_equal(text, "1"))
	{
		*nil = true;
		return DD_OK;
	}
	if (format_is(text, "false") || fg_equal(text, "0"))
	{
		return DD_OK;
	}
	return fg_fail(error, DD_MALFORMED, "Invalid XBRL nil attribute");
}

/* The fact tag opens, as an object in arena; its working text in scratch, which the caller restores. */
static dd_status fact_parse(xbrl* x, const fg_html_tag* t, bool numeric, const namespace_scope* scopes,
                            size_t scope_count, fg_json** out, dd_error* error)
{
	static const char* const attrs[][2] = {{"name", "name"},         {"context", "contextRef"}, {"unit", "unitRef"},
	                                       {"decimals", "decimals"}, {"scale", "scale"},        {"sign", "sign"},
	                                       {"format", "format"}};
	fg_json* fact = NULL;
	fg_json* value = NULL;
	const fg_json* context;
	dd_memory_file text;
	numeric_format format = {.kind = NUM_UNSUPPORTED};
	bool nil = false;
	size_t i;
	dd_status s = fg_json_new(FG_JSON_OBJECT, x->arena, &fact, error);
	dd_memory_file_growable(&text, x->scratch);
	for (i = 0; i < sizeof attrs / sizeof attrs[0] && s == DD_OK; ++i)
	{
		s = attr_string(x, fact, attrs[i][0], t, attrs[i][1], &text, error);
	}
	if (s == DD_OK && fg_json_string(get(fact, "name")).len == 0)
	{
		s = fg_fail(error, DD_MALFORMED, "Missing inline XBRL concept name");
	}
	if (s == DD_OK)
	{
		s = nil_attr(t, &nil, error);
	}
	if (s == DD_OK && numeric)
	{
		bool present;
		(void)fg_html_attr(t, "format", &present);
		s = resolve_format(fg_json_string(get(fact, "format")), present, scopes, scope_count, &text, &format, error);
	}
	if (s == DD_OK)
	{
		text.len = 0;
		s = collect_text(x, t, &text, error);
	}
	if (s == DD_OK)
	{
		s = fg_sec_set_string(x->arena, fact, "text", fg_text(&text), error);
	}
	if (s == DD_OK)
	{
		s = fg_sec_set_bool(x->arena, fact, "numeric", numeric, error);
	}
	if (s == DD_OK)
	{
		s = fg_sec_set_bool(x->arena, fact, "nil", nil, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	context = fg_json_get(x->contexts, fg_json_string(get(fact, "context")));
	if (context != NULL)
	{
		s = context_copy(x->arena, fact, context, error);
	}
	if (s == DD_OK && numeric)
	{
		s = numeric_value(x, fact, format, nil, error);
	}
	else if (s == DD_OK)
	{
		s = fg_json_new(FG_JSON_NULL, x->arena, &value, error);
		if (s == DD_OK)
		{
			s = fg_sec_set_value(fact, "value", value, error);
		}
	}
	if (s == DD_OK)
	{
		*out = fact;
	}
	return s;
}

static dd_status facts_read(xbrl* x, fg_json* facts, dd_error* error)
{
	namespace_scope scopes[MAX_NAMESPACE_SCOPES];
	size_t scope_count = 0;
	size_t pos = 0;
	bool found = true;
	dd_status s = DD_OK;
	while (s == DD_OK)
	{
		fg_html_tag t;
		fg_json* fact = NULL;
		dd_arena_mark mark;
		bool numeric;
		s = scan_tag(x->html, &pos, &t, &found, error);
		if (s != DD_OK || !found)
		{
			break;
		}
		while (scope_count != 0 && t.start >= scopes[scope_count - 1].end)
		{
			scope_count -= 1;
		}
		if (!t.closing && declares_namespace(t.attrs))
		{
			size_t end = 0;
			size_t after;
			if (scope_count == MAX_NAMESPACE_SCOPES)
			{
				return fg_fail(error, DD_LIMIT, "Inline XBRL namespace nesting limit");
			}
			s = fg_html_close(x->html, &t, &end, &after, error);
			if (s != DD_OK)
			{
				return s;
			}
			scopes[scope_count] = (namespace_scope){t.attrs, end};
			scope_count += 1;
		}
		numeric = fg_html_is(&t, "ix:nonfraction");
		if (t.closing || (!numeric && !fg_html_is(&t, "ix:nonnumeric")))
		{
			continue;
		}
		mark = dd_arena_save(x->scratch);
		s = fact_parse(x, &t, numeric, scopes, scope_count, &fact, error);
		if (s == DD_OK)
		{
			s = fg_json_append(facts, fact, error);
		}
		dd_arena_restore(x->scratch, mark);
	}
	return s;
}

dd_status fg_xbrl_extract(dd_string html, dd_arena* arena, dd_arena* scratch, fg_json** out, dd_error* error)
{
	xbrl x;
	fg_json* facts = NULL;
	dd_arena_mark arena_mark;
	dd_arena_mark scratch_mark;
	dd_status s;
	if (out == NULL || arena == NULL || scratch == NULL || arena == scratch)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "XBRL extraction needs an output and two arenas");
	}
	s = fg_sec_utf8(html, error);
	if (s != DD_OK)
	{
		return s;
	}
	memset(&x, 0, sizeof x);
	x.html = html;
	x.arena = arena;
	x.scratch = scratch;
	arena_mark = dd_arena_save(arena);
	scratch_mark = dd_arena_save(scratch);
	dd_memory_file_growable(&x.temp, scratch);
	s = fg_json_new(FG_JSON_OBJECT, scratch, &x.contexts, error);
	if (s == DD_OK)
	{
		s = fg_json_new(FG_JSON_OBJECT, scratch, &x.continuations, error);
	}
	if (s == DD_OK)
	{
		s = indexes(&x, error);
	}
	if (s == DD_OK)
	{
		s = fg_json_new(FG_JSON_ARRAY, arena, &facts, error);
	}
	if (s == DD_OK)
	{
		s = facts_read(&x, facts, error);
	}
	dd_arena_restore(scratch, scratch_mark);
	if (s != DD_OK)
	{
		dd_arena_restore(arena, arena_mark);
		return s;
	}
	*out = facts;
	return DD_OK;
}
