/* fg_fred.c - FRED's observations of a series, page by page.
   SPDX-License-Identifier: MIT */

#include "fg_sources.h"

#include "fg_base.h"
#include "fg_source_utils.h"

enum
{
	FRED_PAGE = 100000, /* the most observations FRED gives a page */
	FRED_PAGES = 5000,  /* the most pages one call follows */
	FRED_OUTPUT_LATEST = 1,
	FRED_OUTPUT_FIRST = 4
};

static const char fred_base[] =
	"https://api.stlouisfed.org/fred/series/observations?file_type=json&limit=100000&sort_order=asc";
static const char fred_first_window[] = "&realtime_start=1776-07-04&realtime_end=9999-12-31";

typedef struct fred_state
{
	fg_client* client;
	const fg_fred_options* options;
	dd_arena* scratch;
	fg_fred_callback callback;
	void* user;
	dd_string base; /* the URL without its offset */
	int64_t start;
	int64_t end;
	int64_t previous_date;
	uint64_t offset;
	uint64_t total;
	uint64_t expected;
	uint64_t output_type;
	size_t pages;
	bool has_previous_date;
} fred_state;

static bool options_valid(const fg_fred_options* o)
{
	return fg_s_valid(o->series_id, true) && fg_s_valid(o->api_key, true) && fg_s_valid(o->observation_start, false) &&
	       fg_s_valid(o->observation_end, false) &&
	       (o->vintage == FG_FRED_FIRST_RELEASE || o->vintage == FG_FRED_LATEST);
}

