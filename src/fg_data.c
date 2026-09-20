/* fg_data.c - JSON trees in an arena, parsed and written without recursion; RFC 4180 CSV; .env files.
   SPDX-License-Identifier: MIT */

#include "fg_data.h"

#include "fg_base.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>

/* The exact decimal conversion builds binary64 doubles bit by bit. */
_Static_assert(FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && DBL_MIN_EXP == -1021,
               "JSON's exact floating conversion needs IEEE 754 binary64 doubles");

typedef struct json_entry
{
	dd_string key; /* objects only */
	fg_json* value;
} json_entry;

struct fg_json
{
	fg_json_kind kind;
	bool boolean;
	dd_string text; /* a string's bytes, a number's lexeme */
	json_entry* entries;
	size_t count;
	size_t cap;
	size_t height; /* levels of values from this one down, itself included */
	fg_json* parent;
	dd_arena* arena; /* where it and its entries live */
};

/* ---- Shared ------------------------------------------------------------------------------------------------- */

static dd_status data_error(dd_error* error, dd_status status, const char* message, size_t position)
{
	char text[256];
	(void)snprintf(text, sizeof text, "%s at byte %zu", message, position);
	return fg_fail(error, status, text);
}

static bool is_digit(char c)
{
	return c >= '0' && c <= '9';
}

static bool is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool is_horizontal(char c)
{
	return c == ' ' || c == '\t';
}

static int32_t compare(dd_string a, dd_string b)
{
	size_t common = a.len < b.len ? a.len : b.len;
	int r = common != 0 ? memcmp(a.p, b.p, common) : 0;
	if (r != 0)
	{
		return r < 0 ? -1 : 1;
	}
	return a.len == b.len ? 0 : (a.len < b.len ? -1 : 1);
}

static dd_status utf8_validate(dd_string text, bool allow_nul, dd_error* error)
{
	size_t i = 0;
	if (text.p == NULL && text.len != 0)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "NULL input with nonzero length");
	}
	while (i < text.len)
	{
		size_t start = i;
		size_t n;
		size_t j;
		uint8_t c = text.p[i];
		uint32_t cp;
		uint32_t minimum;
		i += 1;
		if (c < 0x80)
		{
			if (c == 0 && !allow_nul)
			{
				return data_error(error, DD_MALFORMED, "Unexpected NUL", start);
			}
			continue;
		}
		if (c >= 0xc2 && c <= 0xdf)
		{
			n = 1;
			cp = c & 31u;
			minimum = 0x80;
		}
		else if (c >= 0xe0 && c <= 0xef)
		{
			n = 2;
			cp = c & 15u;
			minimum = 0x800;
		}
		else if (c >= 0xf0 && c <= 0xf4)
		{
			n = 3;
			cp = c & 7u;
			minimum = 0x10000;
		}
		else
		{
			return data_error(error, DD_MALFORMED, "Invalid UTF-8 lead byte", start);
		}
		if (n > text.len - i)
		{
			return data_error(error, DD_MALFORMED, "Truncated UTF-8", start);
		}
		for (j = 0; j < n; ++j)
		{
			c = text.p[i];
			i += 1;
			if ((c & 0xc0u) != 0x80u)
			{
				return data_error(error, DD_MALFORMED, "Invalid UTF-8 continuation", i - 1);
			}
			cp = (cp << 6) | (c & 63u);
		}
		if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
		{
			return data_error(error, DD_MALFORMED, "Invalid UTF-8 code point", start);
		}
	}
	return DD_OK;
}

/* Writes cp as UTF-8 at out, returning the bytes written (at most 4). */
static size_t utf8_encode(uint32_t cp, uint8_t* out)
{
	if (cp < 0x80)
	{
		out[0] = (uint8_t)cp;
		return 1;
	}
	if (cp < 0x800)
	{
		out[0] = (uint8_t)(0xc0u | (cp >> 6));
		out[1] = (uint8_t)(0x80u | (cp & 63u));
		return 2;
	}
	if (cp < 0x10000)
	{
		out[0] = (uint8_t)(0xe0u | (cp >> 12));
		out[1] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
		out[2] = (uint8_t)(0x80u | (cp & 63u));
		return 3;
	}
	out[0] = (uint8_t)(0xf0u | (cp >> 18));
	out[1] = (uint8_t)(0x80u | ((cp >> 12) & 63u));
	out[2] = (uint8_t)(0x80u | ((cp >> 6) & 63u));
	out[3] = (uint8_t)(0x80u | (cp & 63u));
	return 4;
}

static size_t skip_bom(dd_string text)
{
	return text.len >= 3 && text.p[0] == 0xef && text.p[1] == 0xbb && text.p[2] == 0xbf ? 3 : 0;
}

static dd_status record_end(dd_string text, size_t* position, dd_error* error)
{
	if (fg_at(text, *position) == '\r')
	{
		if (text.len - *position < 2 || fg_at(text, *position + 1) != '\n')
		{
			return data_error(error, DD_MALFORMED, "Bare CR record ending", *position);
		}
		*position += 1;
	}
	*position += 1;
	return DD_OK;
}

/* ---- JSON values -------------------------------------------------------------------------------------------- */

static dd_status json_allocate(dd_arena* arena, fg_json_kind kind, fg_json** out, dd_error* error)
{
	fg_json* value;
	if (arena == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing JSON arena");
	}
	value = (fg_json*)dd_arena_alloc(arena, sizeof(fg_json), 8);
	if (value == NULL)
	{
		return fg_fail(error, fg_arena_refusal(arena), "Cannot allocate JSON value");
	}
	value->kind = kind;
	value->height = 1;
	value->arena = arena;
	*out = value;
	return DD_OK;
}

/* Room for one more entry in value. */
static dd_status json_slot(fg_json* value, dd_error* error)
{
	size_t cap;
	size_t old_bytes;
	size_t new_bytes;
	json_entry* p;
	if (value->count < value->cap)
	{
		return DD_OK;
	}
	cap = value->cap != 0 ? value->cap : 8;
	if (value->cap != 0 && !dd_mul_size(value->cap, 2, &cap))
	{
		return fg_fail(error, DD_LIMIT, "Too many JSON members");
	}
	if (!dd_mul_size(value->cap, sizeof(json_entry), &old_bytes) || !dd_mul_size(cap, sizeof(json_entry), &new_bytes))
	{
		return fg_fail(error, DD_LIMIT, "Data allocation size overflow");
	}
	p = (json_entry*)dd_arena_grow(value->arena, value->entries, old_bytes, new_bytes, 8);
	if (p == NULL)
	{
		return fg_fail(error, fg_arena_refusal(value->arena), "Cannot allocate data entries");
	}
	value->entries = p;
	value->cap = cap;
	return DD_OK;
}

fg_json_kind fg_json_type(const fg_json* value)
{
	return value != NULL ? value->kind : FG_JSON_NULL;
}

