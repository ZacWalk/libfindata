/* fg_source_utils.c - helpers for sources an application writes over the client.
   SPDX-License-Identifier: MIT */

#include "fg_source_utils.h"

#include "fg_base.h"
#include "fg_sec_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>

const fg_json* fg_s_get(const fg_json* object, const char* key)
{
	return fg_json_get(object, dd_string_cstr(key));
}

bool fg_s_valid(dd_string text, bool required)
{
	size_t i;
	if ((text.p == NULL && text.len != 0) || (required && text.len == 0))
	{
		return false;
	}
	for (i = 0; i < text.len; ++i)
	{
		if (text.p[i] < 32 || text.p[i] == 127)
		{
			return false;
		}
	}
	return true;
}

bool fg_s_equal(dd_string text, const char* literal)
{
	return dd_string_eq(text, dd_string_cstr(literal));
}

static uint8_t ascii_lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

bool fg_s_iequal(dd_string a, dd_string b)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		if (ascii_lower(a.p[i]) != ascii_lower(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

static bool trim_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

dd_string fg_s_trim(dd_string text)
{
	size_t begin = 0;
	size_t end = text.len;
	while (begin < end && trim_space(text.p[begin]))
	{
		begin += 1;
	}
	while (end > begin && trim_space(text.p[end - 1]))
	{
		end -= 1;
	}
	return fg_slice(text, begin, end);
}

dd_status fg_s_date(dd_string text, int64_t* out, dd_error* error)
{
	if (fg_sec_date(text, out, NULL) != DD_OK)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid source calendar date");
	}
	return DD_OK;
}

/* Two decimal digits at text[i]; -1 when they are not. */
static int32_t two_digits(dd_string text, size_t i)
{
	char a = fg_at(text, i);
	char b = fg_at(text, i + 1);
	if (a < '0' || a > '9' || b < '0' || b > '9')
	{
		return -1;
	}
	return (a - '0') * 10 + (b - '0');
}

dd_status fg_s_timestamp(dd_string text, int64_t* out, uint32_t* nanoseconds, dd_error* error)
{
	int32_t h = 0;
	int32_t m = 0;
	int32_t sec = 0;
	int32_t oh = 0;
	int32_t om = 0;
	int32_t sign = 0;
	int64_t day = 0;
	uint32_t nano = 0;
	size_t i = 19;
	size_t n = 0;
	bool valid;
	if (out == NULL || nanoseconds == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing timestamp output");
	}
	valid = text.p != NULL && text.len >= 20 && fg_at(text, 10) == 'T' && fg_at(text, 13) == ':' &&
	        fg_at(text, 16) == ':' && fg_s_date(fg_slice(text, 0, 10), &day, NULL) == DD_OK;
	if (valid)
	{
		h = two_digits(text, 11);
		m = two_digits(text, 14);
		sec = two_digits(text, 17);
		valid = h >= 0 && h <= 23 && m >= 0 && m <= 59 && sec >= 0 && sec <= 59;
	}
	if (valid && fg_at(text, i) == '.')
	{
		i += 1;
		while (valid && i < text.len && fg_at(text, i) >= '0' && fg_at(text, i) <= '9')
		{
			n += 1;
			valid = n <= 9;
			nano = nano * 10 + (uint32_t)(fg_at(text, i) - '0');
			i += 1;
		}
		valid = valid && n != 0;
		while (valid && n < 9)
		{
			nano *= 10;
			n += 1;
		}
	}
	if (valid)
	{
		if (i < text.len && fg_at(text, i) == 'Z')
		{
			i += 1;
		}
		else if (i + 6 == text.len && (fg_at(text, i) == '+' || fg_at(text, i) == '-') && fg_at(text, i + 3) == ':')
		{
			sign = fg_at(text, i) == '+' ? 1 : -1;
			oh = two_digits(text, i + 1);
			om = two_digits(text, i + 4);
			valid = oh >= 0 && oh <= 23 && om >= 0 && om <= 59;
			i += 6;
		}
		else
		{
			valid = false;
		}
	}
	if (!valid || i != text.len)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid source RFC3339 timestamp");
	}
	*out = day + h * 3600 + m * 60 + sec - (int64_t)sign * (oh * 3600 + om * 60);
	*nanoseconds = nano;
	return DD_OK;
}

