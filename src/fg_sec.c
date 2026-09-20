/* fg_sec.c - SEC EDGAR: tickers, submissions and filings, archive documents and companyfacts.
   SPDX-License-Identifier: MIT */

#include "fg_sec_internal.h"

#include "fg_source_utils.h"

#include <inttypes.h>
#include <stdio.h>

static const fg_json* get(const fg_json* v, const char* key)
{
	return fg_json_get(v, dd_string_cstr(key));
}

dd_status fg_sec_set_value(fg_json* object, const char* key, fg_json* value, dd_error* error)
{
	return fg_json_set(object, dd_string_cstr(key), value, error);
}

dd_status fg_sec_set_string(dd_arena* arena, fg_json* object, const char* key, dd_string text, dd_error* error)
{
	fg_json* v = NULL;
	dd_status s = fg_json_new_string(text, arena, &v, error);
	return s == DD_OK ? fg_sec_set_value(object, key, v, error) : s;
}

dd_status fg_sec_set_i64(dd_arena* arena, fg_json* object, const char* key, int64_t value, dd_error* error)
{
	fg_json* v = NULL;
	dd_status s = fg_json_new_i64(value, arena, &v, error);
	return s == DD_OK ? fg_sec_set_value(object, key, v, error) : s;
}

dd_status fg_sec_set_bool(dd_arena* arena, fg_json* object, const char* key, bool value, dd_error* error)
{
	fg_json* v = NULL;
	dd_status s = fg_json_new_bool(value, arena, &v, error);
	return s == DD_OK ? fg_sec_set_value(object, key, v, error) : s;
}

static bool digit(char c)
{
	return c >= '0' && c <= '9';
}

static bool cik_valid(uint64_t cik)
{
	return cik != 0 && cik <= UINT64_C(9999999999);
}

dd_status fg_sec_date(dd_string date, int64_t* out, dd_error* error)
{
	static const int32_t lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	int32_t y;
	int32_t m;
	int32_t day;
	int32_t adjusted;
	int32_t era;
	int32_t yoe;
	int32_t doy;
	int32_t doe;
	bool leap;
	size_t i;
	if (date.p == NULL || date.len != 10 || fg_at(date, 4) != '-' || fg_at(date, 7) != '-')
	{
		return fg_fail(error, DD_MALFORMED, "SEC date must be YYYY-MM-DD");
	}
	for (i = 0; i < 10; ++i)
	{
		if (i != 4 && i != 7 && !digit(fg_at(date, i)))
		{
			return fg_fail(error, DD_MALFORMED, "Invalid SEC date digit");
		}
	}
	y = (fg_at(date, 0) - '0') * 1000 + (fg_at(date, 1) - '0') * 100 + (fg_at(date, 2) - '0') * 10 +
	    (fg_at(date, 3) - '0');
	m = (fg_at(date, 5) - '0') * 10 + (fg_at(date, 6) - '0');
	day = (fg_at(date, 8) - '0') * 10 + (fg_at(date, 9) - '0');
	leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
	if (y < 1 || m < 1 || m > 12 || day < 1 || day > lengths[m - 1] + ((m == 2 && leap) ? 1 : 0))
	{
		return fg_fail(error, DD_MALFORMED, "Invalid SEC calendar date");
	}
	adjusted = y - (m <= 2 ? 1 : 0);
	era = adjusted / 400;
	yoe = adjusted - era * 400;
	doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	*out = ((int64_t)era * 146097 + doe - 719468) * 86400;
	return DD_OK;
}

static dd_status required_string(const fg_json* v, const char* key, bool nonempty, dd_string* out, dd_error* error)
{
	const fg_json* n = get(v, key);
	if (fg_json_type(n) != FG_JSON_STRING || (nonempty && fg_json_string(n).len == 0))
	{
		return fg_fail(error, DD_MALFORMED, "SEC payload is missing a required string");
	}
	*out = fg_json_string(n);
	return DD_OK;
}

