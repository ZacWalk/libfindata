/* data_tests.c - the formats: JSON parsing, numbers, construction and limits; RFC 4180 CSV; .env files; mutated
   inputs; the locale's independence; and the data fixtures.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

#include <float.h>
#include <locale.h>
#include <math.h>

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

static dd_string file_text(const dd_memory_file* m)
{
	return dd_string_make(m->p, m->len);
}

/* ---- JSON --------------------------------------------------------------------------------------------------- */

static void data_json_strings(dd_test* t)
{
	static const char source[] = "{\"z\":null,\"a\":[true,false,\"\\\"\\\\\\/\\b\\f\\n\\r\\t\","
								 "\"\\u0041\\u00df\\u6771\\uD83D\\uDE00\",\"a\\u0000b\"],\"\":{},\"a\\u0000b\":7}";
	static const char unicode[] = "A\xc3\x9f\xe6\x9d\xb1\xf0\x9f\x98\x80";
	static const uint8_t nul_key[] = {'a', 0, 'b'};
	const dd_string key = dd_string_make(nul_key, sizeof nul_key);
	const fg_json* array;
	const fg_json* value;
	fg_json* root = NULL;
	fg_json* again = NULL;
	dd_memory_file output;
	dd_memory_file second;
	dd_arena arena;
	dd_error error;
	dd_string string;
	bool boolean = false;
	uint8_t mutable_text[] = {'[', '"', 'x', '"', ']'};
	fg_test_arena(t, &arena);
	if (!DD_EXPECT_OK(t, fg_json_parse(text(source), &arena, &root, &error)))
	{
		dd_arena_free(&arena);
		return;
	}
	DD_EXPECT(t, fg_json_type(root) == FG_JSON_OBJECT && fg_json_size(root) == 4);
	DD_EXPECT_STR(t, "", fg_json_key(root, 0));
	DD_EXPECT_STR(t, "a", fg_json_key(root, 1));
	DD_EXPECT(t, dd_string_eq(fg_json_key(root, 2), key));
	DD_EXPECT(t, fg_json_type(fg_json_get(root, text("z"))) == FG_JSON_NULL);
	DD_EXPECT(t, fg_json_get(root, text("missing")) == NULL && fg_json_get(root, key) != NULL);
	array = fg_json_get(root, text("a"));
	DD_EXPECT_EQ_U64(t, 5, fg_json_size(array));
	DD_EXPECT_OK(t, fg_json_bool(fg_json_at(array, 0), &boolean, &error));
	DD_EXPECT(t, boolean);
	DD_EXPECT_OK(t, fg_json_bool(fg_json_at(array, 1), &boolean, &error));
	DD_EXPECT(t, !boolean);
	DD_EXPECT_STR(t, "\"\\/\b\f\n\r\t", fg_json_string(fg_json_at(array, 2)));
	DD_EXPECT_STR(t, unicode, fg_json_string(fg_json_at(array, 3)));
	value = fg_json_at(array, 4);
	string = fg_json_string(value);
	DD_EXPECT(t, dd_string_eq(string, key));
	DD_EXPECT(t, fg_json_at(array, 5) == NULL && fg_json_at(root, 0) == NULL && fg_json_get(array, text("a")) == NULL);
	DD_EXPECT(t, fg_json_key(root, 99).p == NULL && fg_json_string(root).p == NULL);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_bool(value, &boolean, &error));
	dd_memory_file_growable(&output, &arena);
	dd_memory_file_growable(&second, &arena);
	DD_EXPECT_OK(t, fg_json_write(root, &output, &error));
	DD_EXPECT(t, fg_test_contains(file_text(&output), "a\\u0000b"));
	DD_EXPECT_OK(t, fg_json_parse(file_text(&output), &arena, &again, &error));
	DD_EXPECT_OK(t, fg_json_write(again, &second, &error));
	DD_EXPECT(t, dd_string_eq(file_text(&output), file_text(&second)));
	/* The tree copies what it keeps: changing the text after does not change it. */
	DD_EXPECT_OK(t, fg_json_parse(dd_string_make(mutable_text, sizeof mutable_text), &arena, &root, &error));
	memset(mutable_text, '?', sizeof mutable_text);
	DD_EXPECT_STR(t, "x", fg_json_string(fg_json_at(root, 0)));
	dd_arena_free(&arena);
}

