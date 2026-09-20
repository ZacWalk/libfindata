/* fg_positioning.c - the CFTC's Traders in Financial Futures and FINRA's margin statistics, from CSV or TSV.
   SPDX-License-Identifier: MIT */

#include "fg_sources.h"

#include "fg_base.h"
#include "fg_source_utils.h"

enum
{
	CFTC_COLUMNS = 9,     /* the named columns read */
	CFTC_REQUIRED = 3,    /* the first of them, which must be there */
	CFTC_PARTICIPANTS = 6 /* the rest: the participant fields */
};

static const dd_string cftc_names[CFTC_COLUMNS] = {DD_STR("Market_and_Exchange_Names"),
                                                   DD_STR("Report_Date_as_YYYY-MM-DD"),
                                                   DD_STR("Open_Interest_All"),
                                                   DD_STR("Dealer_Positions_Long_All"),
                                                   DD_STR("Dealer_Positions_Short_All"),
                                                   DD_STR("Asset_Mgr_Positions_Long_All"),
                                                   DD_STR("Asset_Mgr_Positions_Short_All"),
                                                   DD_STR("Lev_Money_Positions_Long_All"),
                                                   DD_STR("Lev_Money_Positions_Short_All")};

/* One parse: what row 0 resolved, and where the records go. */
typedef struct positioning_reader
{
	const fg_positioning_options* options;
	dd_arena* scratch;
	fg_cftc_callback cftc; /* null for FINRA */
	fg_finra_callback finra;
	void* user;
	size_t columns[CFTC_COLUMNS]; /* SIZE_MAX for a column the header lacks */
	size_t month_column;
	size_t debit_column;
	size_t known_column; /* SIZE_MAX for none */
	size_t width;
	bool header; /* row 0 has been read */
} positioning_reader;

/* A number with optional thousands separators - groups of three after a first of one to three digits - and an
   optional decimal part, into clean without its separators. */