/* A member as the source means it: a JSON null is absent, as a missing member is. */
static const fg_json* present(const fg_json* v)
{
	return fg_json_type(v) == FG_JSON_NULL ? NULL : v;
}

static dd_status cik_value(const fg_json* v, uint64_t* out, dd_error* error)
{
	uint64_t n = 0;
	if (fg_json_type(v) == FG_JSON_STRING)
	{
		dd_string text = fg_json_string(v);
		size_t i;
		if (text.len == 0 || text.len > 10)
		{
			return fg_fail(error, DD_MALFORMED, "Invalid SEC CIK string");
		}
		for (i = 0; i < text.len; ++i)
		{
			if (!digit(fg_at(text, i)))
			{
				return fg_fail(error, DD_MALFORMED, "Invalid SEC CIK digit");
			}
			n = n * 10 + (uint64_t)(fg_at(text, i) - '0');
		}
	}
	else if (fg_json_u64(v, &n, error) != DD_OK)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid SEC CIK number");
	}
	if (!cik_valid(n))
	{
		return fg_fail(error, DD_MALFORMED, "SEC CIK out of range");
	}
	*out = n;
	return DD_OK;
}

/* GETs url from SEC into scratch and parses its body into arena; scratch is restored unless it is arena. */
static dd_status fetch_json(fg_client* c, const char* url, dd_arena* arena, dd_arena* scratch, fg_json** out,
                            dd_error* error)
{
	fg_response r;
	dd_arena_mark mark = dd_arena_save(scratch);
	dd_status s = fg_sec_get(c, dd_string_cstr(url), scratch, &r, error);
	if (s == DD_OK)
	{
		s = fg_json_parse(fg_text(&r.body), arena, out, error);
	}
	if (arena != scratch)
	{
		dd_arena_restore(scratch, mark);
	}
	return s;
}

static dd_status arenas_check(dd_arena* arena, dd_arena* scratch, fg_json** out, dd_error* error)
{
	if (out == NULL || arena == NULL || scratch == NULL || arena == scratch)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "An SEC call needs an output and two arenas");
	}
	return DD_OK;
}

static dd_status ticker_shape(const fg_json* v, dd_error* error)
{
	size_t i;
	if (fg_json_type(v) != FG_JSON_OBJECT)
	{
		return fg_fail(error, DD_MALFORMED, "SEC tickers must be an object");
	}
	for (i = 0; i < fg_json_size(v); ++i)
	{
		const fg_json* row = fg_json_get(v, fg_json_key(v, i));
		uint64_t cik;
		dd_string text;
		dd_status s = cik_value(get(row, "cik_str"), &cik, error);
		if (s == DD_OK)
		{
			s = required_string(row, "ticker", true, &text, error);
		}
		if (s == DD_OK)
		{
			s = required_string(row, "title", false, &text, error);
		}
		if (s != DD_OK)
		{
			return DD_MALFORMED;
		}
	}
	return DD_OK;
}

dd_status fg_sec_tickers(fg_client* client, dd_arena* arena, dd_arena* scratch, fg_json** out, dd_error* error)
{
	fg_json* tree = NULL;
	dd_arena_mark mark;
	dd_status s = arenas_check(arena, scratch, out, error);
	if (s != DD_OK)
	{
		return s;
	}
	mark = dd_arena_save(arena);
	s = fetch_json(client, "https://www.sec.gov/files/company_tickers.json", arena, scratch, &tree, error);
	if (s == DD_OK)
	{
		s = ticker_shape(tree, error);
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return s;
	}
	*out = tree;
	return DD_OK;
}

static bool ticker_equal(dd_string a, dd_string b, bool aliases)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		char x = fg_at(a, i);
		char y = fg_at(b, i);
		if (fg_sec_iequal(fg_slice(a, i, i + 1), fg_slice(b, i, i + 1)))
		{
			continue;
		}
		if (aliases && (x == '.' || x == '/' || x == '-') && (y == '.' || y == '/' || y == '-'))
		{
			continue;
		}
		return false;
	}
	return true;
}