static void data_json_invalid(dd_test* t)
{
	static const char* const invalid[] = {"",
	                                      " ",
	                                      "+1",
	                                      "01",
	                                      "-01",
	                                      "-",
	                                      ".1",
	                                      "1.",
	                                      "1e",
	                                      "1e+",
	                                      "1e-",
	                                      "NaN",
	                                      "Infinity",
	                                      "truex",
	                                      "tru",
	                                      "False",
	                                      "nul",
	                                      "null null",
	                                      "[1,]",
	                                      "[,1]",
	                                      "[1 2]",
	                                      "{\"a\":1,}",
	                                      "{a:1}",
	                                      "{\"a\" 1}",
	                                      "{\"a\":}",
	                                      "{\"a\":1 \"b\":2}",
	                                      "[",
	                                      "{",
	                                      "\"",
	                                      "\"abc",
	                                      "\"\\",
	                                      "\"\\x\"",
	                                      "\"\\u000\"",
	                                      "\"\\u00gg\"",
	                                      "\"\\uD800\"",
	                                      "\"\\uDC00\"",
	                                      "\"\\uD800\\u0041\"",
	                                      "\"\\uD800\\uD800\"",
	                                      "\"\\uDBFF\\uE000\"",
	                                      "\"raw\nline\"",
	                                      "\"raw\tline\"",
	                                      "{\"x\":1,\"x\":2}",
	                                      "{\"x\":1,\"\\u0078\":2}",
	                                      "{\"a\\u0000b\":1,\"a\\u0000b\":2}",
	                                      "\vnull",
	                                      "null\f",
	                                      "\xef\xbb\xbf{}",
	                                      "\"\xc0\xaf\"",
	                                      "\"\xed\xa0\x80\"",
	                                      "\"\xf4\x90\x80\x80\"",
	                                      "\"\xf0\x80\x80\x80\"",
	                                      "\"\x80\"",
	                                      "\"\xc2\"",
	                                      "\"\xe2\x82\""};
	static const uint8_t embedded[] = {'"', 'x', 0, '"'};
	dd_arena arena;
	dd_error error;
	size_t i;
	fg_test_arena(t, &arena);
	for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
	{
		fg_json* value = NULL;
		memset(&error, 0, sizeof error);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_json_parse(text(invalid[i]), &arena, &value, &error));
		DD_EXPECT(t, value == NULL && error.status == DD_MALFORMED && error.text[0] != '\0');
		DD_EXPECT_EQ_U64(t, 0, arena.used);
	}
	{
		fg_json* value = NULL;
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 fg_json_parse(dd_string_make(embedded, sizeof embedded), &arena, &value, NULL));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_parse(fg_test_bad_string(5), &arena, &value, &error));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_parse(text("null"), &arena, NULL, &error));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_parse(text("null"), NULL, &value, &error));
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_json_parse(dd_string_make(NULL, 0), &arena, &value, &error));
	}
	dd_arena_free(&arena);
}

typedef struct integer_case
{
	const char* text;
	int64_t expected;
} integer_case;

typedef struct status_case
{
	const char* text;
	dd_status status;
} status_case;

typedef struct double_case
{
	const char* text;
	double expected;
} double_case;