dd_status fg_s_format_time(int64_t time, dd_slice_u8 out, bool date_only, dd_error* error)
{
	static const char pattern[] = "0000-00-00T00:00:00Z";
	int64_t z;
	int64_t era;
	int64_t doe;
	int64_t yoe;
	int64_t y;
	int64_t doy;
	int64_t mp;
	int64_t d;
	int64_t m;
	int64_t sec;
	uint8_t* o = out.p;
	if (out.p == NULL || out.len < FG_S_TIME_TEXT)
	{
		return fg_fail(error, DD_TOO_SMALL, "A time's text needs FG_S_TIME_TEXT bytes");
	}
	if (time < INT64_C(-62135596800) || time > INT64_C(253402300799))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Timestamp outside years 0001..9999");
	}
	sec = time % 86400;
	z = time / 86400;
	if (sec < 0)
	{
		sec += 86400;
		z -= 1;
	}
	z += 719468;
	era = z / 146097;
	doe = z - era * 146097;
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	y = yoe + era * 400;
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	mp = (5 * doy + 2) / 153;
	d = doy - (153 * mp + 2) / 5 + 1;
	m = mp + (mp < 10 ? 3 : -9);
	y += m <= 2 ? 1 : 0;
	memcpy(o, pattern, sizeof pattern);
	o[0] = (uint8_t)('0' + y / 1000);
	o[1] = (uint8_t)('0' + y / 100 % 10);
	o[2] = (uint8_t)('0' + y / 10 % 10);
	o[3] = (uint8_t)('0' + y % 10);
	o[5] = (uint8_t)('0' + m / 10);
	o[6] = (uint8_t)('0' + m % 10);
	o[8] = (uint8_t)('0' + d / 10);
	o[9] = (uint8_t)('0' + d % 10);
	o[11] = (uint8_t)('0' + sec / 3600 / 10);
	o[12] = (uint8_t)('0' + sec / 3600 % 10);
	o[14] = (uint8_t)('0' + sec / 60 % 60 / 10);
	o[15] = (uint8_t)('0' + sec / 60 % 10);
	o[17] = (uint8_t)('0' + sec % 60 / 10);
	o[18] = (uint8_t)('0' + sec % 10);
	if (date_only)
	{
		o[10] = 0;
	}
	return DD_OK;
}

dd_status fg_s_string(const fg_json* object, const char* key, bool optional, dd_string* out, dd_error* error)
{
	const fg_json* n = fg_s_get(object, key);
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing source string output");
	}
	if (optional && (n == NULL || fg_json_type(n) == FG_JSON_NULL))
	{
		*out = dd_string_make(NULL, 0);
		return DD_OK;
	}
	if (fg_json_type(n) != FG_JSON_STRING || !fg_s_valid(fg_json_string(n), !optional))
	{
		return fg_fail(error, DD_MALFORMED, "Missing or invalid source string field");
	}
	*out = fg_json_string(n);
	return DD_OK;
}

dd_status fg_s_double(const fg_json* value, double* out, dd_error* error)
{
	double number = 0.0;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing source number output");
	}
	s = fg_json_double(value, &number, NULL);
	if (s != DD_OK || !isfinite(number))
	{
		return fg_fail(error, s == DD_LIMIT ? DD_LIMIT : DD_MALFORMED, "Invalid source number");
	}
	*out = number;
	return DD_OK;
}

dd_status fg_s_decimal(dd_string text, double* out, dd_error* error)
{
	double number = 0.0;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing source decimal output");
	}
	s = fg_number_double(text, &number, NULL);
	if (s != DD_OK || !isfinite(number))
	{
		return fg_fail(error, s == DD_LIMIT ? DD_LIMIT : DD_MALFORMED, "Invalid source decimal");
	}
	*out = number;
	return DD_OK;
}

static bool is_digit(char c)
{
	return c >= '0' && c <= '9';
}

/* A grouped source number's digits into clean, without its separators; see fg_s_grouped_count for the grammar. */
static dd_status grouped_digits(dd_string text, dd_memory_file* clean, dd_error* error)
{
	size_t integer_end = 0;
	size_t group = 0;
	bool comma = false;
	dd_status s = DD_OK;
	size_t i;
	if (text.p == NULL && text.len != 0)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid source number input");
	}
	text = fg_s_trim(text);
	while (integer_end < text.len && fg_at(text, integer_end) != '.')
	{
		integer_end += 1;
	}
	if (integer_end == 0)
	{
		return fg_fail(error, DD_MALFORMED, "Missing source number");
	}
	if (integer_end > 1 && fg_at(text, 0) == '0')
	{
		return fg_fail(error, DD_MALFORMED, "Leading zero in source number");
	}
	for (i = 0; i < integer_end; ++i)
	{
		char c = fg_at(text, i);
		if (c == ',')
		{
			if (group == 0 || (comma ? group != 3 : group > 3))
			{
				return fg_fail(error, DD_MALFORMED, "Invalid digit group in source number");
			}
			comma = true;
			group = 0;
		}
		else if (is_digit(c))
		{
			group += 1;
		}
		else
		{
			return fg_fail(error, DD_MALFORMED, "Invalid source number digit");
		}
	}
	if (comma && group != 3)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid digit group in source number");
	}
	if (integer_end < text.len)
	{
		size_t fraction = 0;
		for (i = integer_end + 1; i < text.len; ++i)
		{
			if (!is_digit(fg_at(text, i)))
			{
				return fg_fail(error, DD_MALFORMED, "Invalid source decimal digit");
			}
			fraction += 1;
		}
		if (fraction == 0)
		{
			return fg_fail(error, DD_MALFORMED, "Missing source decimal digits");
		}
	}
	for (i = 0; i < text.len && s == DD_OK; ++i)
	{
		if (fg_at(text, i) != ',')
		{
			s = fg_put_byte(clean, text.p[i], error);
		}
	}
	return s;
}