dd_status fg_sec_ticker_cik(const fg_json* tickers, dd_string ticker, uint64_t* out, dd_error* error)
{
	size_t i;
	size_t pass;
	dd_status s;
	if (out == NULL || ticker.p == NULL || ticker.len == 0)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing SEC ticker or CIK output");
	}
	s = ticker_shape(tickers, error);
	if (s != DD_OK)
	{
		return s;
	}
	for (pass = 0; pass < 2; ++pass)
	{
		for (i = 0; i < fg_json_size(tickers); ++i)
		{
			const fg_json* r = fg_json_get(tickers, fg_json_key(tickers, i));
			if (ticker_equal(ticker, fg_json_string(get(r, "ticker")), pass != 0))
			{
				return cik_value(get(r, "cik_str"), out, error);
			}
		}
	}
	return fg_fail(error, DD_NOT_FOUND, "SEC ticker not found");
}

static dd_status recent_shape(const fg_json* v, dd_error* error)
{
	static const char* const keys[] = {"accessionNumber", "form", "filingDate", "primaryDocument"};
	size_t i;
	size_t n = fg_json_size(get(v, keys[0]));
	if (fg_json_type(v) != FG_JSON_OBJECT)
	{
		return fg_fail(error, DD_MALFORMED, "Missing SEC recent filings");
	}
	for (i = 0; i < sizeof keys / sizeof keys[0]; ++i)
	{
		if (fg_json_type(get(v, keys[i])) != FG_JSON_ARRAY || fg_json_size(get(v, keys[i])) != n)
		{
			return fg_fail(error, DD_MALFORMED, "SEC filing arrays have inconsistent lengths");
		}
	}
	return DD_OK;
}

/* The submissions of cik into arena, the response in scratch; the two may be one arena. */
static dd_status submissions(fg_client* c, uint64_t cik, dd_arena* arena, dd_arena* scratch, fg_json** out,
                             dd_error* error)
{
	char url[100];
	fg_json* tree = NULL;
	const fg_json* files;
	dd_status s;
	if (!cik_valid(cik))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid CIK");
	}
	(void)snprintf(url, sizeof url, "https://data.sec.gov/submissions/CIK%010" PRIu64 ".json", cik);
	s = fetch_json(c, url, arena, scratch, &tree, error);
	if (s != DD_OK)
	{
		return s;
	}
	s = recent_shape(get(get(tree, "filings"), "recent"), error);
	if (s == DD_OK && present(get(tree, "cik")) != NULL)
	{
		uint64_t actual = 0;
		s = cik_value(get(tree, "cik"), &actual, error);
		if (s == DD_OK && actual != cik)
		{
			s = fg_fail(error, DD_MALFORMED, "SEC submissions CIK mismatch");
		}
	}
	files = present(get(get(tree, "filings"), "files"));
	if (s == DD_OK && files != NULL && fg_json_type(files) != FG_JSON_ARRAY)
	{
		s = fg_fail(error, DD_MALFORMED, "SEC submissions files must be an array");
	}
	if (s == DD_OK)
	{
		*out = tree;
	}
	return s;
}

dd_status fg_sec_submissions(fg_client* client, uint64_t cik, dd_arena* arena, dd_arena* scratch, fg_json** out,
                             dd_error* error)
{
	dd_arena_mark mark;
	dd_status s = arenas_check(arena, scratch, out, error);
	if (s != DD_OK)
	{
		return s;
	}
	mark = dd_arena_save(arena);
	s = submissions(client, cik, arena, scratch, out, error);
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
	}
	return s;
}

static bool accession_valid(dd_string s)
{
	size_t i;
	if (s.p == NULL || s.len != 20)
	{
		return false;
	}
	for (i = 0; i < s.len; ++i)
	{
		if ((i == 10 || i == 13) ? fg_at(s, i) != '-' : !digit(fg_at(s, i)))
		{
			return false;
		}
	}
	return true;
}