static void data_json_numbers(dd_test* t)
{
	static const integer_case integers[] = {{"0", 0},
	                                        {"-0", 0},
	                                        {"42", 42},
	                                        {"-42", -42},
	                                        {"1700000000123456", INT64_C(1700000000123456)},
	                                        {"9007199254740993", INT64_C(9007199254740993)},
	                                        {"9223372036854775807", INT64_MAX},
	                                        {"-9223372036854775808", INT64_MIN},
	                                        {"9.223372036854775807e18", INT64_MAX},
	                                        {"-92233720368547758080e-1", INT64_MIN},
	                                        {"1.2300e2", 123},
	                                        {"100000000000000000000000000000000000000e-38", 1},
	                                        {"0.000000000000000000000000000000001e33", 1},
	                                        {"1000.000", 1000},
	                                        {"0e999999999999999999999", 0}};
	static const status_case invalid_i64[] = {{"9223372036854775808", DD_LIMIT},
	                                          {"-9223372036854775809", DD_LIMIT},
	                                          {"18446744073709551616", DD_LIMIT},
	                                          {"1.1", DD_INVALID_ARGUMENT},
	                                          {"1e-1", DD_INVALID_ARGUMENT},
	                                          {"1001e-3", DD_INVALID_ARGUMENT},
	                                          {"1e99999999999999999999999999", DD_LIMIT},
	                                          {"1e-99999999999999999999999999", DD_INVALID_ARGUMENT}};
	static const double_case doubles[] = {{"0", 0},
	                                      {"-0.0", -0.0},
	                                      {"0.1", 0.1},
	                                      {"-123.125", -123.125},
	                                      {"1.23456789e12", 1.23456789e12},
	                                      {"1e-300", 1e-300},
	                                      {"1e300", 1e300},
	                                      {"2.2250738585072014e-308", DBL_MIN},
	                                      {"1.7976931348623157e308", DBL_MAX},
	                                      {"9007199254740993", 9007199254740992.0},
	                                      {"1.00000000000000011102230246251565404236316680908203125", 1.0},
	                                      {"1.000000000000000111022302462515654042363166809082031251",
	                                       0x1.0000000000001p0}};
	fg_json* value = NULL;
	dd_arena arena;
	dd_error error;
	dd_memory_file output;
	int64_t signed_number;
	uint64_t unsigned_number;
	double number;
	size_t i;
	fg_test_arena(t, &arena);
	for (i = 0; i < sizeof integers / sizeof integers[0]; ++i)
	{
		dd_arena_mark mark = dd_arena_save(&arena);
		if (DD_EXPECT_OK(t, fg_json_parse(text(integers[i].text), &arena, &value, &error)))
		{
			signed_number = 0;
			DD_EXPECT_OK(t, fg_json_i64(value, &signed_number, &error));
			DD_EXPECT_EQ_I64(t, integers[i].expected, signed_number);
			DD_EXPECT_STR(t, integers[i].text, fg_json_number_text(value));
			dd_memory_file_growable(&output, &arena);
			DD_EXPECT_OK(t, fg_json_write(value, &output, &error));
			DD_EXPECT_STR(t, integers[i].text, file_text(&output));
		}
		dd_arena_restore(&arena, mark);
	}
	for (i = 0; i < sizeof invalid_i64 / sizeof invalid_i64[0]; ++i)
	{
		if (DD_EXPECT_OK(t, fg_json_parse(text(invalid_i64[i].text), &arena, &value, &error)))
		{
			signed_number = 17;
			DD_EXPECT_STATUS(t, invalid_i64[i].status, fg_json_i64(value, &signed_number, &error));
			DD_EXPECT(t, signed_number == 17 && error.text[0] != '\0');
		}
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("18446744073709551615"), &arena, &value, &error)))
	{
		DD_EXPECT_OK(t, fg_json_u64(value, &unsigned_number, &error));
		DD_EXPECT_EQ_U64(t, UINT64_MAX, unsigned_number);
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("-1"), &arena, &value, &error)))
	{
		DD_EXPECT_STATUS(t, DD_LIMIT, fg_json_u64(value, &unsigned_number, &error));
	}
	for (i = 0; i < sizeof doubles / sizeof doubles[0]; ++i)
	{
		if (DD_EXPECT_OK(t, fg_json_parse(text(doubles[i].text), &arena, &value, &error)))
		{
			number = 1;
			DD_EXPECT_OK(t, fg_json_double(value, &number, &error));
			DD_EXPECT(t, number == doubles[i].expected);
		}
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("-0"), &arena, &value, &error)))
	{
		DD_EXPECT_OK(t, fg_json_double(value, &number, &error));
		DD_EXPECT(t, signbit(number) != 0);
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("5e-324"), &arena, &value, &error)))
	{
		DD_EXPECT_OK(t, fg_json_double(value, &number, &error));
		DD_EXPECT(t, number > 0 && number < DBL_MIN);
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("1e309"), &arena, &value, &error)))
	{
		DD_EXPECT_STATUS(t, DD_LIMIT, fg_json_double(value, &number, &error));
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("1e-99999999"), &arena, &value, &error)))
	{
		DD_EXPECT_STATUS(t, DD_LIMIT, fg_json_double(value, &number, &error));
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("\"123\""), &arena, &value, &error)))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_i64(value, &signed_number, &error));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_double(value, &number, &error));
		DD_EXPECT(t, fg_json_number_text(value).p == NULL);
	}
	dd_arena_free(&arena);
}

static uint32_t next_random(uint32_t state)
{
	return state * UINT32_C(1664525) + UINT32_C(1013904223);
}