static dd_status base_url(const fg_fred_options* o, uint64_t output_type, dd_memory_file* url, dd_error* error)
{
	dd_status s = fg_put_cstr(url, fred_base, error);
	if (s == DD_OK)
	{
		s = fg_s_query(url, "series_id", o->series_id, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_query(url, "api_key", o->api_key, error);
	}
	if (s == DD_OK && o->observation_start.len != 0)
	{
		s = fg_s_query(url, "observation_start", o->observation_start, error);
	}
	if (s == DD_OK && o->observation_end.len != 0)
	{
		s = fg_s_query(url, "observation_end", o->observation_end, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_uquery(url, "output_type", output_type, error);
	}
	if (s == DD_OK && output_type == FRED_OUTPUT_FIRST)
	{
		s = fg_put_cstr(url, fred_first_window, error);
	}
	return s;
}

static dd_status observation(fred_state* state, const fg_json* row, dd_error* error)
{
	fg_fred_observation record;
	dd_string date;
	dd_status s;
	memset(&record, 0, sizeof record);
	record.series_id = state->options->series_id;
	s = fg_s_string(row, "date", false, &date, error);
	if (s == DD_OK)
	{
		s = fg_s_date(date, &record.observation_date, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_string(row, "realtime_start", false, &date, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_date(date, &record.realtime_start, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_string(row, "realtime_end", false, &date, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_date(date, &record.realtime_end, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	if (record.realtime_end < record.realtime_start || record.observation_date < state->start ||
	    record.observation_date > state->end)
	{
		return fg_fail(error, DD_MALFORMED, "FRED observation date outside requested window");
	}
	if (state->has_previous_date && record.observation_date <= state->previous_date)
	{
		return fg_fail(error, DD_MALFORMED, "FRED observation dates must be strictly increasing");
	}
	s = fg_s_string(row, "value", false, &record.value_text, error);
	if (s != DD_OK)
	{
		return s;
	}
	record.has_value = !fg_s_equal(record.value_text, ".");
	if (record.has_value)
	{
		s = fg_s_decimal(record.value_text, &record.value, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	record.is_first_release = state->output_type == FRED_OUTPUT_FIRST;
	record.has_knowledge_time = record.is_first_release;
	if (record.has_knowledge_time)
	{
		record.knowledge_time = record.realtime_start;
	}
	state->previous_date = record.observation_date;
	state->has_previous_date = true;
	return state->callback(state->user, &record, error);
}

/* The page at state->offset, in scratch, which the caller restores. */
static dd_status page(fred_state* state, dd_error* error)
{
	fg_header accept;
	fg_header_list headers;
	dd_memory_file url;
	fg_json* root = NULL;
	const fg_json* rows;
	uint64_t output_type = 0;
	uint64_t got_offset = 0;
	uint64_t limit = 0;
	size_t i;
	size_t n;
	dd_status s;
	state->pages += 1;
	if (state->pages > FRED_PAGES)
	{
		return fg_fail(error, DD_LIMIT, "FRED page limit exceeded");
	}
	accept.name = dd_string_cstr("Accept");
	accept.value = dd_string_cstr("application/json");
	headers.p = &accept;
	headers.len = 1;
	dd_memory_file_growable(&url, state->scratch);
	s = fg_put_string(&url, state->base, error);
	if (s == DD_OK)
	{
		s = fg_s_uquery(&url, "offset", state->offset, error);
	}
	if (s == DD_OK)
	{
		s = fg_s_fetch(state->client, fg_text(&url), headers, state->scratch, state->scratch, &root, error);
	}
	if (s != DD_OK)
	{
		return s;
	}
	rows = fg_s_get(root, "observations");
	if (fg_json_u64(fg_s_get(root, "output_type"), &output_type, NULL) != DD_OK || output_type != state->output_type)
	{
		return fg_fail(error, DD_MALFORMED, "FRED response output_type does not match the requested vintage");
	}
	if (fg_json_type(root) != FG_JSON_OBJECT || fg_json_type(rows) != FG_JSON_ARRAY ||
	    fg_json_u64(fg_s_get(root, "count"), &state->total, NULL) != DD_OK ||
	    fg_json_u64(fg_s_get(root, "offset"), &got_offset, NULL) != DD_OK ||
	    fg_json_u64(fg_s_get(root, "limit"), &limit, NULL) != DD_OK || got_offset != state->offset || limit == 0 ||
	    limit > FRED_PAGE || (state->offset != 0 && state->total != state->expected))
	{
		return fg_fail(error, DD_MALFORMED, "Invalid FRED pagination metadata");
	}
	n = fg_json_size(rows);
	state->expected = state->total;
	if (state->total < state->offset || (uint64_t)n > limit || (uint64_t)n > state->total - state->offset ||
	    (n == 0 && state->total != state->offset))
	{
		return fg_fail(error, DD_MALFORMED, "Inconsistent FRED observation count");
	}
	for (i = 0; i < n && s == DD_OK; ++i)
	{
		s = observation(state, fg_json_at(rows, i), error);
	}
	if (s == DD_OK)
	{
		state->offset += (uint64_t)n;
	}
	return s;
}

dd_status fg_fred_observations(fg_client* client, const fg_fred_options* options, dd_arena* scratch,
                               fg_fred_callback callback, void* user, dd_error* error)
{
	fred_state state;
	dd_memory_file base;
	dd_arena_mark mark;
	dd_status s;
	if (client == NULL || options == NULL || scratch == NULL || callback == NULL || !options_valid(options))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid FRED options");
	}
	memset(&state, 0, sizeof state);
	state.client = client;
	state.options = options;
	state.scratch = scratch;
	state.callback = callback;
	state.user = user;
	state.start = INT64_MIN;
	state.end = INT64_MAX;
	state.output_type = options->vintage == FG_FRED_FIRST_RELEASE ? FRED_OUTPUT_FIRST : FRED_OUTPUT_LATEST;
	if ((options->observation_start.len != 0 && fg_s_date(options->observation_start, &state.start, NULL) != DD_OK) ||
	    (options->observation_end.len != 0 && fg_s_date(options->observation_end, &state.end, NULL) != DD_OK) ||
	    state.start > state.end)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid FRED observation window");
	}
	mark = dd_arena_save(scratch);
	dd_memory_file_growable(&base, scratch);
	s = base_url(options, state.output_type, &base, error);
	state.base = fg_text(&base);
	while (s == DD_OK)
	{
		dd_arena_mark page_mark = dd_arena_save(scratch);
		s = page(&state, error);
		dd_arena_restore(scratch, page_mark);
		if (state.offset >= state.total)
		{
			break;
		}
	}
	dd_arena_restore(scratch, mark);
	return s;
}