static bool filename_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || digit(c) || c == '.' || c == '_' || c == '-';
}

static bool filename_valid(dd_string s)
{
	size_t i;
	if (s.p == NULL || s.len == 0 || s.len > 255 || fg_at(s, 0) == '.')
	{
		return false;
	}
	for (i = 0; i < s.len; ++i)
	{
		char c = fg_at(s, i);
		if (!filename_char(c) || (c == '.' && i != 0 && fg_at(s, i - 1) == '.'))
		{
			return false;
		}
	}
	return true;
}

static bool document_valid(dd_string s)
{
	size_t i;
	size_t start = 0;
	if (s.p == NULL || s.len == 0 || s.len > 255)
	{
		return false;
	}
	for (i = 0; i <= s.len; ++i)
	{
		if (i == s.len || fg_at(s, i) == '/')
		{
			size_t n = i - start;
			if (n == 0 || (fg_at(s, start) == '.' && (n == 1 || (n == 2 && fg_at(s, start + 1) == '.'))))
			{
				return false;
			}
			start = i + 1;
		}
		else if (!filename_char(fg_at(s, i)))
		{
			return false;
		}
	}
	return true;
}

dd_status fg_sec_filing_fetch(fg_client* client, uint64_t cik, dd_string accession, dd_string document, dd_arena* arena,
                              dd_string* out, dd_error* error)
{
	fg_response r;
	char url[400];
	char compact[19];
	size_t i;
	size_t j = 0;
	dd_arena_mark mark;
	dd_status s;
	if (out == NULL || arena == NULL || !cik_valid(cik) || !accession_valid(accession) || !document_valid(document))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid SEC archive CIK, accession or document path");
	}
	for (i = 0; i < accession.len; ++i)
	{
		if (fg_at(accession, i) != '-')
		{
			compact[j] = fg_at(accession, i);
			j += 1;
		}
	}
	compact[j] = '\0';
	(void)snprintf(url, sizeof url, "https://www.sec.gov/Archives/edgar/data/%" PRIu64 "/%s/%.*s", cik, compact,
	               (int)document.len, (const char*)document.p);
	mark = dd_arena_save(arena);
	s = fg_sec_get(client, dd_string_cstr(url), arena, &r, error);
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return s;
	}
	*out = fg_text(&r.body);
	return DD_OK;
}

/* ---- Filings ------------------------------------------------------------------------------------------------ */

/* The accessions a filings walk has given, as an open-addressed set of their 18 digits plus one, 0 empty. */
typedef struct accession_set
{
	uint64_t* slots;
	size_t cap; /* a power of two */
	size_t len;
	dd_arena* arena;
} accession_set;

static uint64_t accession_key(dd_string accession)
{
	uint64_t key = 0;
	size_t i;
	for (i = 0; i < accession.len; ++i)
	{
		if (fg_at(accession, i) != '-')
		{
			key = key * 10 + (uint64_t)(fg_at(accession, i) - '0');
		}
	}
	return key + 1;
}

static size_t set_home(uint64_t key, size_t cap)
{
	uint64_t h = key * UINT64_C(0x9E3779B97F4A7C15);
	return (size_t)(h >> 32) & (cap - 1);
}

/* expected comes from the response, so it sizes the first table only up to 1 MiB; set_add grows past that. */
static dd_status set_init(accession_set* set, dd_arena* arena, size_t expected, dd_error* error)
{
	size_t cap = 2048;
	while (cap / 2 < expected && cap < ((size_t)1 << 17))
	{
		cap *= 2;
	}
	set->slots = (uint64_t*)dd_arena_array(arena, cap, sizeof(uint64_t), 8);
	if (set->slots == NULL)
	{
		return fg_fail(error, fg_arena_refusal(arena), "Cannot allocate the SEC accession set");
	}
	set->cap = cap;
	set->len = 0;
	set->arena = arena;
	return DD_OK;
}