static void data_json_float_rounding(dd_test* t)
{
	static const char half[] = "1.00000000000000011102230246251565404236316680908203125";
	uint32_t state = 17;
	size_t iteration;
	dd_arena arena;
	dd_error error;
	char longest[1204];
	fg_json* value = NULL;
	double number = 0;
	fg_test_arena(t, &arena);
	/* The C library starts in the C locale; strtod is only the oracle here - the library never uses it. */
	for (iteration = 0; iteration < 2000; ++iteration)
	{
		dd_arena_mark mark = dd_arena_save(&arena);
		char number_text[100];
		size_t digits = iteration % 45 + 1;
		size_t length = 0;
		size_t i;
		int32_t exponent;
		double expected;
		double actual = 0;
		dd_status status;
		if ((iteration & 1u) != 0)
		{
			number_text[length] = '-';
			length += 1;
		}
		state = next_random(state);
		number_text[length] = (char)('1' + state % 9);
		number_text[length + 1] = '.';
		length += 2;
		for (i = 0; i < digits; ++i)
		{
			state = next_random(state);
			number_text[length] = (char)('0' + state % 10);
			length += 1;
		}
		exponent = (int32_t)(state % 701) - 350;
		(void)snprintf(number_text + length, sizeof number_text - length, "e%" PRId32, exponent);
		expected = strtod(number_text, NULL);
		if (DD_EXPECT_OK(t, fg_json_parse(text(number_text), &arena, &value, &error)))
		{
			status = fg_json_double(value, &actual, &error);
			if (!isfinite(expected) || expected == 0)
			{
				DD_EXPECT_STATUS(t, DD_LIMIT, status);
			}
			else
			{
				DD_EXPECT_OK(t, status);
				DD_EXPECT(t, actual == expected);
			}
		}
		dd_arena_restore(&arena, mark);
	}
	memcpy(longest, half, sizeof half - 1);
	memset(longest + sizeof half - 1, '0', sizeof longest - (sizeof half - 1) - 2);
	longest[sizeof longest - 2] = '1';
	longest[sizeof longest - 1] = '\0';
	if (DD_EXPECT_OK(t, fg_json_parse(text(longest), &arena, &value, &error)))
	{
		DD_EXPECT_OK(t, fg_json_double(value, &number, &error));
		DD_EXPECT(t, number == 0x1.0000000000001p0);
	}
	dd_arena_free(&arena);
}