static dd_status grouped_number(dd_string text, dd_memory_file* clean, dd_error* error)
{
	size_t i;
	size_t integer_end = 0;
	size_t first_comma = SIZE_MAX;
	size_t group = 0;
	text = fg_s_trim(text);
	while (integer_end < text.len && text.p[integer_end] != '.')
	{
		integer_end += 1;
	}
	for (i = 0; i < integer_end; ++i)
	{
		uint8_t c = text.p[i];
		if (c == ',')
		{
			if ((first_comma == SIZE_MAX && (group < 1 || group > 3)) || (first_comma != SIZE_MAX && group != 3))
			{
				return fg_fail(error, DD_MALFORMED, "Invalid grouped source number");
			}
			first_comma = i;
			group = 0;
		}
		else if (c < '0' || c > '9')
		{
			return fg_fail(error, DD_MALFORMED, "Invalid positioning number");
		}
		else
		{
			group += 1;
		}
	}
	if (first_comma != SIZE_MAX && group != 3)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid grouped source number");
	}
	if (group == 0)
	{
		return fg_fail(error, DD_MALFORMED, "Missing positioning number");
	}
	for (i = 0; i < text.len; ++i)
	{
		uint8_t c = text.p[i];
		dd_status s;
		if (i > integer_end && (c < '0' || c > '9'))
		{
			return fg_fail(error, DD_MALFORMED, "Invalid positioning decimal");
		}
		if (c == ',')
		{
			continue;
		}
		s = fg_put_byte(clean, c, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	return DD_OK;
}

/* A grouped count; its digits in scratch, which the CSV parse restores after the record. */
static dd_status count_number(positioning_reader* r, dd_string text, uint64_t* out, dd_error* error)
{
	dd_memory_file clean;
	dd_status s;
	dd_memory_file_growable(&clean, r->scratch);
	s = grouped_number(text, &clean, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (fg_number_u64(fg_text(&clean), out, NULL) != DD_OK)
	{
		return fg_fail(error, DD_MALFORMED, "Invalid positioning count");
	}
	return DD_OK;
}

static bool contains(dd_string text, dd_string needle)
{
	size_t i;
	if (needle.len == 0)
	{
		return true;
	}
	for (i = 0; i + needle.len <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

/* A row's known time: its known-date column when that is filled, else the snapshot time when there is one. */
static dd_status known_time(const positioning_reader* r, dd_view_string fields, bool* present, int64_t* out,
                            dd_error* error)
{
	dd_string date = dd_string_make(NULL, 0);
	if (r->known_column != SIZE_MAX)
	{
		date = fg_s_trim(fields.p[r->known_column]);
	}
	if (date.len != 0)
	{
		*present = true;
		return fg_s_date(date, out, error);
	}
	*present = r->options->has_known_at;
	if (*present)
	{
		*out = r->options->known_at;
	}
	return DD_OK;
}

static dd_status finra_columns(positioning_reader* r, dd_view_string header, dd_error* error)
{
	size_t i;
	r->month_column = SIZE_MAX;
	r->debit_column = SIZE_MAX;
	for (i = 0; i < header.len; ++i)
	{
		dd_string name = header.p[i];
		size_t* column = NULL;
		if (fg_ascii_iequal(name, "month"))
		{
			column = &r->month_column;
		}
		else if (fg_ascii_iequal(name, "debit_balances") || fg_ascii_iequal(name, "debit balances") ||
		         fg_ascii_iequal(name, "debit balances in millions"))
		{
			column = &r->debit_column;
		}
		if (column != NULL)
		{
			if (*column != SIZE_MAX)
			{
				return fg_fail(error, DD_MALFORMED, "Ambiguous FINRA month or debit balances column");
			}
			*column = i;
		}
	}
	if (r->month_column == SIZE_MAX || r->debit_column == SIZE_MAX)
	{
		return fg_fail(error, DD_MALFORMED, "FINRA requires month and debit_balances columns");
	}
	return DD_OK;
}

/* Row 0: its names trimmed and checked in scratch, and the columns found. */
static dd_status header_row(positioning_reader* r, dd_view_string fields, dd_error* error)
{
	dd_string* trimmed;
	dd_view_string names;
	dd_view_string header;
	size_t i;
	dd_status s;
	if (fields.len < 2)
	{
		return fg_fail(error, DD_MALFORMED, "Positioning header has too few columns");
	}
	trimmed = (dd_string*)dd_arena_array(r->scratch, fields.len, sizeof(dd_string), 8);
	if (trimmed == NULL)
	{
		return fg_fail(error, fg_arena_refusal(r->scratch), "Positioning header allocation failed");
	}
	for (i = 0; i < fields.len; ++i)
	{
		trimmed[i] = fg_s_trim(fields.p[i]);
	}
	names.p = trimmed;
	names.len = fields.len;
	s = fg_csv_header_copy(names, r->scratch, &header, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (r->cftc == NULL)
	{
		s = finra_columns(r, header, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	else
	{
		for (i = 0; i < CFTC_COLUMNS; ++i)
		{
			r->columns[i] = SIZE_MAX;
			if (fg_csv_column(header, cftc_names[i], &r->columns[i], NULL) != DD_OK && i < CFTC_REQUIRED)
			{
				return fg_fail(error, DD_MALFORMED, "Missing required CFTC column");
			}
		}
	}
	r->known_column = SIZE_MAX;
	if (r->options->known_date_column.len != 0 &&
	    fg_csv_column(header, r->options->known_date_column, &r->known_column, NULL) != DD_OK)
	{
		return fg_fail(error, DD_MALFORMED, "Missing requested positioning known-date column");
	}
	r->header = true;
	r->width = fields.len;
	return DD_OK;
}

static dd_status cftc_row(positioning_reader* r, dd_view_string fields, dd_error* error)
{
	fg_cftc_record record;
	uint64_t* values[CFTC_PARTICIPANTS];
	size_t i;
	dd_status s;
	memset(&record, 0, sizeof record);
	values[0] = &record.dealer_long;
	values[1] = &record.dealer_short;
	values[2] = &record.asset_mgr_long;
	values[3] = &record.asset_mgr_short;
	values[4] = &record.lev_money_long;
	values[5] = &record.lev_money_short;
	record.market = fg_s_trim(fields.p[r->columns[0]]);
	if (record.market.len == 0)
	{
		return fg_fail(error, DD_MALFORMED, "Missing CFTC market");
	}
	if (!contains(record.market, r->options->market_contains))
	{
		return DD_OK;
	}
	s = fg_s_date(fg_s_trim(fields.p[r->columns[1]]), &record.report_date, error);
	if (s == DD_OK)
	{
		s = count_number(r, fields.p[r->columns[2]], &record.open_interest, error);
	}
	if (s == DD_OK)
	{
		s = known_time(r, fields, &record.has_knowledge_time, &record.knowledge_time, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (record.has_knowledge_time && record.knowledge_time < record.report_date)
	{
		return fg_fail(error, DD_MALFORMED, "CFTC knowledge time precedes report date");
	}
	for (i = 0; i < CFTC_PARTICIPANTS; ++i)
	{
		size_t column = r->columns[CFTC_REQUIRED + i];
		if (column != SIZE_MAX && fg_s_trim(fields.p[column]).len != 0)
		{
			s = count_number(r, fields.p[column], values[i], error);
			if (s != DD_OK)
			{
				return s;
			}
			record.present |= (uint32_t)1 << i;
		}
	}
	return r->cftc(r->user, &record, error);
}

static dd_status finra_row(positioning_reader* r, dd_view_string fields, dd_error* error)
{
	fg_finra_record record;
	dd_string month = fg_s_trim(fields.p[r->month_column]);
	uint8_t date[10];
	dd_status s;
	memset(&record, 0, sizeof record);
	if (month.len == 7)
	{
		memcpy(date, month.p, 7);
		date[7] = '-';
		date[8] = '0';
		date[9] = '1';
		month = dd_string_make(date, sizeof date);
	}
	s = fg_s_date(month, &record.month_date, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (month.p[8] != '0' || month.p[9] != '1')
	{
		return fg_fail(error, DD_MALFORMED, "FINRA month must start on day 01");
	}
	record.debit_text = fields.p[r->debit_column];
	record.has_debit_balances = fg_s_trim(record.debit_text).len != 0;
	if (record.has_debit_balances)
	{
		dd_memory_file clean;
		dd_memory_file_growable(&clean, r->scratch);
		s = grouped_number(record.debit_text, &clean, error);
		if (s == DD_OK)
		{
			s = fg_s_decimal(fg_text(&clean), &record.debit_balances, error);
		}
	}
	if (s == DD_OK)
	{
		s = known_time(r, fields, &record.has_knowledge_time, &record.knowledge_time, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (record.has_knowledge_time && record.knowledge_time < record.month_date)
	{
		return fg_fail(error, DD_MALFORMED, "FINRA knowledge time precedes month date");
	}
	return r->finra(r->user, &record, error);
}

static dd_status positioning_row(void* user, dd_view_string fields, size_t row_index, dd_error* error)
{
	positioning_reader* r = (positioning_reader*)user;
	if (row_index == 0)
	{
		return header_row(r, fields, error);
	}
	if (fields.len != r->width)
	{
		return fg_fail(error, DD_MALFORMED, "Positioning row width differs from header");
	}
	return r->cftc != NULL ? cftc_row(r, fields, error) : finra_row(r, fields, error);
}

/* TSV as CSV, its delimiters and escaping alone adapted: fg_csv_parse still checks the UTF-8 and the grammar, decodes
   quoted fields and hands out the rows. */
static dd_status tsv_to_csv(dd_string input, dd_memory_file* csv, dd_error* error)
{
	size_t i = 0;
	bool start = true;
	bool quoted = false;
	bool plain = false;
	bool closed = false;
	dd_status s = DD_OK;
	if (input.len >= 3 && input.p[0] == 0xef && input.p[1] == 0xbb && input.p[2] == 0xbf)
	{
		i = 3;
	}
	for (; i < input.len && s == DD_OK; ++i)
	{
		uint8_t ch = input.p[i];
		if (start)
		{
			start = false;
			closed = false;
			if (ch == '"')
			{
				quoted = true;
				s = fg_put_byte(csv, ch, error);
				continue;
			}
			/* A truly blank physical row is kept for the CSV parser to skip. */
			if (ch == '\r' || ch == '\n')
			{
				s = fg_put_byte(csv, ch, error);
				start = true;
				continue;
			}
			plain = true;
			s = fg_put_byte(csv, '"', error);
			if (s != DD_OK)
			{
				continue;
			}
		}
		if (quoted)
		{
			s = fg_put_byte(csv, ch, error);
			if (s == DD_OK && ch == '"')
			{
				if (i + 1 < input.len && input.p[i + 1] == '"')
				{
					s = fg_put_byte(csv, '"', error);
					i += 1;
				}
				else
				{
					quoted = false;
					closed = true;
				}
			}
		}
		else if (ch == '\t' || ch == '\r' || ch == '\n')
		{
			if (plain)
			{
				s = fg_put_byte(csv, '"', error);
				plain = false;
			}
			if (s == DD_OK)
			{
				s = fg_put_byte(csv, ch == '\t' ? (uint8_t)',' : ch, error);
			}
			start = true;
			closed = false;
		}
		else if (closed || ch == '"')
		{
			s = fg_fail(error, DD_MALFORMED, "Malformed TSV quoting");
		}
		else
		{
			s = fg_put_byte(csv, ch, error);
		}
	}
	if (s == DD_OK && plain)
	{
		s = fg_put_byte(csv, '"', error);
	}
	if (s == DD_OK && quoted)
	{
		s = fg_fail(error, DD_MALFORMED, "Unterminated TSV quote");
	}
	return s;
}

static bool valid_options(const fg_positioning_options* o)
{
	return o == NULL || ((o->delimiter == FG_DELIMITER_COMMA || o->delimiter == FG_DELIMITER_TAB) &&
	                     fg_s_valid(o->known_date_column, false) && fg_s_valid(o->market_contains, false));
}

static dd_status positioning_parse(dd_string text, const fg_positioning_options* options, dd_arena* scratch,
                                   positioning_reader* reader, dd_error* error)
{
	fg_positioning_options defaults;
	dd_string prefix;
	dd_memory_file csv;
	dd_arena_mark mark;
	dd_status s = DD_OK;
	memset(&defaults, 0, sizeof defaults);
	defaults.delimiter = FG_DELIMITER_COMMA;
	if (options == NULL)
	{
		options = &defaults;
	}
	if ((text.p == NULL && text.len != 0) || scratch == NULL || !valid_options(options))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid positioning options");
	}
	prefix = text;
	if (prefix.len >= 3 && memcmp(prefix.p, "\xef\xbb\xbf", 3) == 0)
	{
		prefix = fg_slice(prefix, 3, prefix.len);
	}
	prefix = fg_s_trim(prefix);
	if ((prefix.len != 0 && prefix.p[0] == '<') || (prefix.len >= 4 && memcmp(prefix.p, "PK\x03\x04", 4) == 0))
	{
		return fg_fail(error, DD_MALFORMED, "Positioning input must be plain CSV or TSV, not HTML or ZIP");
	}
	reader->options = options;
	reader->scratch = scratch;
	mark = dd_arena_save(scratch);
	if (options->delimiter == FG_DELIMITER_TAB)
	{
		dd_memory_file_growable(&csv, scratch);
		s = tsv_to_csv(text, &csv, error);
		text = fg_text(&csv);
	}
	if (s == DD_OK)
	{
		s = fg_csv_parse(text, scratch, positioning_row, reader, error);
	}
	if (s == DD_OK && !reader->header)
	{
		s = fg_fail(error, DD_MALFORMED, "Missing positioning header");
	}
	dd_arena_restore(scratch, mark);
	return s;
}

static void reader_init(positioning_reader* r, fg_cftc_callback cftc, fg_finra_callback finra, void* user)
{
	memset(r, 0, sizeof *r);
	r->cftc = cftc;
	r->finra = finra;
	r->user = user;
	r->known_column = SIZE_MAX;
}

dd_status fg_cftc_parse(dd_string text, const fg_positioning_options* options, dd_arena* scratch,
                        fg_cftc_callback callback, void* user, dd_error* error)
{
	positioning_reader r;
	if (callback == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing CFTC callback");
	}
	reader_init(&r, callback, NULL, user);
	return positioning_parse(text, options, scratch, &r, error);
}

dd_status fg_finra_parse(dd_string text, const fg_positioning_options* options, dd_arena* scratch,
                         fg_finra_callback callback, void* user, dd_error* error)
{
	positioning_reader r;
	if (callback == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing FINRA callback");
	}
	reader_init(&r, NULL, callback, user);
	return positioning_parse(text, options, scratch, &r, error);
}

/* An https URL with a host and no credentials, backslash, space or escape in its authority. */
static bool public_url(dd_string url)
{
	size_t end = 8;
	if (!fg_s_valid(url, true) || url.len <= 8 || memcmp(url.p, "https://", 8) != 0)
	{
		return false;
	}
	while (end < url.len && url.p[end] != '/' && url.p[end] != '?' && url.p[end] != '#')
	{
		uint8_t c = url.p[end];
		if (c == '@' || c == '\\' || c == ' ' || c == '%')
		{
			return false;
		}
		end += 1;
	}
	return end > 8;
}

/* GETs url into scratch and parses its body, failure's words replaced with failure when the request fails. */
static dd_status positioning_fetch(fg_client* client, dd_string url, const fg_positioning_options* options,
                                   dd_arena* scratch, positioning_reader* reader, const char* failure, dd_error* error)
{
	fg_response response;
	fg_header_list headers;
	dd_arena_mark mark = dd_arena_save(scratch);
	dd_status s;
	headers.p = NULL;
	headers.len = 0;
	s = fg_get(client, url, headers, scratch, &response, error);
	if (s == DD_OK)
	{
		s = positioning_parse(fg_text(&response.body), options, scratch, reader, error);
	}
	else
	{
		/* s is kept and returned: only the words change, for the transport's may hold the URL. */
		(void)fg_s_redact(error, s, failure);
	}
	dd_arena_restore(scratch, mark);
	return s;
}

dd_status fg_cftc_fetch(fg_client* client, dd_string url, const fg_positioning_options* options, dd_arena* scratch,
                        fg_cftc_callback callback, void* user, dd_error* error)
{
	positioning_reader r;
	if (client == NULL || callback == NULL || scratch == NULL || !public_url(url) || !valid_options(options))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid CFTC fetch options");
	}
	reader_init(&r, callback, NULL, user);
	return positioning_fetch(client, url, options, scratch, &r, "CFTC public fetch failed", error);
}

dd_status fg_finra_fetch(fg_client* client, dd_string url, const fg_positioning_options* options, dd_arena* scratch,
                         fg_finra_callback callback, void* user, dd_error* error)
{
	positioning_reader r;
	if (client == NULL || callback == NULL || scratch == NULL || !public_url(url) || !valid_options(options))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid FINRA fetch options");
	}
	reader_init(&r, NULL, callback, user);
	return positioning_fetch(client, url, options, scratch, &r, "FINRA public fetch failed", error);
}