/* The index where key is, or would go, in object's sorted entries. */
static size_t json_find(const fg_json* object, dd_string key, bool* found)
{
	size_t lo = 0;
	size_t hi = object->count;
	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2;
		if (compare(object->entries[mid].key, key) < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	*found = lo < object->count && compare(object->entries[lo].key, key) == 0;
	return lo;
}

const fg_json* fg_json_get(const fg_json* object, dd_string key)
{
	bool found;
	size_t index;
	if (object == NULL || object->kind != FG_JSON_OBJECT || (key.p == NULL && key.len != 0))
	{
		return NULL;
	}
	index = json_find(object, key, &found);
	return found ? object->entries[index].value : NULL;
}

const fg_json* fg_json_at(const fg_json* array, size_t index)
{
	if (array == NULL || array->kind != FG_JSON_ARRAY || index >= array->count)
	{
		return NULL;
	}
	return array->entries[index].value;
}

size_t fg_json_size(const fg_json* value)
{
	return value != NULL ? value->count : 0;
}

dd_string fg_json_key(const fg_json* object, size_t index)
{
	if (object == NULL || object->kind != FG_JSON_OBJECT || index >= object->count)
	{
		return dd_string_make(NULL, 0);
	}
	return object->entries[index].key;
}

dd_string fg_json_string(const fg_json* value)
{
	return value != NULL && value->kind == FG_JSON_STRING ? value->text : dd_string_make(NULL, 0);
}

dd_string fg_json_number_text(const fg_json* value)
{
	return value != NULL && value->kind == FG_JSON_NUMBER ? value->text : dd_string_make(NULL, 0);
}

dd_status fg_json_bool(const fg_json* value, bool* out, dd_error* error)
{
	if (out == NULL || value == NULL || value->kind != FG_JSON_BOOL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Expected JSON boolean and output");
	}
	*out = value->boolean;
	return DD_OK;
}

/* ---- Sorting ------------------------------------------------------------------------------------------------ */

static void entry_sift(json_entry* e, size_t root, size_t end)
{
	for (;;)
	{
		size_t child = 2 * root + 1;
		size_t best = root;
		json_entry t;
		if (child < end && compare(e[best].key, e[child].key) < 0)
		{
			best = child;
		}
		if (child + 1 < end && compare(e[best].key, e[child + 1].key) < 0)
		{
			best = child + 1;
		}
		if (best == root)
		{
			return;
		}
		t = e[root];
		e[root] = e[best];
		e[best] = t;
		root = best;
	}
}

/* Heapsort by key: in place, without recursion. Equal keys are refused by the caller, so stability does not matter. */
static void entry_sort(json_entry* e, size_t n)
{
	size_t i;
	for (i = n / 2; i > 0; --i)
	{
		entry_sift(e, i - 1, n);
	}
	for (i = n; i > 1; --i)
	{
		json_entry t = e[0];
		e[0] = e[i - 1];
		e[i - 1] = t;
		entry_sift(e, 0, i - 1);
	}
}

/* ---- Parsing ------------------------------------------------------------------------------------------------ */

static dd_status number_end(dd_string text, size_t* position, dd_error* error)
{
	size_t p = *position;
	if (p < text.len && fg_at(text, p) == '-')
	{
		p += 1;
	}
	if (p == text.len || !is_digit(fg_at(text, p)))
	{
		return data_error(error, DD_MALFORMED, "Expected JSON number digit", p);
	}
	if (fg_at(text, p) == '0')
	{
		p += 1;
	}
	else
	{
		while (p < text.len && is_digit(fg_at(text, p)))
		{
			p += 1;
		}
	}
	if (p < text.len && fg_at(text, p) == '.')
	{
		p += 1;
		if (p == text.len || !is_digit(fg_at(text, p)))
		{
			return data_error(error, DD_MALFORMED, "Expected fraction digit", p);
		}
		while (p < text.len && is_digit(fg_at(text, p)))
		{
			p += 1;
		}
	}
	if (p < text.len && (fg_at(text, p) == 'e' || fg_at(text, p) == 'E'))
	{
		p += 1;
		if (p < text.len && (fg_at(text, p) == '+' || fg_at(text, p) == '-'))
		{
			p += 1;
		}
		if (p == text.len || !is_digit(fg_at(text, p)))
		{
			return data_error(error, DD_MALFORMED, "Expected exponent digit", p);
		}
		while (p < text.len && is_digit(fg_at(text, p)))
		{
			p += 1;
		}
	}
	*position = p;
	return DD_OK;
}

typedef struct json_parser
{
	dd_string text;
	size_t position;
	dd_arena* arena;
	dd_error* error;
} json_parser;

static void parser_ws(json_parser* p)
{
	while (p->position < p->text.len && is_space(fg_at(p->text, p->position)))
	{
		p->position += 1;
	}
}

static dd_status parser_hex(json_parser* p, uint32_t* out)
{
	uint32_t cp = 0;
	size_t i;
	for (i = 0; i < 4; ++i)
	{
		char c;
		uint32_t digit;
		if (p->position == p->text.len)
		{
			return data_error(p->error, DD_MALFORMED, "Truncated Unicode escape", p->position);
		}
		c = fg_at(p->text, p->position);
		p->position += 1;
		if (is_digit(c))
		{
			digit = (uint32_t)(c - '0');
		}
		else if (c >= 'a' && c <= 'f')
		{
			digit = (uint32_t)(c - 'a' + 10);
		}
		else if (c >= 'A' && c <= 'F')
		{
			digit = (uint32_t)(c - 'A' + 10);
		}
		else
		{
			return data_error(p->error, DD_MALFORMED, "Invalid Unicode hex digit", p->position - 1);
		}
		cp = (cp << 4) | digit;
	}
	*out = cp;
	return DD_OK;
}

/* A string at the position, decoded into the arena: an escape never decodes longer than it is written, so the raw
   length bounds the copy. */
static dd_status parser_string(json_parser* p, dd_string* out)
{
	size_t start;
	size_t end;
	uint8_t* bytes;
	size_t len = 0;
	if (p->position == p->text.len || fg_at(p->text, p->position) != '"')
	{
		return data_error(p->error, DD_MALFORMED, "Expected JSON string", p->position);
	}
	p->position += 1;
	start = p->position;
	end = start;
	while (end < p->text.len && fg_at(p->text, end) != '"')
	{
		end += fg_at(p->text, end) == '\\' && end + 1 < p->text.len ? 2 : 1;
	}
	bytes = (uint8_t*)dd_arena_alloc_uninit(p->arena, end - start + 1, 1);
	if (bytes == NULL)
	{
		return fg_fail(p->error, fg_arena_refusal(p->arena), "Cannot allocate JSON string");
	}
	while (p->position < p->text.len)
	{
		char c = fg_at(p->text, p->position);
		p->position += 1;
		if (c == '"')
		{
			bytes[len] = 0;
			*out = dd_string_make(bytes, len);
			return DD_OK;
		}
		if ((uint8_t)c < 0x20)
		{
			return data_error(p->error, DD_MALFORMED, "Unescaped JSON control character", p->position - 1);
		}
		if (c == '\\')
		{
			if (p->position == p->text.len)
			{
				return data_error(p->error, DD_MALFORMED, "Truncated JSON escape", p->position);
			}
			c = fg_at(p->text, p->position);
			p->position += 1;
			if (c == 'u')
			{
				uint32_t cp = 0;
				uint32_t low = 0;
				dd_status s = parser_hex(p, &cp);
				if (s != DD_OK)
				{
					return s;
				}
				if (cp >= 0xd800 && cp <= 0xdbff)
				{
					if (p->text.len - p->position < 2 || fg_at(p->text, p->position) != '\\' ||
					    fg_at(p->text, p->position + 1) != 'u')
					{
						return data_error(p->error, DD_MALFORMED, "Missing low surrogate", p->position);
					}
					p->position += 2;
					s = parser_hex(p, &low);
					if (s != DD_OK)
					{
						return s;
					}
					if (low < 0xdc00 || low > 0xdfff)
					{
						return data_error(p->error, DD_MALFORMED, "Invalid low surrogate", p->position - 4);
					}
					cp = 0x10000u + ((cp - 0xd800u) << 10) + low - 0xdc00u;
				}
				else if (cp >= 0xdc00 && cp <= 0xdfff)
				{
					return data_error(p->error, DD_MALFORMED, "Lone low surrogate", p->position - 4);
				}
				len += utf8_encode(cp, bytes + len);
				continue;
			}
			if (c == 'b')
			{
				c = '\b';
			}
			else if (c == 'f')
			{
				c = '\f';
			}
			else if (c == 'n')
			{
				c = '\n';
			}
			else if (c == 'r')
			{
				c = '\r';
			}
			else if (c == 't')
			{
				c = '\t';
			}
			else if (c != '"' && c != '\\' && c != '/')
			{
				return data_error(p->error, DD_MALFORMED, "Invalid JSON escape", p->position - 1);
			}
		}
		bytes[len] = (uint8_t)c;
		len += 1;
	}
	return data_error(p->error, DD_MALFORMED, "Unterminated JSON string", p->position);
}

/* A scalar at the position: a string, a number, true, false or null. */
static dd_status parser_scalar(json_parser* p, fg_json** out)
{
	char c = fg_at(p->text, p->position);
	fg_json* value = NULL;
	dd_status s;
	if (c == '"')
	{
		s = json_allocate(p->arena, FG_JSON_STRING, &value, p->error);
		if (s == DD_OK)
		{
			s = parser_string(p, &value->text);
		}
	}
	else if (c == 't' || c == 'f' || c == 'n')
	{
		const char* word = c == 't' ? "true" : (c == 'f' ? "false" : "null");
		size_t len = c == 'f' ? 5 : 4;
		if (p->text.len - p->position < len || memcmp(p->text.p + p->position, word, len) != 0)
		{
			return data_error(p->error, DD_MALFORMED, "Invalid JSON literal", p->position);
		}
		s = json_allocate(p->arena, c == 'n' ? FG_JSON_NULL : FG_JSON_BOOL, &value, p->error);
		if (s == DD_OK)
		{
			value->boolean = c == 't';
			p->position += len;
		}
	}
	else
	{
		size_t start = p->position;
		s = number_end(p->text, &p->position, p->error);
		if (s == DD_OK)
		{
			s = json_allocate(p->arena, FG_JSON_NUMBER, &value, p->error);
		}
		if (s == DD_OK)
		{
			value->text = fg_copy(p->arena, fg_slice(p->text, start, p->position), &s);
			if (s != DD_OK)
			{
				return fg_fail(p->error, s, "Cannot allocate JSON number");
			}
		}
	}
	if (s == DD_OK)
	{
		*out = value;
	}
	return s;
}

/* Adds child to container under key; a finished child's height raises the container's. */
static dd_status parser_attach(json_parser* p, fg_json* container, dd_string key, fg_json* child)
{
	dd_status s = json_slot(container, p->error);
	if (s != DD_OK)
	{
		return s;
	}
	container->entries[container->count].key = key;
	container->entries[container->count].value = child;
	container->count += 1;
	child->parent = container;
	if (child->height + 1 > container->height)
	{
		container->height = child->height + 1;
	}
	return DD_OK;
}

/* Sorts a closed object's members and refuses a key given twice. */
static dd_status parser_close_object(json_parser* p, fg_json* object)
{
	size_t i;
	if (object->count < 2)
	{
		return DD_OK;
	}
	entry_sort(object->entries, object->count);
	for (i = 1; i < object->count; ++i)
	{
		if (compare(object->entries[i - 1].key, object->entries[i].key) == 0)
		{
			return data_error(p->error, DD_MALFORMED, "Duplicate JSON object key", p->position);
		}
	}
	return DD_OK;
}

/* An object member's key and its ':'. */
static dd_status parser_key(json_parser* p, dd_string* key)
{
	dd_status s = parser_string(p, key);
	if (s != DD_OK)
	{
		return s;
	}
	parser_ws(p);
	if (p->position == p->text.len || fg_at(p->text, p->position) != ':')
	{
		return data_error(p->error, DD_MALFORMED, "Expected ':'", p->position);
	}
	p->position += 1;
	return DD_OK;
}

/* The containers open around the value being parsed, outermost first. The depth they and the value reach is capped at
   FG_JSON_MAX_DEPTH, so the stack is a fixed array and the parse never recurses. */
typedef struct parser_stack
{
	fg_json* open[FG_JSON_MAX_DEPTH];
	size_t len;
} parser_stack;

static dd_status parse_tree(json_parser* p, fg_json** out)
{
	parser_stack stack;
	fg_json* root = NULL;
	dd_string key = dd_string_make(NULL, 0);
	dd_status s = DD_OK;
	bool want_value = true;
	stack.len = 0;
	for (;;)
	{
		fg_json* finished = NULL;
		if (want_value)
		{
			char c;
			parser_ws(p);
			if (stack.len + 1 > FG_JSON_MAX_DEPTH)
			{
				return data_error(p->error, DD_LIMIT, "JSON nesting limit exceeded", p->position);
			}
			if (p->position == p->text.len)
			{
				return data_error(p->error, DD_MALFORMED, "Expected JSON value", p->position);
			}
			c = fg_at(p->text, p->position);
			if (c == '{' || c == '[')
			{
				fg_json* container = NULL;
				s = json_allocate(p->arena, c == '{' ? FG_JSON_OBJECT : FG_JSON_ARRAY, &container, p->error);
				if (s != DD_OK)
				{
					return s;
				}
				p->position += 1;
				if (stack.len != 0)
				{
					s = parser_attach(p, stack.open[stack.len - 1], key, container);
					if (s != DD_OK)
					{
						return s;
					}
				}
				else
				{
					root = container;
				}
				stack.open[stack.len] = container;
				stack.len += 1;
				parser_ws(p);
				if (p->position < p->text.len && fg_at(p->text, p->position) == (c == '{' ? '}' : ']'))
				{
					p->position += 1;
					stack.len -= 1;
					finished = container;
					want_value = false;
				}
				else if (c == '{')
				{
					s = parser_key(p, &key);
					if (s != DD_OK)
					{
						return s;
					}
					continue;
				}
				else
				{
					key = dd_string_make(NULL, 0);
					continue;
				}
			}
			else
			{
				fg_json* scalar = NULL;
				s = parser_scalar(p, &scalar);
				if (s != DD_OK)
				{
					return s;
				}
				if (stack.len == 0)
				{
					*out = scalar;
					return DD_OK;
				}
				s = parser_attach(p, stack.open[stack.len - 1], key, scalar);
				if (s != DD_OK)
				{
					return s;
				}
				want_value = false;
			}
		}
		if (finished != NULL && finished->kind == FG_JSON_OBJECT)
		{
			s = parser_close_object(p, finished);
			if (s != DD_OK)
			{
				return s;
			}
		}
		if (finished != NULL && finished->parent != NULL && finished->height + 1 > finished->parent->height)
		{
			finished->parent->height = finished->height + 1;
		}
		if (stack.len == 0)
		{
			*out = root;
			return DD_OK;
		}
		/* After a value inside the innermost open container: a comma, or its end. */
		{
			fg_json* top = stack.open[stack.len - 1];
			char c;
			parser_ws(p);
			if (p->position == p->text.len)
			{
				return data_error(p->error, DD_MALFORMED, "Unterminated JSON container", p->position);
			}
			c = fg_at(p->text, p->position);
			p->position += 1;
			if (c == (top->kind == FG_JSON_OBJECT ? '}' : ']'))
			{
				stack.len -= 1;
				if (top->kind == FG_JSON_OBJECT)
				{
					s = parser_close_object(p, top);
					if (s != DD_OK)
					{
						return s;
					}
				}
				if (top->parent != NULL && top->height + 1 > top->parent->height)
				{
					top->parent->height = top->height + 1;
				}
				if (stack.len == 0)
				{
					*out = root;
					return DD_OK;
				}
				continue;
			}
			if (c != ',')
			{
				return data_error(p->error, DD_MALFORMED, "Expected comma or container end", p->position - 1);
			}
			parser_ws(p);
			if (top->kind == FG_JSON_OBJECT)
			{
				s = parser_key(p, &key);
				if (s != DD_OK)
				{
					return s;
				}
			}
			else
			{
				key = dd_string_make(NULL, 0);
			}
			want_value = true;
		}
	}
}

dd_status fg_json_parse(dd_string text, dd_arena* arena, fg_json** out, dd_error* error)
{
	json_parser p;
	fg_json* value = NULL;
	dd_arena_mark mark;
	dd_status s;
	if (out == NULL || arena == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing JSON output or arena");
	}
	s = utf8_validate(text, false, error);
	if (s != DD_OK)
	{
		return s;
	}
	mark = dd_arena_save(arena);
	p.text = text;
	p.position = 0;
	p.arena = arena;
	p.error = error;
	s = parse_tree(&p, &value);
	if (s == DD_OK)
	{
		parser_ws(&p);
		if (p.position != text.len)
		{
			s = data_error(error, DD_MALFORMED, "Trailing JSON data", p.position);
		}
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return s;
	}
	*out = value;
	return DD_OK;
}

/* ---- Numbers ------------------------------------------------------------------------------------------------ */

typedef struct json_decimal
{
	dd_string text;
	size_t start;
	size_t end;
	size_t first;
	size_t last;
	size_t digits;
	size_t whole;
	int64_t exponent;
	bool negative;
} json_decimal;

static dd_status decimal_parts(const fg_json* value, json_decimal* out, dd_error* error)
{
	size_t i;
	bool fraction = false;
	bool exponent_negative = false;
	memset(out, 0, sizeof *out);
	if (value == NULL || value->kind != FG_JSON_NUMBER)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Expected JSON number");
	}
	out->text = value->text;
	if (out->text.len > 1000000000u)
	{
		return fg_fail(error, DD_LIMIT, "JSON number too long to convert");
	}
	out->negative = fg_at(out->text, 0) == '-';
	out->start = out->negative ? 1 : 0;
	out->first = SIZE_MAX;
	for (i = out->start; i < out->text.len; ++i)
	{
		char c = fg_at(out->text, i);
		if (c == 'e' || c == 'E')
		{
			break;
		}
		if (c == '.')
		{
			fraction = true;
			continue;
		}
		if (c != '0')
		{
			if (out->first == SIZE_MAX)
			{
				out->first = out->digits;
			}
			out->last = out->digits;
		}
		out->digits += 1;
		if (!fraction)
		{
			out->whole += 1;
		}
	}
	out->end = i;
	if (i < out->text.len)
	{
		i += 1;
		if (fg_at(out->text, i) == '-' || fg_at(out->text, i) == '+')
		{
			exponent_negative = fg_at(out->text, i) == '-';
			i += 1;
		}
		for (; i < out->text.len; ++i)
		{
			/* Saturation keeps the range and fraction decisions without signed overflow. */
			if (out->exponent < INT64_C(2000000000))
			{
				out->exponent = out->exponent * 10 + (fg_at(out->text, i) - '0');
			}
		}
		if (exponent_negative)
		{
			out->exponent = -out->exponent;
		}
	}
	return DD_OK;
}