static void data_json_construction(dd_test* t)
{
	static const uint8_t nul[] = {'x', 0, 'y'};
	fg_json* object = NULL;
	fg_json* array = NULL;
	fg_json* value = NULL;
	fg_json* other = NULL;
	dd_memory_file output;
	dd_arena arena;
	dd_arena separate;
	dd_error error;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &separate);
	dd_memory_file_growable(&output, &arena);
	DD_EXPECT_OK(t, fg_json_new(FG_JSON_OBJECT, &arena, &object, &error));
	DD_EXPECT_OK(t, fg_json_new(FG_JSON_ARRAY, &arena, &array, &error));
	DD_EXPECT_OK(t, fg_json_new_i64(INT64_MIN, &arena, &value, &error));
	DD_EXPECT_OK(t, fg_json_append(array, value, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_append(array, value, &error));
	DD_EXPECT_OK(t, fg_json_new_u64(UINT64_MAX, &arena, &value, &error));
	DD_EXPECT_OK(t, fg_json_append(array, value, &error));
	DD_EXPECT_OK(t, fg_json_set(object, text("z"), array, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_append(array, object, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_set(object, text("self"), object, &error));
	DD_EXPECT_OK(t, fg_json_new_bool(true, &arena, &value, &error));
	DD_EXPECT_OK(t, fg_json_set(object, text("a"), value, &error));
	DD_EXPECT_OK(t, fg_json_new_string(dd_string_make(nul, sizeof nul), &arena, &value, &error));
	DD_EXPECT_OK(t, fg_json_set(object, text("a"), value, &error));
	DD_EXPECT_OK(t, fg_json_new(FG_JSON_NULL, &arena, &value, &error));
	DD_EXPECT_OK(t, fg_json_set(object, text("empty"), value, &error));
	DD_EXPECT_OK(t, fg_json_write(object, &output, &error));
	DD_EXPECT_STR(t, "{\"a\":\"x\\u0000y\",\"empty\":null,\"z\":[-9223372036854775808,18446744073709551615]}",
	              file_text(&output));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_json_new_number(text("01"), &arena, &other, &error));
	DD_EXPECT(t, other == NULL);
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_json_new_number(text(" 1"), &arena, &other, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_new(FG_JSON_NUMBER, &arena, &other, &error));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_json_new_string(text("\xed\xa0\x80"), &arena, &other, &error));
	DD_EXPECT_OK(t, fg_json_new_string(text(""), &arena, &other, &error));
	DD_EXPECT(t, fg_json_type(other) == FG_JSON_STRING && fg_json_string(other).len == 0);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_set(array, text("bad"), other, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_append(object, other, &error));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_json_set(object, text("\x80"), other, &error));
	DD_EXPECT_OK(t, fg_json_new_bool(true, &separate, &other, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_set(object, text("a"), other, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_json_append(array, other, &error));
	DD_EXPECT(t, fg_json_type(fg_json_get(object, text("a"))) == FG_JSON_STRING);
	DD_EXPECT_EQ_U64(t, 2, fg_json_size(array));
	dd_arena_free(&separate);
	dd_arena_free(&arena);
}

static void data_json_depth_and_prefixes(dd_test* t)
{
	static const char document[] = "{\"key\":[\"\\uD83D\\uDE00\",1.2e-3,true,false,null]}";
	uint8_t nested[FG_JSON_MAX_DEPTH * 2 + 2];
	uint64_t small[8];
	fg_json* root = NULL;
	fg_json* value = NULL;
	fg_json* parent = NULL;
	dd_arena arena;
	dd_arena fixed;
	dd_error error;
	size_t n = FG_JSON_MAX_DEPTH - 1;
	size_t i;
	fg_test_arena(t, &arena);
	memset(nested, '[', n);
	nested[n] = '0';
	memset(nested + n + 1, ']', n);
	DD_EXPECT_OK(t, fg_json_parse(dd_string_make(nested, 2 * n + 1), &arena, &root, &error));
	n = FG_JSON_MAX_DEPTH;
	memset(nested, '[', n);
	nested[n] = '0';
	memset(nested + n + 1, ']', n);
	root = NULL;
	DD_EXPECT_STATUS(t, DD_LIMIT, fg_json_parse(dd_string_make(nested, 2 * n + 1), &arena, &root, &error));
	DD_EXPECT(t, root == NULL);
	if (DD_EXPECT_OK(t, fg_json_new(FG_JSON_ARRAY, &arena, &root, &error)))
	{
		parent = root;
		for (i = 1; i < FG_JSON_MAX_DEPTH; ++i)
		{
			if (!DD_EXPECT_OK(t, fg_json_new(FG_JSON_ARRAY, &arena, &value, &error)) ||
			    !DD_EXPECT_OK(t, fg_json_append(parent, value, &error)))
			{
				break;
			}
			parent = value;
		}
		DD_EXPECT_OK(t, fg_json_new(FG_JSON_NULL, &arena, &value, &error));
		DD_EXPECT_STATUS(t, DD_LIMIT, fg_json_append(parent, value, &error));
	}
	for (i = 0; i < sizeof document - 2; ++i)
	{
		root = NULL;
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 fg_json_parse(dd_string_make((const uint8_t*)document, i), &arena, &root, &error));
		DD_EXPECT(t, root == NULL);
	}
	/* A fixed arena is the caller's budget: a tree that does not fit is DD_LIMIT, where an allocator's refusal is
	   DD_NO_MEMORY. */
	dd_arena_init(&fixed, dd_slice_u8_make((uint8_t*)small, sizeof small));
	root = NULL;
	DD_EXPECT_STATUS(t, DD_LIMIT, fg_json_parse(text(document), &fixed, &root, &error));
	DD_EXPECT(t, root == NULL);
	dd_arena_free(&arena);
}

/* ---- CSV ---------------------------------------------------------------------------------------------------- */

typedef struct csv_check
{
	size_t rows;
	dd_view_string header;
	dd_arena* arena; /* where the header is kept, which is not the parse's scratch */
} csv_check;

static dd_status csv_check_row(void* user, dd_view_string fields, size_t row_index, dd_error* error)
{
	csv_check* state = (csv_check*)user;
	dd_string value;
	size_t column = 0;
	if (row_index != state->rows)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, text("CSV row index mismatch"));
	}
	state->rows += 1;
	if (row_index == 0)
	{
		return fg_csv_header_copy(fields, state->arena, &state->header, error);
	}
	if (fields.len != 3)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, text("Expected three CSV columns"));
	}
	if (fg_csv_column(state->header, text("description"), &column, error) != DD_OK ||
	    fg_csv_field(fields, column, &value, error) != DD_OK)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (row_index == 1 && (!fg_test_is(fields.p[0], "A,B") || !fg_test_is(value, "first\r\nsecond") ||
	                       !fg_test_is(fields.p[2], "say \"hi\"")))
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, text("Multiline CSV data mismatch"));
	}
	if (row_index == 2 && (!fg_test_is(fields.p[0], "X") || value.len != 0 || fields.p[2].len != 0))
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, text("Empty CSV fields mismatch"));
	}
	return DD_OK;
}

static dd_status csv_count_row(void* user, dd_view_string fields, size_t row_index, dd_error* error)
{
	size_t* rows = (size_t*)user;
	(void)fields;
	(void)row_index;
	(void)error;
	*rows += 1;
	return DD_OK;
}