/* Adds key; *added says whether it was new. Past half full the set grows, in a new piece of its arena. */
static dd_status set_add(accession_set* set, uint64_t key, bool* added, dd_error* error)
{
	size_t i = set_home(key, set->cap);
	while (set->slots[i] != 0)
	{
		if (set->slots[i] == key)
		{
			*added = false;
			return DD_OK;
		}
		i = (i + 1) & (set->cap - 1);
	}
	if (set->len >= set->cap / 2)
	{
		size_t cap;
		uint64_t* slots;
		size_t j;
		if (!dd_mul_size(set->cap, 4, &cap) || cap > SIZE_MAX / sizeof *slots)
		{
			return fg_fail(error, DD_LIMIT, "SEC accession set is too large");
		}
		slots = (uint64_t*)dd_arena_array(set->arena, cap, sizeof *slots, 8);
		if (slots == NULL)
		{
			return fg_fail(error, fg_arena_refusal(set->arena), "Cannot grow the SEC accession set");
		}
		for (j = 0; j < set->cap; ++j)
		{
			if (set->slots[j] != 0)
			{
				size_t k = set_home(set->slots[j], cap);
				while (slots[k] != 0)
				{
					k = (k + 1) & (cap - 1);
				}
				slots[k] = set->slots[j];
			}
		}
		set->slots = slots;
		set->cap = cap;
		i = set_home(key, cap);
		while (set->slots[i] != 0)
		{
			i = (i + 1) & (cap - 1);
		}
	}
	set->slots[i] = key;
	set->len += 1;
	*added = true;
	return DD_OK;
}

typedef struct filings_state
{
	uint64_t cik;
	int64_t since;
	const fg_sec_filings_options* options;
	fg_sec_filing_callback callback;
	void* user;
	accession_set seen;
} filings_state;

static bool form_wanted(const filings_state* state, dd_string form)
{
	size_t j;
	if (state->options == NULL || state->options->forms == NULL)
	{
		return fg_equal(form, "10-K") || fg_equal(form, "10-Q");
	}
	if (state->options->form_count == 0)
	{
		return true;
	}
	for (j = 0; j < state->options->form_count; ++j)
	{
		if (dd_string_eq(form, state->options->forms[j]))
		{
			return true;
		}
	}
	return false;
}

/* Entry i of recent's array key, a string; false when it is not one. An optional column may be absent or null, and an
   optional entry may be null: either reads as an empty string. */
static bool filing_field(const fg_json* recent, const char* key, size_t i, size_t n, bool optional, dd_string* out)
{
	const fg_json* array = present(get(recent, key));
	const fg_json* v;
	if (array == NULL && optional)
	{
		*out = dd_string_make(NULL, 0);
		return true;
	}
	if (fg_json_type(array) != FG_JSON_ARRAY || fg_json_size(array) != n)
	{
		return false;
	}
	v = fg_json_at(array, i);
	if (optional && fg_json_type(v) == FG_JSON_NULL)
	{
		*out = dd_string_make(NULL, 0);
		return true;
	}
	if (fg_json_type(v) != FG_JSON_STRING)
	{
		return false;
	}
	*out = fg_json_string(v);
	return true;
}