static dd_status json_magnitude(const fg_json* value, uint64_t* out, bool* negative, dd_error* error)
{
	json_decimal decimal;
	dd_status s = decimal_parts(value, &decimal, error);
	int64_t point;
	size_t i;
	size_t digit_index = 0;
	size_t used = 0;
	size_t needed;
	uint64_t result = 0;
	if (s != DD_OK)
	{
		return s;
	}
	*negative = decimal.negative;
	if (decimal.first == SIZE_MAX)
	{
		*out = 0;
		return DD_OK;
	}
	point = (int64_t)decimal.whole + decimal.exponent;
	if (point <= (int64_t)decimal.last)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "JSON number is not an exact integer");
	}
	if (point - (int64_t)decimal.first > 20)
	{
		return fg_fail(error, DD_LIMIT, "JSON integer is outside uint64 range");
	}
	needed = (size_t)(point - (int64_t)decimal.first);
	i = decimal.start;
	while (used < needed)
	{
		uint64_t digit = 0;
		if (i < decimal.end)
		{
			char c = fg_at(decimal.text, i);
			i += 1;
			if (c == '.')
			{
				continue;
			}
			digit_index += 1;
			if (digit_index - 1 < decimal.first)
			{
				continue;
			}
			digit = (uint64_t)(c - '0');
		}
		if (result > (UINT64_MAX - digit) / 10)
		{
			return fg_fail(error, DD_LIMIT, "JSON integer is outside uint64 range");
		}
		result = result * 10 + digit;
		used += 1;
	}
	*out = result;
	return DD_OK;
}