static dd_status csv_stop(void* user, dd_view_string fields, size_t row_index, dd_error* error)
{
	(void)user;
	(void)fields;
	(void)row_index;
	return dd_fail(error, DD_LIMIT, text("Intentional callback stop"));
}

static void data_csv(dd_test* t)
{
	static const char source[] = "\xef\xbb\xbf"
								 "symbol,description,note\r\n\r\n"
								 "\"A,B\",\"first\r\nsecond\",\"say \"\"hi\"\"\"\r\nX,,";
	static const char* const bad[] = {"\"open", "a\"b", "\"a\"x", "\"a\" ,b", "\"\"\"", "a\rb", "\"a\"\r"};
	static const uint8_t nul[] = {'a', 0, 'b'};
	dd_string pair[2];
	dd_view_string fields;
	dd_view_string duplicate;
	dd_arena arena;
	dd_arena scratch;
	dd_error error;
	csv_check state;
	dd_string result;
	size_t rows = 0;
	size_t column = 99;
	size_t i;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	memset(&state, 0, sizeof state);
	state.arena = &arena;
	DD_EXPECT_OK(t, fg_csv_parse(text(source), &scratch, csv_check_row, &state, &error));
	DD_EXPECT_EQ_U64(t, 3, state.rows);
	DD_EXPECT_OK(t, fg_csv_column(state.header, text("symbol"), &column, &error));
	DD_EXPECT_EQ_U64(t, 0, column);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, fg_csv_column(state.header, text("absent"), &column, &error));
	pair[0] = text("x");
	pair[1] = text("x");
	fields.p = pair;
	fields.len = 2;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, fg_csv_field(fields, 2, &result, &error));
	memset(&duplicate, 0, sizeof duplicate);
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_csv_header_copy(fields, &arena, &duplicate, &error));
	DD_EXPECT(t, duplicate.p == NULL);
	{
		/* A wide header: distinct names copy in order, and one repeat far from its first is found. */
		enum
		{
			WIDE = 4096
		};
		dd_arena_mark mark = dd_arena_save(&scratch);
		dd_string* names = (dd_string*)dd_arena_array(&scratch, WIDE, sizeof(dd_string), 8);
		char* chars = (char*)dd_arena_alloc(&scratch, (size_t)WIDE * 8, 1);
		dd_arena_mark copies = dd_arena_save(&arena);
		size_t used = arena.used;
		if (DD_EXPECT(t, names != NULL && chars != NULL))
		{
			for (i = 0; i < WIDE; ++i)
			{
				int n = snprintf(chars + i * 8, 8, "c%u", (unsigned)(WIDE - i));
				names[i] = dd_string_make((const uint8_t*)(chars + i * 8), (size_t)n);
			}
			fields.p = names;
			fields.len = WIDE;
			if (DD_EXPECT_OK(t, fg_csv_header_copy(fields, &arena, &duplicate, &error)))
			{
				DD_EXPECT(t, duplicate.len == WIDE && dd_string_eq(duplicate.p[0], names[0]) &&
				                 dd_string_eq(duplicate.p[WIDE - 1], names[WIDE - 1]));
			}
			dd_arena_restore(&arena, copies);
			names[WIDE - 2] = names[1];
			memset(&duplicate, 0, sizeof duplicate);
			DD_EXPECT_STATUS(t, DD_MALFORMED, fg_csv_header_copy(fields, &arena, &duplicate, &error));
			DD_EXPECT(t, duplicate.p == NULL && arena.used == used);
		}
		dd_arena_restore(&scratch, mark);
	}
	DD_EXPECT_OK(t, fg_csv_parse(text("\n\n\"\"\n,\na,b\n"), &scratch, csv_count_row, &rows, &error));
	DD_EXPECT_EQ_U64(t, 3, rows);
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_csv_parse(text(bad[i]), &scratch, csv_count_row, &rows, &error));
		DD_EXPECT(t, error.text[0] != '\0' && strstr(error.text, "byte") != NULL);
	}
	DD_EXPECT_STATUS(t, DD_LIMIT, fg_csv_parse(text("a,b\nx,y"), &scratch, csv_stop, NULL, &error));
	DD_EXPECT(t, strcmp(error.text, "Intentional callback stop") == 0);
	rows = 0;
	DD_EXPECT_OK(t, fg_csv_parse(dd_string_make(NULL, 0), &scratch, csv_count_row, &rows, &error));
	DD_EXPECT_EQ_U64(t, 0, rows);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_csv_parse(text("x"), &scratch, NULL, NULL, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_csv_parse(text("x"), NULL, csv_count_row, &rows, &error));
	DD_EXPECT_STATUS(t, DD_MALFORMED,
	                 fg_csv_parse(dd_string_make(nul, sizeof nul), &scratch, csv_count_row, &rows, &error));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_csv_parse(text("\xc0\xaf"), &scratch, csv_count_row, &rows, &error));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