static dd_status filing_page(filings_state* state, const fg_json* recent, dd_error* error)
{
	size_t i;
	size_t n;
	dd_status s = recent_shape(recent, error);
	if (s != DD_OK)
	{
		return s;
	}
	n = fg_json_size(get(recent, "accessionNumber"));
	for (i = 0; i < n; ++i)
	{
		fg_sec_filing f;
		int64_t filed;
		bool added = false;
		memset(&f, 0, sizeof f);
		f.cik = state->cik;
		if (!filing_field(recent, "accessionNumber", i, n, false, &f.accession) ||
		    !filing_field(recent, "form", i, n, false, &f.form) ||
		    !filing_field(recent, "filingDate", i, n, false, &f.filing_date))
		{
			return fg_fail(error, DD_MALFORMED, "Invalid SEC filing array entry");
		}
		if (f.form.len == 0)
		{
			return fg_fail(error, DD_MALFORMED, "Malformed SEC filing record");
		}
		s = fg_sec_date(f.filing_date, &filed, error);
		if (s != DD_OK)
		{
			return s;
		}
		if (filed < state->since || !form_wanted(state, f.form))
		{
			continue;
		}
		if (!filing_field(recent, "primaryDocument", i, n, false, &f.primary_document) ||
		    !filing_field(recent, "reportDate", i, n, true, &f.report_date) ||
		    !filing_field(recent, "acceptanceDateTime", i, n, true, &f.acceptance_datetime))
		{
			return fg_fail(error, DD_MALFORMED, "Invalid SEC filing array entry");
		}
		if (!accession_valid(f.accession) || (f.primary_document.len != 0 && !document_valid(f.primary_document)))
		{
			return fg_fail(error, DD_MALFORMED, "Malformed SEC filing record");
		}
		if (f.primary_document.len == 0)
		{
			continue;
		}
		s = set_add(&state->seen, accession_key(f.accession), &added, error);
		if (s != DD_OK)
		{
			return s;
		}
		if (!added)
		{
			continue;
		}
		s = state->callback(state->user, &f, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	return DD_OK;
}

/* Whether files[i] is followed: a valid older-submissions name of cik, reaching since, not a name followed before. */
static dd_status older_file(const filings_state* state, const fg_json* files, size_t i, const char* prefix,
                            bool* follow, dd_string* name, dd_error* error)
{
	const fg_json* file = fg_json_at(files, i);
	dd_string end = dd_string_make(NULL, 0);
	size_t plen = strlen(prefix);
	dd_status s = required_string(file, "name", true, name, error);
	*follow = false;
	if (s != DD_OK)
	{
		return s;
	}
	if (!filename_valid(*name) || name->len <= plen + 5 || memcmp(name->p, prefix, plen) != 0 ||
	    memcmp(name->p + name->len - 5, ".json", 5) != 0)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid SEC older submissions filename");
	}
	s = fg_s_string(file, "filingTo", true, &end, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (end.len != 0)
	{
		int64_t to;
		s = fg_sec_date(end, &to, error);
		if (s != DD_OK)
		{
			return s;
		}
		if (to < state->since)
		{
			return DD_OK;
		}
	}
	*follow = true;
	return DD_OK;
}

dd_status fg_sec_filings(fg_client* client, uint64_t cik, const fg_sec_filings_options* options, dd_arena* scratch,
                         fg_sec_filing_callback callback, void* user, dd_error* error)
{
	filings_state st;
	fg_json* root = NULL;
	const fg_json* files;
	dd_arena_mark start;
	dd_string since = options != NULL && options->since.len != 0 ? options->since : dd_string_cstr("2022-01-01");
	char prefix[32];
	size_t i;
	dd_status s;
	if (callback == NULL || scratch == NULL || (options != NULL && options->forms == NULL && options->form_count != 0))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid SEC filing callback/options");
	}
	memset(&st, 0, sizeof st);
	st.cik = cik;
	st.options = options;
	st.callback = callback;
	st.user = user;
	if (fg_sec_date(since, &st.since, error) != DD_OK)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid SEC since date");
	}
	start = dd_arena_save(scratch);
	s = submissions(client, cik, scratch, scratch, &root, error);
	files = get(get(root, "filings"), "files");
	if (s == DD_OK)
	{
		size_t expected = fg_json_size(get(get(get(root, "filings"), "recent"), "accessionNumber"));
		size_t older_expected;
		if ((options == NULL || !options->recent_only) && (!dd_mul_size(fg_json_size(files), 2048, &older_expected) ||
		                                                   !dd_add_size(expected, older_expected, &expected)))
		{
			expected = SIZE_MAX; /* set_init caps this estimate before allocating. */
		}
		s = set_init(&st.seen, scratch, expected, error);
	}
	if (s == DD_OK)
	{
		s = filing_page(&st, get(get(root, "filings"), "recent"), error);
	}
	(void)snprintf(prefix, sizeof prefix, "CIK%010" PRIu64 "-submissions-", cik);
	for (i = 0; s == DD_OK && (options == NULL || !options->recent_only) && i < fg_json_size(files); ++i)
	{
		dd_string name;
		bool follow = false;
		bool repeated = false;
		size_t j;
		s = older_file(&st, files, i, prefix, &follow, &name, error);
		for (j = 0; s == DD_OK && follow && j < i && !repeated; ++j)
		{
			dd_string earlier;
			bool earlier_followed = false;
			if (older_file(&st, files, j, prefix, &earlier_followed, &earlier, NULL) == DD_OK && earlier_followed &&
			    dd_string_eq(earlier, name))
			{
				repeated = true;
			}
		}
		if (s == DD_OK && follow && !repeated)
		{
			char url[340];
			fg_json* page = NULL;
			uint64_t* slots = st.seen.slots;
			dd_arena_mark mark = dd_arena_save(scratch);
			(void)snprintf(url, sizeof url, "https://data.sec.gov/submissions/%.*s", (int)name.len,
			               (const char*)name.p);
			s = fetch_json(client, url, scratch, scratch, &page, error);
			if (s == DD_OK)
			{
				s = filing_page(&st, page, error);
			}
			/* The page goes back, unless the set grew into the memory after it. */
			if (st.seen.slots == slots)
			{
				dd_arena_restore(scratch, mark);
			}
		}
	}
	dd_arena_restore(scratch, start);
	return s;
}