dd_status fg_json_u64(const fg_json* value, uint64_t* out, dd_error* error)
{
	uint64_t magnitude = 0;
	bool negative = false;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing uint64 output");
	}
	s = json_magnitude(value, &magnitude, &negative, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (negative && magnitude != 0)
	{
		return fg_fail(error, DD_LIMIT, "Negative JSON number cannot be uint64");
	}
	*out = magnitude;
	return DD_OK;
}

dd_status fg_json_i64(const fg_json* value, int64_t* out, dd_error* error)
{
	uint64_t magnitude = 0;
	bool negative = false;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing int64 output");
	}
	s = json_magnitude(value, &magnitude, &negative, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (magnitude > (uint64_t)INT64_MAX + (negative ? 1u : 0u))
	{
		return fg_fail(error, DD_LIMIT, "JSON integer is outside int64 range");
	}
	if (negative && magnitude == (uint64_t)INT64_MAX + 1u)
	{
		*out = INT64_MIN;
	}
	else
	{
		*out = negative ? -(int64_t)magnitude : (int64_t)magnitude;
	}
	return DD_OK;
}

/* Binary64 rounding boundaries are terminating decimals with at most 1075 fractional places. Keeping 1100 significant
   digits and a sticky bit tells every boundary apart, even after long tails of zeros. 160 limbs cover 10^1423 and the
   numerator shifted for subnormal rounding. */
typedef struct big_number
{
	uint32_t words[160];
	size_t count;
} big_number;

static void big_multiply(big_number* value, uint32_t factor, uint32_t add)
{
	size_t i;
	uint64_t carry = add;
	for (i = 0; i < value->count; ++i)
	{
		carry += (uint64_t)value->words[i] * factor;
		value->words[i] = (uint32_t)carry;
		carry >>= 32;
	}
	if (carry != 0)
	{
		value->words[value->count] = (uint32_t)carry;
		value->count += 1;
	}
}

static void big_power10(big_number* value, uint32_t exponent)
{
	while (exponent >= 9)
	{
		big_multiply(value, 1000000000u, 0);
		exponent -= 9;
	}
	while (exponent > 0)
	{
		big_multiply(value, 10, 0);
		exponent -= 1;
	}
}

static size_t big_bits(const big_number* value)
{
	uint32_t top;
	size_t bits;
	if (value->count == 0)
	{
		return 0;
	}
	top = value->words[value->count - 1];
	bits = (value->count - 1) * 32;
	while (top != 0)
	{
		bits += 1;
		top >>= 1;
	}
	return bits;
}

static int32_t big_compare(const big_number* a, const big_number* b)
{
	size_t i;
	if (a->count != b->count)
	{
		return a->count > b->count ? 1 : -1;
	}
	for (i = a->count; i > 0; --i)
	{
		if (a->words[i - 1] != b->words[i - 1])
		{
			return a->words[i - 1] > b->words[i - 1] ? 1 : -1;
		}
	}
	return 0;
}

static void big_shift(big_number* out, const big_number* in, uint32_t bits)
{
	size_t offset = bits / 32;
	uint32_t partial = bits % 32;
	uint64_t carry = 0;
	size_t i;
	memset(out, 0, sizeof *out);
	if (in->count == 0)
	{
		return;
	}
	for (i = 0; i < in->count; ++i)
	{
		carry |= (uint64_t)in->words[i] << partial;
		out->words[i + offset] = (uint32_t)carry;
		carry >>= 32;
	}
	out->count = in->count + offset;
	if (carry != 0)
	{
		out->words[out->count] = (uint32_t)carry;
		out->count += 1;
	}
}

static void big_subtract(big_number* a, const big_number* b)
{
	size_t i;
	uint64_t borrow = 0;
	for (i = 0; i < a->count; ++i)
	{
		uint64_t left = a->words[i];
		uint64_t right = (i < b->count ? b->words[i] : 0u) + borrow;
		a->words[i] = (uint32_t)(left - right);
		borrow = left < right ? 1u : 0u;
	}
	while (a->count != 0 && a->words[a->count - 1] == 0)
	{
		a->count -= 1;
	}
}