/* ---- .env files --------------------------------------------------------------------------------------------- */

static void data_env(dd_test* t)
{
	static const char source[] = "\xef\xbb\xbf"
								 " # comment\r\n\r\nA=first\n B = '  two # = three  ' \r\n"
								 "C=\"quoted\\n literal\" # comment\nEMPTY=\nA=last\n_9=raw#hash\n"
								 "UNICODE=\xe6\x9d\xb1\nEQUAL=a=b\n";
	static const char* const bad[] = {"NO_EQUALS",  "=x",       "9KEY=x",  "A B=x",         "A-B=x",
	                                  "export A=x", "A=\"open", "A='open", "A=\"x\"junk",   "A=x\"y",
	                                  "A=x'y",      "A=x\rB=y", "A=\x01",  "A=\xed\xa0\x80"};
	static const uint8_t nul[] = {'A', '=', 'x', 0, 'y'};
	uint64_t small[8];
	fg_env env;
	dd_arena arena;
	dd_arena fixed;
	dd_error error;
	dd_string value;
	size_t i;
	fg_test_arena(t, &arena);
	memset(&env, 0, sizeof env);
	if (DD_EXPECT_OK(t, fg_env_parse(text(source), &arena, &env, &error)))
	{
		DD_EXPECT_EQ_U64(t, 7, env.len);
		DD_EXPECT_OK(t, fg_env_get(&env, text("A"), &value, &error));
		DD_EXPECT_STR(t, "last", value);
		DD_EXPECT_OK(t, fg_env_get(&env, text("B"), &value, &error));
		DD_EXPECT_STR(t, "  two # = three  ", value);
		DD_EXPECT_OK(t, fg_env_get(&env, text("C"), &value, &error));
		DD_EXPECT_STR(t, "quoted\\n literal", value);
		DD_EXPECT_OK(t, fg_env_get(&env, text("EMPTY"), &value, &error));
		DD_EXPECT_EQ_U64(t, 0, value.len);
		DD_EXPECT_OK(t, fg_env_get(&env, text("_9"), &value, &error));
		DD_EXPECT_STR(t, "raw#hash", value);
		DD_EXPECT_OK(t, fg_env_get(&env, text("EQUAL"), &value, &error));
		DD_EXPECT_STR(t, "a=b", value);
		DD_EXPECT_OK(t, fg_env_get(&env, text("UNICODE"), &value, &error));
		DD_EXPECT_STR(t, "\xe6\x9d\xb1", value);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, fg_env_get(&env, text("missing"), &value, &error));
	}
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		dd_arena_mark mark = dd_arena_save(&arena);
		memset(&env, 0, sizeof env);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_env_parse(text(bad[i]), &arena, &env, &error));
		DD_EXPECT(t, env.p == NULL && env.len == 0 && error.text[0] != '\0');
		DD_EXPECT(t, arena.used == mark.used && arena.chunks == mark.chunks);
	}
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_env_parse(dd_string_make(nul, sizeof nul), &arena, &env, &error));
	DD_EXPECT_OK(t, fg_env_parse(dd_string_make(NULL, 0), &arena, &env, &error));
	DD_EXPECT_EQ_U64(t, 0, env.len);
	/* A table too large for a fixed arena is its budget reached, and leaves the arena as it was. */
	dd_arena_init(&fixed, dd_slice_u8_make((uint8_t*)small, sizeof small));
	memset(&env, 0, sizeof env);
	DD_EXPECT_STATUS(t, DD_LIMIT, fg_env_parse(text(source), &fixed, &env, &error));
	DD_EXPECT(t, env.p == NULL && fixed.used == 0);
	dd_arena_free(&arena);
}

/* ---- Mutated inputs ----------------------------------------------------------------------------------------- */