dd_status fg_s_grouped_count(dd_string text, dd_arena* scratch, uint64_t* out, dd_error* error)
{
	dd_memory_file clean;
	dd_status s;
	if (out == NULL || scratch == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing grouped count output or scratch");
	}
	dd_memory_file_growable(&clean, scratch);
	s = grouped_digits(text, &clean, error);
	if (s == DD_OK && fg_number_u64(fg_text(&clean), out, NULL) != DD_OK)
	{
		s = fg_fail(error, DD_MALFORMED, "Source count is not a whole number in uint64 range");
	}
	return s;
}

dd_status fg_s_grouped_decimal(dd_string text, dd_arena* scratch, double* out, dd_error* error)
{
	dd_memory_file clean;
	dd_status s;
	if (out == NULL || scratch == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing grouped decimal output or scratch");
	}
	dd_memory_file_growable(&clean, scratch);
	s = grouped_digits(text, &clean, error);
	if (s == DD_OK)
	{
		s = fg_s_decimal(fg_text(&clean), out, error);
	}
	return s;
}

dd_status fg_s_query(dd_memory_file* url, const char* name, dd_string value, dd_error* error)
{
	size_t start;
	dd_status s;
	if (url == NULL || name == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing query output or name");
	}
	start = url->len;
	s = fg_put_byte(url, '&', error);
	if (s == DD_OK)
	{
		s = fg_put_cstr(url, name, error);
	}
	if (s == DD_OK)
	{
		s = fg_put_byte(url, '=', error);
	}
	if (s == DD_OK)
	{
		s = fg_url_encode(value, url, error);
	}
	if (s != DD_OK)
	{
		url->len = start;
	}
	return s;
}

dd_status fg_s_uquery(dd_memory_file* url, const char* name, uint64_t value, dd_error* error)
{
	char text[32];
	(void)snprintf(text, sizeof text, "%" PRIu64, value);
	return fg_s_query(url, name, dd_string_cstr(text), error);
}

dd_status fg_s_redact(dd_error* error, dd_status status, const char* text)
{
	return fg_fail(error, status, text);
}

dd_status fg_s_fetch(fg_client* client, dd_string url, fg_header_list headers, dd_arena* arena, dd_arena* scratch,
                     fg_json** out, dd_error* error)
{
	fg_response response;
	dd_arena_mark mark;
	dd_status s;
	if (out == NULL || arena == NULL || scratch == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "A source fetch needs an output and an arena");
	}
	mark = dd_arena_save(scratch);
	s = fg_get(client, url, headers, scratch, &response, error);
	if (s == DD_OK)
	{
		s = fg_json_parse(fg_text(&response.body), arena, out, error);
	}
	if (s != DD_OK)
	{
		/* s is kept and returned: only the words change. */
		(void)fg_s_redact(error, s, "Source request or JSON response failed");
	}
	if (s != DD_OK || arena != scratch)
	{
		dd_arena_restore(scratch, mark);
	}
	return s;
}

void fg_s_tokens_init(fg_s_tokens* tokens, dd_arena* arena)
{
	memset(tokens, 0, sizeof *tokens);
	tokens->arena = arena;
}

dd_status fg_s_next(const fg_json* tree, fg_s_tokens* tokens, dd_string* next, dd_error* error)
{
	dd_string token = dd_string_make(NULL, 0);
	dd_string copy;
	size_t i;
	dd_status s;
	if (tokens == NULL || next == NULL || tokens->arena == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing pagination tokens or output");
	}
	if (fg_s_get(tree, "next_page_token") == NULL)
	{
		return fg_fail(error, DD_MALFORMED, "Missing pagination token field");
	}
	s = fg_s_string(tree, "next_page_token", true, &token, error);
	if (s != DD_OK)
	{
		return s;
	}
	*next = dd_string_make(NULL, 0);
	if (token.len == 0)
	{
		return DD_OK;
	}
	for (i = 0; i < tokens->len; ++i)
	{
		if (dd_string_eq(token, tokens->p[i]))
		{
			return fg_fail(error, DD_MALFORMED, "Pagination token cycle");
		}
	}
	if (token.len > FG_S_MAX_TOKEN || tokens->len >= FG_S_MAX_TOKENS)
	{
		return fg_fail(error, DD_LIMIT, "Pagination limit exceeded");
	}
	if (tokens->len == tokens->cap)
	{
		size_t cap = tokens->cap != 0 ? tokens->cap * 2 : 16;
		dd_string* p = (dd_string*)dd_arena_grow(tokens->arena, tokens->p, tokens->cap * sizeof(dd_string),
		                                         cap * sizeof(dd_string), 8);
		if (p == NULL)
		{
			return fg_fail(error, fg_arena_refusal(tokens->arena), "Pagination allocation failed");
		}
		tokens->p = p;
		tokens->cap = cap;
	}
	s = DD_OK;
	copy = fg_copy(tokens->arena, token, &s);
	if (s != DD_OK)
	{
		return fg_fail(error, s, "Pagination allocation failed");
	}
	tokens->p[tokens->len] = copy;
	tokens->len += 1;
	*next = copy;
	return DD_OK;
}