dd_status fg_json_double(const fg_json* value, double* out, dd_error* error)
{
	json_decimal decimal;
	big_number numerator;
	big_number denominator;
	big_number shifted;
	size_t i;
	size_t digit_index = 0;
	size_t kept = 0;
	int64_t adjusted;
	int32_t scale;
	int32_t exponent;
	int32_t quantum;
	int32_t bit;
	int32_t comparison;
	bool sticky = false;
	uint64_t mantissa = 0;
	double number;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing double output");
	}
	s = decimal_parts(value, &decimal, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (decimal.first == SIZE_MAX)
	{
		*out = decimal.negative ? -0.0 : 0.0;
		return DD_OK;
	}
	adjusted = (int64_t)decimal.whole + decimal.exponent - (int64_t)decimal.first - 1;
	if (adjusted < -324 || adjusted > 308)
	{
		return fg_fail(error, DD_LIMIT, "JSON number outside double range");
	}
	memset(&numerator, 0, sizeof numerator);
	memset(&denominator, 0, sizeof denominator);
	denominator.words[0] = 1;
	denominator.count = 1;
	for (i = decimal.start; i < decimal.end; ++i)
	{
		char c = fg_at(decimal.text, i);
		if (c == '.')
		{
			continue;
		}
		digit_index += 1;
		if (digit_index - 1 < decimal.first)
		{
			continue;
		}
		if (kept < 1100)
		{
			big_multiply(&numerator, 10, (uint32_t)(c - '0'));
			kept += 1;
		}
		else if (c != '0')
		{
			sticky = true;
		}
	}
	scale = (int32_t)adjusted + 1 - (int32_t)kept;
	if (scale >= 0)
	{
		big_power10(&numerator, (uint32_t)scale);
	}
	else
	{
		big_power10(&denominator, (uint32_t)-scale);
	}
	exponent = (int32_t)big_bits(&numerator) - (int32_t)big_bits(&denominator);
	if (exponent >= 0)
	{
		big_shift(&shifted, &denominator, (uint32_t)exponent);
		if (big_compare(&numerator, &shifted) < 0)
		{
			exponent -= 1;
		}
	}
	else
	{
		big_shift(&shifted, &numerator, (uint32_t)-exponent);
		if (big_compare(&shifted, &denominator) < 0)
		{
			exponent -= 1;
		}
	}
	quantum = exponent - 52;
	if (quantum < -1074)
	{
		quantum = -1074;
	}
	if (quantum < 0)
	{
		big_shift(&shifted, &numerator, (uint32_t)-quantum);
		numerator = shifted;
	}
	else
	{
		big_shift(&shifted, &denominator, (uint32_t)quantum);
		denominator = shifted;
	}
	for (bit = (int32_t)big_bits(&numerator) - (int32_t)big_bits(&denominator); bit >= 0; --bit)
	{
		big_shift(&shifted, &denominator, (uint32_t)bit);
		if (big_compare(&numerator, &shifted) >= 0)
		{
			big_subtract(&numerator, &shifted);
			mantissa |= UINT64_C(1) << bit;
		}
	}
	big_shift(&shifted, &numerator, 1);
	comparison = big_compare(&shifted, &denominator);
	if (comparison > 0 || (comparison == 0 && (sticky || (mantissa & 1u) != 0)))
	{
		mantissa += 1;
	}
	if (mantissa == 0)
	{
		return fg_fail(error, DD_LIMIT, "JSON number underflows double");
	}
	number = ldexp((double)mantissa, quantum);
	if (!isfinite(number))
	{
		return fg_fail(error, DD_LIMIT, "JSON number overflows double");
	}
	*out = decimal.negative ? -number : number;
	return DD_OK;
}

/* ---- Building ----------------------------------------------------------------------------------------------- */

/* A number value over text, on the stack, for the conversions that need no tree. */
static dd_status number_value(dd_string text, fg_json* value, dd_error* error)
{
	size_t position = 0;
	dd_status s;
	if (text.p == NULL && text.len != 0)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid number input");
	}
	s = number_end(text, &position, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (position != text.len)
	{
		return data_error(error, DD_MALFORMED, "Trailing JSON number data", position);
	}
	memset(value, 0, sizeof *value);
	value->kind = FG_JSON_NUMBER;
	value->text = text;
	value->height = 1;
	return DD_OK;
}

dd_status fg_number_u64(dd_string text, uint64_t* out, dd_error* error)
{
	fg_json value;
	dd_status s = number_value(text, &value, error);
	return s == DD_OK ? fg_json_u64(&value, out, error) : s;
}

dd_status fg_number_double(dd_string text, double* out, dd_error* error)
{
	fg_json value;
	dd_status s = number_value(text, &value, error);
	return s == DD_OK ? fg_json_double(&value, out, error) : s;
}

dd_status fg_json_new(fg_json_kind kind, dd_arena* arena, fg_json** out, dd_error* error)
{
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing JSON output");
	}
	if (kind != FG_JSON_NULL && kind != FG_JSON_BOOL && kind != FG_JSON_ARRAY && kind != FG_JSON_OBJECT)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Use typed constructor for JSON string/number");
	}
	return json_allocate(arena, kind, out, error);
}

dd_status fg_json_new_string(dd_string text, dd_arena* arena, fg_json** out, dd_error* error)
{
	fg_json* value = NULL;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing JSON output");
	}
	s = utf8_validate(text, true, error);
	if (s == DD_OK)
	{
		s = json_allocate(arena, FG_JSON_STRING, &value, error);
	}
	if (s == DD_OK)
	{
		value->text = fg_copy(arena, text, &s);
		if (s != DD_OK)
		{
			return fg_fail(error, s, "Cannot allocate JSON string");
		}
		*out = value;
	}
	return s;
}

dd_status fg_json_new_number(dd_string text, dd_arena* arena, fg_json** out, dd_error* error)
{
	size_t position = 0;
	fg_json* value = NULL;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing JSON output");
	}
	if (text.p == NULL && text.len != 0)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid number input");
	}
	s = number_end(text, &position, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (position != text.len)
	{
		return data_error(error, DD_MALFORMED, "Trailing JSON number data", position);
	}
	s = json_allocate(arena, FG_JSON_NUMBER, &value, error);
	if (s == DD_OK)
	{
		value->text = fg_copy(arena, text, &s);
		if (s != DD_OK)
		{
			return fg_fail(error, s, "Cannot allocate JSON number");
		}
		*out = value;
	}
	return s;
}

static dd_status json_new_integer(uint64_t magnitude, bool negative, dd_arena* arena, fg_json** out, dd_error* error)
{
	uint8_t text[21];
	size_t position = sizeof text;
	do
	{
		position -= 1;
		text[position] = (uint8_t)('0' + magnitude % 10);
		magnitude /= 10;
	} while (magnitude != 0);
	if (negative)
	{
		position -= 1;
		text[position] = '-';
	}
	return fg_json_new_number(dd_string_make(text + position, sizeof text - position), arena, out, error);
}

dd_status fg_json_new_i64(int64_t value, dd_arena* arena, fg_json** out, dd_error* error)
{
	uint64_t magnitude = value < 0 ? (uint64_t)(-(value + 1)) + 1u : (uint64_t)value;
	return json_new_integer(magnitude, value < 0, arena, out, error);
}

dd_status fg_json_new_u64(uint64_t value, dd_arena* arena, fg_json** out, dd_error* error)
{
	return json_new_integer(value, false, arena, out, error);
}

dd_status fg_json_new_bool(bool value, dd_arena* arena, fg_json** out, dd_error* error)
{
	dd_status s = fg_json_new(FG_JSON_BOOL, arena, out, error);
	if (s == DD_OK)
	{
		(*out)->boolean = value;
	}
	return s;
}