static void data_mutated_inputs(dd_test* t)
{
	static const char seed[] = "{\"unicode\":\"\\uD83D\\uDE00\",\"values\":[null,true,false,-2.5e2],\"empty\":\"\"}";
	uint8_t input[sizeof seed];
	dd_arena arena;
	dd_arena scratch;
	dd_error error;
	size_t position;
	size_t byte;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	for (position = 0; position < sizeof seed - 1; ++position)
	{
		for (byte = 0; byte < 256; ++byte)
		{
			dd_arena_mark mark = dd_arena_save(&arena);
			dd_string mutated = dd_string_make(input, sizeof seed - 1);
			fg_json* json = NULL;
			fg_json* again = NULL;
			fg_env env;
			dd_memory_file output;
			dd_memory_file second;
			size_t rows = 0;
			dd_status s;
			memcpy(input, seed, sizeof seed);
			input[position] = (uint8_t)byte;
			s = fg_json_parse(mutated, &arena, &json, &error);
			if (s == DD_OK)
			{
				dd_memory_file_growable(&output, &arena);
				dd_memory_file_growable(&second, &arena);
				if (!DD_EXPECT_OK(t, fg_json_write(json, &output, &error)) ||
				    !DD_EXPECT_OK(t, fg_json_parse(file_text(&output), &arena, &again, &error)) ||
				    !DD_EXPECT_OK(t, fg_json_write(again, &second, &error)) ||
				    !DD_EXPECT(t, dd_string_eq(file_text(&output), file_text(&second))))
				{
					position = sizeof seed;
					break;
				}
			}
			else if (!DD_EXPECT(t, json == NULL && error.text[0] != '\0'))
			{
				position = sizeof seed;
				break;
			}
			/* Neither status matters here: only that a mutated input neither crashes nor leaks. */
			(void)fg_csv_parse(mutated, &scratch, csv_count_row, &rows, &error);
			(void)fg_env_parse(mutated, &arena, &env, &error);
			dd_arena_restore(&arena, mark);
		}
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

/* ---- The locale --------------------------------------------------------------------------------------------- */

static void data_locale(dd_test* t)
{
	static const char* const candidates[] = {"de_DE.UTF-8", "fr_FR.UTF-8", "German_Germany.1252"};
	const char* current = setlocale(LC_NUMERIC, NULL);
	char saved[256];
	fg_json* value = NULL;
	dd_memory_file output;
	dd_arena arena;
	dd_error error;
	double number = 0;
	size_t i;
	saved[0] = '\0';
	if (current != NULL && strlen(current) < sizeof saved)
	{
		memcpy(saved, current, strlen(current) + 1);
	}
	for (i = 0; i < sizeof candidates / sizeof candidates[0]; ++i)
	{
		if (setlocale(LC_NUMERIC, candidates[i]) != NULL)
		{
			break;
		}
	}
	fg_test_arena(t, &arena);
	dd_memory_file_growable(&output, &arena);
	if (DD_EXPECT_OK(t, fg_json_parse(text("1234.125"), &arena, &value, &error)))
	{
		DD_EXPECT_OK(t, fg_json_double(value, &number, &error));
		DD_EXPECT(t, number == 1234.125);
		DD_EXPECT_OK(t, fg_json_write(value, &output, &error));
		DD_EXPECT_STR(t, "1234.125", file_text(&output));
	}
	dd_arena_free(&arena);
	if (saved[0] != '\0')
	{
		DD_EXPECT(t, setlocale(LC_NUMERIC, saved) != NULL);
	}
}

/* ---- Fixtures ----------------------------------------------------------------------------------------------- */

static void data_fixtures(dd_test* t)
{
	dd_arena arena;
	dd_arena scratch;
	dd_error error;
	fg_json* json = NULL;
	uint64_t integer = 0;
	size_t rows = 0;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	if (DD_EXPECT_OK(t, fg_json_parse(fg_test_text(t, "core/numbers.json"), &arena, &json, &error)))
	{
		DD_EXPECT_OK(t, fg_json_u64(fg_json_get(json, text("trade_id")), &integer, &error));
		DD_EXPECT_EQ_U64(t, UINT64_MAX, integer);
	}
	DD_EXPECT_OK(t, fg_csv_parse(fg_test_text(t, "core/records.csv"), &scratch, csv_count_row, &rows, &error));
	DD_EXPECT_EQ_U64(t, 3, rows);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

static const dd_test_case data_cases[] = {
	{"json_strings", data_json_strings},
	{"json_invalid", data_json_invalid},
	{"json_numbers", data_json_numbers},
	{"json_float_rounding", data_json_float_rounding},
	{"json_construction", data_json_construction},
	{"json_depth_and_prefixes", data_json_depth_and_prefixes},
	{"csv", data_csv},
	{"env", data_env},
	{"mutated_inputs", data_mutated_inputs},
	{"locale", data_locale},
	{"fixtures", data_fixtures},
};

const dd_test_suite fg_data_suite = {"data", data_cases, sizeof data_cases / sizeof data_cases[0]};