/* ---- Companyfacts ------------------------------------------------------------------------------------------- */

static dd_status company_shape(const fg_json* root, uint64_t* cik, dd_error* error)
{
	dd_string name;
	dd_status s = cik_value(get(root, "cik"), cik, error);
	if (s == DD_OK)
	{
		s = required_string(root, "entityName", false, &name, error);
	}
	if (s == DD_OK && fg_json_type(get(root, "facts")) != FG_JSON_OBJECT)
	{
		s = fg_fail(error, DD_MALFORMED, "SEC companyfacts facts must be an object");
	}
	return s;
}

dd_status fg_sec_companyfacts(fg_client* client, uint64_t cik, dd_arena* arena, dd_arena* scratch, fg_json** out,
                              dd_error* error)
{
	char url[120];
	uint64_t actual = 0;
	fg_json* tree = NULL;
	dd_arena_mark mark;
	dd_status s = arenas_check(arena, scratch, out, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (!cik_valid(cik))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid CIK");
	}
	(void)snprintf(url, sizeof url, "https://data.sec.gov/api/xbrl/companyfacts/CIK%010" PRIu64 ".json", cik);
	mark = dd_arena_save(arena);
	s = fetch_json(client, url, arena, scratch, &tree, error);
	if (s == DD_OK)
	{
		s = company_shape(tree, &actual, error);
	}
	if (s == DD_OK && actual != cik)
	{
		s = fg_fail(error, DD_MALFORMED, "SEC companyfacts CIK mismatch");
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return s;
	}
	*out = tree;
	return DD_OK;
}