static dd_status json_can_attach(const fg_json* target, const fg_json* value, dd_error* error)
{
	const fg_json* ancestor;
	size_t levels = 0;
	if (target == NULL || value == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing JSON container or child");
	}
	if (target->arena != value->arena)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "JSON container and child must use the same arena");
	}
	if (value->parent != NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "JSON child already belongs to a container");
	}
	for (ancestor = target; ancestor != NULL; ancestor = ancestor->parent)
	{
		if (ancestor == value)
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "JSON ownership cycle");
		}
		levels += 1;
	}
	if (levels + value->height > FG_JSON_MAX_DEPTH)
	{
		return fg_fail(error, DD_LIMIT, "JSON nesting limit exceeded");
	}
	return DD_OK;
}

/* Recomputes the heights from value up, after a child was replaced by a shorter one. */
static void json_update_height(fg_json* value)
{
	for (; value != NULL; value = value->parent)
	{
		size_t i;
		size_t height = 1;
		for (i = 0; i < value->count; ++i)
		{
			size_t child_height = value->entries[i].value->height + 1;
			if (child_height > height)
			{
				height = child_height;
			}
		}
		if (height == value->height)
		{
			break;
		}
		value->height = height;
	}
}

static void json_raise_height(fg_json* container, size_t child_height)
{
	for (; container != NULL && container->height < child_height + 1; container = container->parent)
	{
		child_height += 1;
		container->height = child_height;
	}
}

dd_status fg_json_set(fg_json* object, dd_string key, fg_json* value, dd_error* error)
{
	size_t index;
	size_t old_height = 0;
	bool found;
	dd_status s;
	if (object == NULL || object->kind != FG_JSON_OBJECT)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Expected JSON object");
	}
	s = json_can_attach(object, value, error);
	if (s == DD_OK)
	{
		s = utf8_validate(key, true, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	index = json_find(object, key, &found);
	if (found)
	{
		fg_json* old = object->entries[index].value;
		old_height = old->height;
		old->parent = NULL;
		object->entries[index].value = value;
	}
	else
	{
		dd_string copy = fg_copy(object->arena, key, &s);
		if (s != DD_OK)
		{
			return fg_fail(error, s, "Cannot allocate JSON key");
		}
		s = json_slot(object, error);
		if (s != DD_OK)
		{
			return s;
		}
		memmove(object->entries + index + 1, object->entries + index, (object->count - index) * sizeof(json_entry));
		object->entries[index].key = copy;
		object->entries[index].value = value;
		object->count += 1;
	}
	value->parent = object;
	if (old_height > value->height)
	{
		json_update_height(object);
	}
	else
	{
		json_raise_height(object, value->height);
	}
	return DD_OK;
}

dd_status fg_json_append(fg_json* array, fg_json* value, dd_error* error)
{
	dd_status s;
	if (array == NULL || array->kind != FG_JSON_ARRAY)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Expected JSON array");
	}
	s = json_can_attach(array, value, error);
	if (s == DD_OK)
	{
		s = json_slot(array, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	array->entries[array->count].key = dd_string_make(NULL, 0);
	array->entries[array->count].value = value;
	array->count += 1;
	value->parent = array;
	json_raise_height(array, value->height);
	return DD_OK;
}

/* ---- Writing ------------------------------------------------------------------------------------------------ */

static dd_status write_string(dd_string text, dd_memory_file* out, dd_error* error)
{
	static const char hex[] = "0123456789abcdef";
	size_t i;
	size_t start = 0;
	dd_status s = fg_put_byte(out, '"', error);
	for (i = 0; i < text.len && s == DD_OK; ++i)
	{
		uint8_t c = text.p[i];
		uint8_t escape[6];
		size_t count;
		if (c >= 0x20 && c != '"' && c != '\\')
		{
			continue;
		}
		s = fg_put_string(out, fg_slice(text, start, i), error);
		escape[0] = '\\';
		if (c == '"' || c == '\\')
		{
			escape[1] = c;
			count = 2;
		}
		else
		{
			escape[1] = 'u';
			escape[2] = '0';
			escape[3] = '0';
			escape[4] = (uint8_t)hex[c >> 4];
			escape[5] = (uint8_t)hex[c & 15u];
			count = 6;
		}
		if (s == DD_OK)
		{
			s = fg_put(out, dd_view_u8_make(escape, count), error);
		}
		start = i + 1;
	}
	if (s == DD_OK && start < text.len)
	{
		s = fg_put_string(out, fg_slice(text, start, text.len), error);
	}
	if (s == DD_OK)
	{
		s = fg_put_byte(out, '"', error);
	}
	return s;
}

static dd_status write_scalar(const fg_json* value, dd_memory_file* out, dd_error* error)
{
	switch (value->kind)
	{
	case FG_JSON_NULL: return fg_put_cstr(out, "null", error);
	case FG_JSON_BOOL: return fg_put_cstr(out, value->boolean ? "true" : "false", error);
	case FG_JSON_NUMBER: return fg_put_string(out, value->text, error);
	case FG_JSON_STRING: return write_string(value->text, out, error);
	case FG_JSON_ARRAY: return fg_put_cstr(out, "[]", error);
	case FG_JSON_OBJECT: return fg_put_cstr(out, "{}", error);
	}
	return fg_fail(error, DD_INVALID_ARGUMENT, "Unknown JSON value type");
}

typedef struct write_frame
{
	const fg_json* container;
	size_t next; /* the entry to write next */
} write_frame;

dd_status fg_json_write(const fg_json* value, dd_memory_file* out, dd_error* error)
{
	write_frame stack[FG_JSON_MAX_DEPTH];
	size_t depth = 0;
	size_t start;
	dd_status s = DD_OK;
	if (value == NULL || out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing JSON value or output");
	}
	start = out->len;
	if ((value->kind != FG_JSON_ARRAY && value->kind != FG_JSON_OBJECT) || value->count == 0)
	{
		s = write_scalar(value, out, error);
	}
	else
	{
		s = fg_put_byte(out, value->kind == FG_JSON_ARRAY ? '[' : '{', error);
		stack[0].container = value;
		stack[0].next = 0;
		depth = 1;
	}
	while (s == DD_OK && depth > 0)
	{
		write_frame* top = &stack[depth - 1];
		const fg_json* child;
		if (top->next == top->container->count)
		{
			s = fg_put_byte(out, top->container->kind == FG_JSON_ARRAY ? ']' : '}', error);
			depth -= 1;
			continue;
		}
		if (top->next != 0)
		{
			s = fg_put_byte(out, ',', error);
		}
		if (s == DD_OK && top->container->kind == FG_JSON_OBJECT)
		{
			s = write_string(top->container->entries[top->next].key, out, error);
			if (s == DD_OK)
			{
				s = fg_put_byte(out, ':', error);
			}
		}
		child = top->container->entries[top->next].value;
		top->next += 1;
		if (s != DD_OK)
		{
			break;
		}
		if ((child->kind == FG_JSON_ARRAY || child->kind == FG_JSON_OBJECT) && child->count != 0)
		{
			if (depth == FG_JSON_MAX_DEPTH)
			{
				s = fg_fail(error, DD_LIMIT, "JSON nesting limit exceeded");
				break;
			}
			s = fg_put_byte(out, child->kind == FG_JSON_ARRAY ? '[' : '{', error);
			stack[depth].container = child;
			stack[depth].next = 0;
			depth += 1;
		}
		else
		{
			s = write_scalar(child, out, error);
		}
	}
	if (s != DD_OK)
	{
		out->len = start;
	}
	return s;
}

/* ---- CSV ---------------------------------------------------------------------------------------------------- */

/* A record's fields, growing in the scratch arena. */
typedef struct csv_row
{
	dd_string* p;
	size_t len;
	size_t cap;
} csv_row;

static dd_status row_push(csv_row* row, dd_arena* scratch, dd_string field, dd_error* error)
{
	if (row->len == row->cap)
	{
		size_t cap = row->cap != 0 ? row->cap * 2 : 16;
		size_t old_bytes;
		size_t new_bytes;
		dd_string* p;
		if (cap < row->cap || !dd_mul_size(row->cap, sizeof(dd_string), &old_bytes) ||
		    !dd_mul_size(cap, sizeof(dd_string), &new_bytes))
		{
			return fg_fail(error, DD_LIMIT, "Too many CSV fields");
		}
		p = (dd_string*)dd_arena_grow(scratch, row->p, old_bytes, new_bytes, 8);
		if (p == NULL)
		{
			return fg_fail(error, fg_arena_refusal(scratch), "Cannot allocate CSV fields");
		}
		row->p = p;
		row->cap = cap;
	}
	row->p[row->len] = field;
	row->len += 1;
	return DD_OK;
}

/* A quoted field from its opening quote; a doubled quote decodes in scratch, otherwise the field is a view of text. */
static dd_status csv_quoted(dd_string text, size_t* position, dd_arena* scratch, dd_string* out, dd_error* error)
{
	size_t start = *position;
	size_t p = start + 1;
	size_t len = 0;
	bool doubled = false;
	bool closed = false;
	uint8_t* bytes = NULL;
	while (p < text.len)
	{
		if (fg_at(text, p) == '"')
		{
			if (p + 1 < text.len && fg_at(text, p + 1) == '"')
			{
				doubled = true;
				p += 2;
				len += 1;
				continue;
			}
			closed = true;
			break;
		}
		p += 1;
		len += 1;
	}
	if (!closed)
	{
		return data_error(error, DD_MALFORMED, "Unterminated quoted CSV field", start);
	}
	if (p + 1 < text.len && fg_at(text, p + 1) != ',' && fg_at(text, p + 1) != '\r' && fg_at(text, p + 1) != '\n')
	{
		return data_error(error, DD_MALFORMED, "Unexpected data after closing CSV quote", p + 1);
	}
	if (!doubled)
	{
		*out = fg_slice(text, start + 1, p);
	}
	else
	{
		size_t i;
		size_t n = 0;
		bytes = (uint8_t*)dd_arena_alloc_uninit(scratch, len + 1, 1);
		if (bytes == NULL)
		{
			return fg_fail(error, fg_arena_refusal(scratch), "Cannot allocate CSV field");
		}
		for (i = start + 1; i < p; ++i)
		{
			bytes[n] = text.p[i];
			n += 1;
			if (fg_at(text, i) == '"')
			{
				i += 1;
			}
		}
		bytes[n] = 0;
		*out = dd_string_make(bytes, n);
	}
	*position = p + 1;
	return DD_OK;
}

dd_status fg_csv_parse(dd_string text, dd_arena* scratch, fg_csv_callback callback, void* user, dd_error* error)
{
	dd_arena_mark mark;
	size_t position;
	size_t row_index = 0;
	dd_status s;
	if (callback == NULL || scratch == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing CSV callback or scratch arena");
	}
	s = utf8_validate(text, false, error);
	if (s != DD_OK)
	{
		return s;
	}
	mark = dd_arena_save(scratch);
	position = skip_bom(text);
	while (position < text.len && s == DD_OK)
	{
		csv_row row;
		if (fg_at(text, position) == '\r' || fg_at(text, position) == '\n')
		{
			s = record_end(text, &position, error);
			continue;
		}
		memset(&row, 0, sizeof row);
		for (;;)
		{
			dd_string field = dd_string_make(NULL, 0);
			if (position < text.len && fg_at(text, position) == '"')
			{
				s = csv_quoted(text, &position, scratch, &field, error);
			}
			else
			{
				size_t start = position;
				while (position < text.len && fg_at(text, position) != ',' && fg_at(text, position) != '\r' &&
				       fg_at(text, position) != '\n')
				{
					if (fg_at(text, position) == '"')
					{
						s = data_error(error, DD_MALFORMED, "Quote inside unquoted CSV field", position);
						break;
					}
					position += 1;
				}
				field = fg_slice(text, start, position);
			}
			if (s == DD_OK)
			{
				s = row_push(&row, scratch, field, error);
			}
			if (s != DD_OK || position == text.len || fg_at(text, position) != ',')
			{
				break;
			}
			position += 1;
		}
		if (s == DD_OK && position < text.len)
		{
			s = record_end(text, &position, error);
		}
		if (s == DD_OK)
		{
			dd_view_string fields;
			fields.p = row.p;
			fields.len = row.len;
			s = callback(user, fields, row_index, error);
			row_index += 1;
		}
		dd_arena_restore(scratch, mark);
	}
	dd_arena_restore(scratch, mark);
	return s;
}

static void name_sift(dd_string* e, size_t root, size_t end)
{
	for (;;)
	{
		size_t child = 2 * root + 1;
		size_t best = root;
		dd_string t;
		if (child < end && compare(e[best], e[child]) < 0)
		{
			best = child;
		}
		if (child + 1 < end && compare(e[best], e[child + 1]) < 0)
		{
			best = child + 1;
		}
		if (best == root)
		{
			return;
		}
		t = e[root];
		e[root] = e[best];
		e[best] = t;
		root = best;
	}
}

/* Whether any two names are equal: heapsorted, then neighbours compared, so a wide header stays O(n log n). */
static bool names_repeat(dd_string* e, size_t n)
{
	size_t i;
	for (i = n / 2; i > 0; --i)
	{
		name_sift(e, i - 1, n);
	}
	for (i = n; i > 1; --i)
	{
		dd_string t = e[0];
		e[0] = e[i - 1];
		e[i - 1] = t;
		name_sift(e, 0, i - 1);
	}
	for (i = 1; i < n; ++i)
	{
		if (compare(e[i - 1], e[i]) == 0)
		{
			return true;
		}
	}
	return false;
}

dd_status fg_csv_header_copy(dd_view_string fields, dd_arena* arena, dd_view_string* out, dd_error* error)
{
	dd_string* copy;
	dd_string* sorted;
	dd_arena_mark mark;
	dd_arena_mark copied;
	size_t i;
	bool repeated;
	dd_status s = DD_OK;
	if (out == NULL || arena == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing CSV header output");
	}
	if (fields.p == NULL || fields.len == 0)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Empty CSV header");
	}
	for (i = 0; i < fields.len; ++i)
	{
		s = utf8_validate(fields.p[i], false, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	mark = dd_arena_save(arena);
	copy = (dd_string*)dd_arena_array(arena, fields.len, sizeof(dd_string), 8);
	if (copy == NULL)
	{
		return fg_fail(error, fg_arena_refusal(arena), "Cannot allocate CSV columns");
	}
	for (i = 0; i < fields.len && s == DD_OK; ++i)
	{
		copy[i] = fg_copy(arena, fields.p[i], &s);
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return fg_fail(error, s, "Cannot allocate CSV columns");
	}
	/* The names are sorted in a second array above the copy, released once checked. */
	copied = dd_arena_save(arena);
	sorted = (dd_string*)dd_arena_array(arena, fields.len, sizeof(dd_string), 8);
	if (sorted == NULL)
	{
		s = fg_arena_refusal(arena);
		dd_arena_restore(arena, mark);
		return fg_fail(error, s, "Cannot allocate CSV columns");
	}
	memcpy(sorted, copy, fields.len * sizeof(dd_string));
	repeated = names_repeat(sorted, fields.len);
	dd_arena_restore(arena, copied);
	if (repeated)
	{
		dd_arena_restore(arena, mark);
		return fg_fail(error, DD_MALFORMED, "Duplicate CSV column name");
	}
	out->p = copy;
	out->len = fields.len;
	return DD_OK;
}

dd_status fg_csv_column(dd_view_string header, dd_string name, size_t* out, dd_error* error)
{
	size_t i;
	if (out == NULL || (header.p == NULL && header.len != 0) || (name.p == NULL && name.len != 0))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid CSV column lookup");
	}
	for (i = 0; i < header.len; ++i)
	{
		if (compare(header.p[i], name) == 0)
		{
			*out = i;
			return DD_OK;
		}
	}
	return fg_fail(error, DD_NOT_FOUND, "CSV column not found");
}

dd_status fg_csv_field(dd_view_string fields, size_t column, dd_string* out, dd_error* error)
{
	if (out == NULL || (fields.p == NULL && fields.len != 0))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid CSV field lookup");
	}
	if (column >= fields.len)
	{
		return fg_fail(error, DD_NOT_FOUND, "CSV row has no such column");
	}
	*out = fields.p[column];
	return DD_OK;
}

/* ---- .env files --------------------------------------------------------------------------------------------- */

static bool env_key_first(char c)
{
	return c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* An assignment, and its line, which breaks ties between assignments of one key: the last wins. */
typedef struct env_draft
{
	fg_env_entry entry;
	size_t line;
} env_draft;

static bool env_before(const env_draft* a, const env_draft* b)
{
	int32_t c = compare(a->entry.key, b->entry.key);
	return c != 0 ? c < 0 : a->line < b->line;
}

static void env_sift(env_draft* e, size_t root, size_t end)
{
	for (;;)
	{
		size_t child = 2 * root + 1;
		size_t best = root;
		env_draft t;
		if (child < end && env_before(&e[best], &e[child]))
		{
			best = child;
		}
		if (child + 1 < end && env_before(&e[best], &e[child + 1]))
		{
			best = child + 1;
		}
		if (best == root)
		{
			return;
		}
		t = e[root];
		e[root] = e[best];
		e[best] = t;
		root = best;
	}
}

static void env_sort(env_draft* e, size_t n)
{
	size_t i;
	for (i = n / 2; i > 0; --i)
	{
		env_sift(e, i - 1, n);
	}
	for (i = n; i > 1; --i)
	{
		env_draft t = e[0];
		e[0] = e[i - 1];
		e[i - 1] = t;
		env_sift(e, 0, i - 1);
	}
}

/* One line's assignment into *key and *value, views of text; *empty for a blank or comment line. */
static dd_status env_line(dd_string text, size_t start, size_t end, dd_string* key, dd_string* value, bool* empty,
                          dd_error* error)
{
	size_t key_end;
	size_t value_start;
	size_t value_end;
	size_t i;
	while (start < end && is_horizontal(fg_at(text, start)))
	{
		start += 1;
	}
	while (end > start && is_horizontal(fg_at(text, end - 1)))
	{
		end -= 1;
	}
	*empty = start == end || fg_at(text, start) == '#';
	if (*empty)
	{
		return DD_OK;
	}
	if (!env_key_first(fg_at(text, start)))
	{
		return data_error(error, DD_MALFORMED, "Invalid environment key", start);
	}
	key_end = start + 1;
	while (key_end < end && (env_key_first(fg_at(text, key_end)) || is_digit(fg_at(text, key_end))))
	{
		key_end += 1;
	}
	i = key_end;
	while (i < end && is_horizontal(fg_at(text, i)))
	{
		i += 1;
	}
	if (i == end || fg_at(text, i) != '=')
	{
		return data_error(error, DD_MALFORMED, "Expected '=' after environment key", i);
	}
	i += 1;
	while (i < end && is_horizontal(fg_at(text, i)))
	{
		i += 1;
	}
	value_start = i;
	value_end = end;
	if (i < end && (fg_at(text, i) == '"' || fg_at(text, i) == '\''))
	{
		char quote = fg_at(text, i);
		i += 1;
		value_start = i;
		while (i < end && fg_at(text, i) != quote)
		{
			i += 1;
		}
		if (i == end)
		{
			return data_error(error, DD_MALFORMED, "Unterminated quoted environment value", value_start - 1);
		}
		value_end = i;
		i += 1;
		while (i < end && is_horizontal(fg_at(text, i)))
		{
			i += 1;
		}
		if (i < end && fg_at(text, i) != '#')
		{
			return data_error(error, DD_MALFORMED, "Unexpected data after environment quote", i);
		}
	}
	else
	{
		for (; i < end; ++i)
		{
			if (fg_at(text, i) == '"' || fg_at(text, i) == '\'')
			{
				return data_error(error, DD_MALFORMED, "Quote inside unquoted environment value", i);
			}
		}
	}
	for (i = value_start; i < value_end; ++i)
	{
		if (text.p[i] < 0x20 && fg_at(text, i) != '\t')
		{
			return data_error(error, DD_MALFORMED, "Control character in environment value", i);
		}
	}
	*key = fg_slice(text, start, key_end);
	*value = fg_slice(text, value_start, value_end);
	return DD_OK;
}

dd_status fg_env_parse(dd_string text, dd_arena* arena, fg_env* out, dd_error* error)
{
	env_draft* drafts = NULL;
	fg_env_entry* entries;
	size_t count = 0;
	size_t cap = 0;
	size_t kept = 0;
	size_t position;
	size_t line = 0;
	size_t i;
	dd_arena_mark mark;
	dd_status s;
	if (out == NULL || arena == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing environment output or arena");
	}
	s = utf8_validate(text, false, error);
	if (s != DD_OK)
	{
		return s;
	}
	mark = dd_arena_save(arena);
	position = skip_bom(text);
	while (position < text.len && s == DD_OK)
	{
		size_t start = position;
		size_t end;
		dd_string key;
		dd_string value;
		bool empty = true;
		while (position < text.len && fg_at(text, position) != '\r' && fg_at(text, position) != '\n')
		{
			position += 1;
		}
		end = position;
		if (position < text.len)
		{
			s = record_end(text, &position, error);
			if (s != DD_OK)
			{
				break;
			}
		}
		s = env_line(text, start, end, &key, &value, &empty, error);
		if (s != DD_OK)
		{
			break;
		}
		if (empty)
		{
			continue;
		}
		if (count == cap)
		{
			size_t next = cap != 0 ? cap * 2 : 16;
			env_draft* p = (env_draft*)dd_arena_grow(arena, drafts, cap * sizeof(env_draft), next * sizeof(env_draft),
			                                         8);
			if (p == NULL)
			{
				s = fg_fail(error, fg_arena_refusal(arena), "Cannot allocate environment table");
				break;
			}
			drafts = p;
			cap = next;
		}
		drafts[count].entry.key = key;
		drafts[count].entry.value = value;
		drafts[count].line = line;
		count += 1;
		line += 1;
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return s;
	}
	env_sort(drafts, count);
	entries = count != 0 ? (fg_env_entry*)dd_arena_array(arena, count, sizeof(fg_env_entry), 8) : NULL;
	if (count != 0 && entries == NULL)
	{
		dd_arena_restore(arena, mark);
		return fg_fail(error, fg_arena_refusal(arena), "Cannot allocate environment table");
	}
	/* Sorted by key, then by line: the last of a run of one key is its last assignment. */
	for (i = 0; i < count && s == DD_OK; ++i)
	{
		if (i + 1 < count && compare(drafts[i].entry.key, drafts[i + 1].entry.key) == 0)
		{
			continue;
		}
		entries[kept].key = fg_copy(arena, drafts[i].entry.key, &s);
		entries[kept].value = fg_copy(arena, drafts[i].entry.value, &s);
		kept += 1;
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return fg_fail(error, s, "Cannot allocate environment table");
	}
	out->p = entries;
	out->len = kept;
	return DD_OK;
}

dd_status fg_env_get(const fg_env* env, dd_string key, dd_string* out, dd_error* error)
{
	size_t lo = 0;
	size_t hi;
	if (env == NULL || out == NULL || (key.p == NULL && key.len != 0) || (env->p == NULL && env->len != 0))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid environment lookup");
	}
	hi = env->len;
	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2;
		int32_t c = compare(env->p[mid].key, key);
		if (c == 0)
		{
			*out = env->p[mid].value;
			return DD_OK;
		}
		if (c < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return fg_fail(error, DD_NOT_FOUND, "Environment key not found");
}