/* One entry of a unit's array, into f, then the callback. */
static dd_status company_fact(fg_sec_companyfact* f, const fg_json* r, fg_sec_companyfact_callback callback, void* user,
                              dd_error* error)
{
	dd_status s;
	f->value = get(r, "val");
	f->fiscal_year = present(get(r, "fy"));
	if ((fg_json_type(f->value) != FG_JSON_NUMBER && fg_json_type(f->value) != FG_JSON_STRING) ||
	    (f->fiscal_year != NULL && fg_json_type(f->fiscal_year) != FG_JSON_NUMBER))
	{
		return fg_fail(error, DD_MALFORMED, "Invalid SEC companyfact value/year");
	}
	s = required_string(r, "end", true, &f->end, error);
	if (s == DD_OK)
	{
		s = required_string(r, "filed", true, &f->filed, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_string(r, "start", true, &f->start, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_string(r, "accn", true, &f->accession, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_string(r, "form", true, &f->form, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_string(r, "fp", true, &f->fiscal_period, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_string(r, "frame", true, &f->frame, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	f->has_start = f->start.len != 0;
	f->period_start = 0;
	s = fg_sec_date(f->end, &f->period_end, error);
	if (s == DD_OK)
	{
		s = fg_sec_date(f->filed, &f->knowledge_time, error);
	}
	if (s == DD_OK && f->has_start)
	{
		s = fg_sec_date(f->start, &f->period_start, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (f->has_start && f->period_start > f->period_end)
	{
		return fg_fail(error, DD_MALFORMED, "SEC fact period starts after end");
	}
	return callback(user, f, error);
}

/* A member of text for display, empty when absent or null. Prose may hold line breaks, so unlike an identifier it is
   taken as it is. */
static dd_status optional_text(const fg_json* object, const char* key, dd_string* out, dd_error* error)
{
	const fg_json* n = get(object, key);
	*out = dd_string_make(NULL, 0);
	if (n == NULL || fg_json_type(n) == FG_JSON_NULL)
	{
		return DD_OK;
	}
	if (fg_json_type(n) != FG_JSON_STRING)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid SEC fact text");
	}
	*out = fg_json_string(n);
	return DD_OK;
}

dd_status fg_sec_companyfacts_extract(const fg_json* tree, fg_sec_companyfact_callback callback, void* user,
                                      dd_error* error)
{
	const fg_json* facts = get(tree, "facts");
	fg_sec_companyfact f;
	size_t ti;
	size_t ni;
	size_t ui;
	size_t ri;
	dd_status s;
	if (callback == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing companyfact callback");
	}
	memset(&f, 0, sizeof f);
	s = company_shape(tree, &f.cik, error);
	if (s != DD_OK)
	{
		return s;
	}
	f.entity_name = fg_json_string(get(tree, "entityName"));
	for (ti = 0; ti < fg_json_size(facts); ++ti)
	{
		const fg_json* tags;
		f.taxonomy = fg_json_key(facts, ti);
		tags = fg_json_get(facts, f.taxonomy);
		if (fg_json_type(tags) != FG_JSON_OBJECT)
		{
			return fg_fail(error, DD_MALFORMED, "SEC taxonomy must be an object");
		}
		for (ni = 0; ni < fg_json_size(tags); ++ni)
		{
			const fg_json* payload;
			const fg_json* units;
			f.name = fg_json_key(tags, ni);
			payload = fg_json_get(tags, f.name);
			s = optional_text(payload, "label", &f.label, error);
			if (s == DD_OK)
			{
				s = optional_text(payload, "description", &f.description, error);
			}
			if (s != DD_OK)
			{
				return s;
			}
			units = get(payload, "units");
			if (fg_json_type(units) != FG_JSON_OBJECT)
			{
				return fg_fail(error, DD_MALFORMED, "SEC fact units must be an object");
			}
			for (ui = 0; ui < fg_json_size(units); ++ui)
			{
				const fg_json* entries;
				f.unit = fg_json_key(units, ui);
				entries = fg_json_get(units, f.unit);
				if (fg_json_type(entries) != FG_JSON_ARRAY)
				{
					return fg_fail(error, DD_MALFORMED, "SEC unit entries must be an array");
				}
				for (ri = 0; ri < fg_json_size(entries); ++ri)
				{
					s = company_fact(&f, fg_json_at(entries, ri), callback, user, error);
					if (s != DD_OK)
					{
						return s;
					}
				}
			}
		}
	}
	return DD_OK;
}
