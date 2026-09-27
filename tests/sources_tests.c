/* sources_tests.c - FRED's observations over a replay that checks each URL's query, the CFTC's and FINRA's
   positioning files from fixtures and over fetches, their edges, and the helpers sources share.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

#include "fg_source_utils.h"
#include "fg_sources.h"

static const int64_t jan1 = INT64_C(1672531200);

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

/* One request a mock expects: substrings its URL must hold and one it must not, and the response. */
typedef struct step
{
	const char* url;
	const char* query;
	const char* query2;
	const char* query3;
	const char* forbidden;
	const char* fixture; /* in sources/, or null for body */
	const char* body;
	const char* headers;
	int32_t status; /* 0: 200 */
} step;

typedef struct mock
{
	dd_test* t;
	const step* steps;
	size_t count;
	size_t cursor;
} mock;

static bool header_value(const fg_request* r, const char* name)
{
	size_t i;
	for (i = 0; i < r->headers.len; ++i)
	{
		if (fg_test_is(r->headers.p[i].name, name) && r->headers.p[i].value.len != 0)
		{
			return true;
		}
	}
	return false;
}

static dd_status replay(void* ctx, const fg_request* r, fg_response* out, dd_error* e)
{
	mock* m = (mock*)ctx;
	const step* s;
	char name[256];
	dd_string body;
	dd_status status;
	if (!DD_EXPECT(m->t, m->cursor < m->count))
	{
		return dd_fail(e, DD_IO, text("Unexpected request"));
	}
	s = &m->steps[m->cursor];
	m->cursor += 1;
	DD_EXPECT(m->t, fg_test_contains(r->url, s->url));
	DD_EXPECT(m->t, s->query == NULL || fg_test_contains(r->url, s->query));
	DD_EXPECT(m->t, s->query2 == NULL || fg_test_contains(r->url, s->query2));
	DD_EXPECT(m->t, s->query3 == NULL || fg_test_contains(r->url, s->query3));
	DD_EXPECT(m->t, s->forbidden == NULL || !fg_test_contains(r->url, s->forbidden));
	DD_EXPECT(m->t, !header_value(r, "Authorization") && !header_value(r, "Cookie"));
	if (s->fixture != NULL)
	{
		(void)snprintf(name, sizeof name, "sources/%s", s->fixture);
		body = fg_test_text(m->t, name);
	}
	else
	{
		body = text(s->body);
	}
	out->http_status = s->status != 0 ? s->status : 200;
	status = dd_memory_file_write_at(&out->body, 0, dd_string_bytes(body));
	if (status == DD_OK)
	{
		status = dd_memory_file_write_at(&out->headers, 0, dd_string_bytes(text(s->headers)));
	}
	return status == DD_OK ? DD_OK : dd_fail(e, status, text("Replay write failed"));
}

typedef struct session
{
	mock m;
	fg_transport transport;
	fg_client* client;
	dd_arena scratch;
} session;

static bool session_open(dd_test* t, session* s, const step* steps, size_t count)
{
	fg_client_config config;
	memset(s, 0, sizeof *s);
	s->m.t = t;
	s->m.steps = steps;
	s->m.count = count;
	s->transport.get = replay;
	s->transport.ctx = &s->m;
	memset(&config, 0, sizeof config);
	config.transport = &s->transport;
	config.clock = fg_test_still_clock();
	config.user_agent = text("sources-tests offline");
	fg_test_arena(t, &s->scratch);
	return DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &s->client, NULL));
}

/* Every step was asked for, and the scratch is back where it started. */
static void session_close(dd_test* t, session* s)
{
	DD_EXPECT_EQ_U64(t, s->m.count, s->m.cursor);
	DD_EXPECT_EQ_U64(t, 0, s->scratch.used);
	fg_client_destroy(s->client, t->alloc);
	dd_arena_free(&s->scratch);
}

/* ---- FRED --------------------------------------------------------------------------------------------------- */

typedef struct fred_result
{
	dd_test* t;
	size_t n;
	fg_fred_observation records[8];
} fred_result;

static dd_status fred_record(void* user, const fg_fred_observation* r, dd_error* e)
{
	fred_result* out = (fred_result*)user;
	(void)e;
	if (!DD_EXPECT(out->t, out->n < 8))
	{
		return DD_LIMIT;
	}
	out->records[out->n] = *r;
	out->n += 1;
	if (r->has_value)
	{
		DD_EXPECT(out->t, r->value_text.len > 0);
	}
	return DD_OK;
}

static fg_fred_options fred_options(void)
{
	fg_fred_options o;
	memset(&o, 0, sizeof o);
	o.series_id = text("JTS JOL&");
	o.api_key = text("k/+ &=\xc3\xa9");
	return o;
}

static void fred_reset(fred_result* r, dd_test* t)
{
	memset(r, 0, sizeof *r);
	r->t = t;
}

static void sources_fred(dd_test* t)
{
	static const step first[] = {{"https://api.stlouisfed.org/fred/series/observations?", "output_type=4",
	                              "api_key=k%2F%2B%20%26%3D%C3%A9", "series_id=JTS%20JOL%26", NULL, "fred_first_1.json",
	                              NULL, NULL, 0},
	                             {"realtime_start=1776-07-04&realtime_end=9999-12-31", "offset=2", "limit=100000", NULL,
	                              NULL, "fred_first_2.json", NULL, NULL, 0}};
	static const step latest[] = {
		{"output_type=1", NULL, NULL, NULL, "output_type=4", "fred_latest.json", NULL, NULL, 0}};
	static const char* const bad_second[] =
		{"{\"output_type\":1,\"count\":3,\"offset\":2,\"limit\":100000,\"observations\":[{\"date\":\"2023-03-01\","
	     "\"realtime_start\":\"2026-01-01\",\"realtime_end\":\"2026-01-01\",\"value\":\"12\"}]}",
	     "{\"output_type\":4,\"count\":3,\"offset\":2,\"limit\":100000,\"observations\":[{\"date\":\"2023-01-01\","
	     "\"realtime_start\":\"2023-05-02\",\"realtime_end\":\"9999-12-31\",\"value\":\"12\"}]}",
	     "{\"output_type\":4,\"count\":3,\"offset\":2,\"limit\":100000,\"observations\":[{\"date\":\"2023-02-01\","
	     "\"realtime_start\":\"2023-05-02\",\"realtime_end\":\"9999-12-31\",\"value\":\"12\"}]}"};
	static const char* const bad[] = {
		"{}",
		"{\"count\":0,\"offset\":0,\"limit\":100000,\"observations\":[]}",
		"{\"output_type\":4,\"count\":1,\"offset\":0,\"limit\":100000,\"observations\":[]}",
		"{\"output_type\":4,\"count\":1,\"offset\":1,\"limit\":100000,\"observations\":[]}",
		"{\"output_type\":4,\"count\":1,\"offset\":0,\"limit\":0,\"observations\":[]}",
		"{\"output_type\":4,\"count\":1,\"offset\":0,\"limit\":100000,\"observations\":[{\"date\":\"2023-02-29\",\"realtime_start\":"
		"\"2023-03-08\",\"realtime_end\":\"9999-12-31\",\"value\":\"10824\"}]}",
		"{\"output_type\":4,\"count\":1,\"offset\":0,\"limit\":100000,\"observations\":[{\"date\":\"2023-01-01\",\"realtime_end\":"
		"\"9999-12-31\",\"value\":\"10824\"}]}",
		"{\"output_type\":4,\"count\":1,\"offset\":0,\"limit\":100000,\"observations\":[{\"date\":\"2023-01-01\",\"realtime_start\":"
		"\"2023-03-08\",\"realtime_end\":\"9999-12-31\",\"value\":\"10824oops\"}]}"};
	static const uint8_t nul_key[] = {'a', 0, 's', 'e', 'c', 'r', 'e', 't'};
	session s;
	fg_fred_options o = fred_options();
	fred_result initial;
	fred_result revised;
	dd_error e;
	step steps[2];
	size_t i;
	fred_reset(&initial, t);
	fred_reset(&revised, t);
	if (session_open(t, &s, first, 2))
	{
		DD_EXPECT_OK(t, fg_fred_observations(s.client, &o, &s.scratch, fred_record, &initial, &e));
		DD_EXPECT_EQ_U64(t, 3, initial.n);
		DD_EXPECT(t, initial.records[0].value == 10824);
		DD_EXPECT_EQ_I64(t, jan1, initial.records[0].observation_date);
		DD_EXPECT_EQ_I64(t, INT64_C(1678233600), initial.records[0].knowledge_time);
		DD_EXPECT(t, initial.records[0].has_knowledge_time && initial.records[0].is_first_release);
		DD_EXPECT(t, !initial.records[1].has_value);
		DD_EXPECT(t, initial.records[2].value == 9590.25);
		session_close(t, &s);
	}
	if (session_open(t, &s, latest, 1))
	{
		o.vintage = FG_FRED_LATEST;
		DD_EXPECT_OK(t, fg_fred_observations(s.client, &o, &s.scratch, fred_record, &revised, &e));
		DD_EXPECT(t, revised.n == 1 && revised.records[0].value == 10318);
		DD_EXPECT(t, revised.records[0].value != initial.records[0].value);
		DD_EXPECT(t, !revised.records[0].has_knowledge_time && !revised.records[0].is_first_release);
		session_close(t, &s);
	}
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		step one;
		memset(&one, 0, sizeof one);
		one.url = "output_type=4";
		one.body = bad[i];
		if (session_open(t, &s, &one, 1))
		{
			o = fred_options();
			fred_reset(&initial, t);
			DD_EXPECT_STATUS(t, DD_MALFORMED,
			                 fg_fred_observations(s.client, &o, &s.scratch, fred_record, &initial, &e));
			session_close(t, &s);
		}
	}
	steps[0] = first[0];
	memset(&steps[1], 0, sizeof steps[1]);
	steps[1].url = "offset=2";
	for (i = 0; i < sizeof bad_second / sizeof bad_second[0]; ++i)
	{
		steps[1].body = bad_second[i];
		if (session_open(t, &s, steps, 2))
		{
			o = fred_options();
			fred_reset(&initial, t);
			DD_EXPECT_STATUS(t, DD_MALFORMED,
			                 fg_fred_observations(s.client, &o, &s.scratch, fred_record, &initial, &e));
			DD_EXPECT_EQ_U64(t, 2, initial.n);
			session_close(t, &s);
		}
	}
	steps[1].status = 500;
	steps[1].body = "secret=xyz";
	if (session_open(t, &s, steps, 2))
	{
		o = fred_options();
		fred_reset(&initial, t);
		DD_EXPECT_STATUS(t, DD_REFUSED, fg_fred_observations(s.client, &o, &s.scratch, fred_record, &initial, &e));
		DD_EXPECT_EQ_U64(t, 2, initial.n);
		DD_EXPECT(t, strstr(e.text, "xyz") == NULL && fg_client_http_status(s.client) == 500);
		session_close(t, &s);
	}
	if (session_open(t, &s, NULL, 0))
	{
		o = fred_options();
		o.api_key = dd_string_make(nul_key, sizeof nul_key);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 fg_fred_observations(s.client, &o, &s.scratch, fred_record, &initial, &e));
		o = fred_options();
		o.observation_start = text("2023-02-30");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 fg_fred_observations(s.client, &o, &s.scratch, fred_record, &initial, &e));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_fred_observations(s.client, &o, NULL, fred_record, &initial, &e));
		session_close(t, &s);
	}
}

/* ---- Positioning -------------------------------------------------------------------------------------------- */

typedef struct cftc_result
{
	dd_test* t;
	size_t n;
	fg_cftc_record records[4];
} cftc_result;

typedef struct finra_result
{
	dd_test* t;
	size_t n;
	fg_finra_record records[4];
} finra_result;

static dd_status cftc_record(void* user, const fg_cftc_record* r, dd_error* e)
{
	cftc_result* out = (cftc_result*)user;
	(void)e;
	if (!DD_EXPECT(out->t, out->n < 4))
	{
		return DD_LIMIT;
	}
	out->records[out->n] = *r;
	out->n += 1;
	return DD_OK;
}

static dd_status finra_record(void* user, const fg_finra_record* r, dd_error* e)
{
	finra_result* out = (finra_result*)user;
	(void)e;
	if (!DD_EXPECT(out->t, out->n < 4))
	{
		return DD_LIMIT;
	}
	out->records[out->n] = *r;
	out->n += 1;
	return DD_OK;
}

static void cftc_reset(cftc_result* r, dd_test* t)
{
	memset(r, 0, sizeof *r);
	r->t = t;
}

static void finra_reset(finra_result* r, dd_test* t)
{
	memset(r, 0, sizeof *r);
	r->t = t;
}

static fg_positioning_options no_options(void)
{
	fg_positioning_options o;
	memset(&o, 0, sizeof o);
	o.delimiter = FG_DELIMITER_COMMA;
	return o;
}

static void sources_positioning(dd_test* t)
{
	static const char* const bad[] = {"",
	                                  "month,free_credit_balances\n2023-01,111\n",
	                                  "month,debit_balances,Debit balances\n2023-01,111,222\n",
	                                  "Month,Debit balances\n2023-13,1\n",
	                                  "Month,Debit balances\n2023-01-31,1\n",
	                                  "Month,Debit balances\n2023-01,\"12,34\"\n",
	                                  "Month,Debit balances\n2023-01,oops\n",
	                                  "Month,Debit balances\n2023-01,1,extra\n",
	                                  "Month,Debit balances\n\"2023-01,1\n",
	                                  "Month,Debit balances\n2023-01,-1\n",
	                                  "<html>Sorry, please enable cookies</html>",
	                                  "PK\x03\x04name,data"};
	static const step fetches[] = {{"https://public.example/cftc.csv", NULL, NULL, NULL, NULL, "cftc.csv", NULL, NULL,
	                                0},
	                               {"https://public.example/finra.tsv", NULL, NULL, NULL, NULL, "finra.tsv", NULL, NULL,
	                                0}};
	dd_string cftc = fg_test_text(t, "sources/cftc.csv");
	dd_string finra = fg_test_text(t, "sources/finra.csv");
	dd_string tsv = fg_test_text(t, "sources/finra.tsv");
	fg_positioning_options o = no_options();
	cftc_result cr;
	finra_result fr;
	dd_arena scratch;
	dd_error e;
	session s;
	size_t i;
	cftc_reset(&cr, t);
	finra_reset(&fr, t);
	fg_test_arena(t, &scratch);
	o.known_date_column = text("Published");
	o.market_contains = text("NASDAQ-100");
	DD_EXPECT_OK(t, fg_cftc_parse(cftc, &o, &scratch, cftc_record, &cr, &e));
	DD_EXPECT_EQ_U64(t, 2, cr.n);
	DD_EXPECT_EQ_U64(t, UINT64_C(9007199254740993), cr.records[0].open_interest);
	DD_EXPECT(t, cr.records[0].present == 63 && cr.records[1].present == 62);
	DD_EXPECT_EQ_I64(t, jan1 + 2 * 86400, cr.records[0].report_date);
	DD_EXPECT_EQ_I64(t, jan1 + 5 * 86400, cr.records[0].knowledge_time);
	DD_EXPECT(t, cr.records[0].has_knowledge_time && !cr.records[1].has_knowledge_time);
	DD_EXPECT_OK(t, fg_finra_parse(finra, &o, &scratch, finra_record, &fr, &e));
	DD_EXPECT_EQ_U64(t, 3, fr.n);
	DD_EXPECT(t, fr.records[0].debit_balances == 641236.5 && fr.records[0].month_date == jan1);
	DD_EXPECT(t, fr.records[0].has_knowledge_time && !fr.records[1].has_debit_balances);
	DD_EXPECT(t, !fr.records[2].has_knowledge_time);
	finra_reset(&fr, t);
	o.delimiter = FG_DELIMITER_TAB;
	DD_EXPECT_OK(t, fg_finra_parse(tsv, &o, &scratch, finra_record, &fr, &e));
	DD_EXPECT(t, fr.n == 2 && fr.records[0].debit_balances == 641236.5 && fr.records[1].debit_balances == 642000);
	finra_reset(&fr, t);
	DD_EXPECT_OK(t, fg_finra_parse(text("free_credit_balances,debit_balances,month\n111,222,2023-01\n"), NULL, &scratch,
	                               finra_record, &fr, &e));
	DD_EXPECT(t, fr.n == 1 && fr.records[0].debit_balances == 222 && fr.records[0].month_date == jan1);
	o = no_options();
	o.has_known_at = true;
	o.known_at = jan1 + 90 * 86400;
	cftc_reset(&cr, t);
	DD_EXPECT_OK(t, fg_cftc_parse(cftc, &o, &scratch, cftc_record, &cr, &e));
	DD_EXPECT(t, cr.n == 3 && cr.records[0].knowledge_time == o.known_at);
	cftc_reset(&cr, t);
	DD_EXPECT_OK(t, fg_cftc_parse(fg_test_text(t, "sources/cftc_service.csv"), NULL, &scratch, cftc_record, &cr, &e));
	DD_EXPECT(t, cr.n == 2 && cr.records[0].present == 63 && cr.records[1].present == 62);
	DD_EXPECT(t, cr.records[0].report_date == jan1 + 2 * 86400 && cr.records[0].open_interest == 1000);
	DD_EXPECT(t, cr.records[0].dealer_long == 100 && cr.records[0].dealer_short == 90);
	DD_EXPECT(t, cr.records[0].asset_mgr_long == 200 && cr.records[0].asset_mgr_short == 150);
	DD_EXPECT(t, cr.records[0].lev_money_long == 300 && cr.records[0].lev_money_short == 250);
	DD_EXPECT_STATUS(t, DD_MALFORMED,
	                 fg_cftc_parse(text("market_and_exchange_names,report_date_as_yyyy_mm_dd,open_interest_all\n"
	                                    "A,2023-01-03T12:00:00.000,1\n"),
	                               NULL, &scratch, cftc_record, &cr, &e));
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		finra_reset(&fr, t);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_finra_parse(text(bad[i]), NULL, &scratch, finra_record, &fr, &e));
	}
	cftc_reset(&cr, t);
	DD_EXPECT_STATUS(t, DD_MALFORMED,
	                 fg_cftc_parse(text("Market_and_Exchange_Names,Report_Date_as_YYYY-MM-DD\nA,2023-01-01\n"), NULL,
	                               &scratch, cftc_record, &cr, &e));
	DD_EXPECT_STATUS(
		t, DD_MALFORMED,
		fg_cftc_parse(text("Market_and_Exchange_Names,Report_Date_as_YYYY-MM-DD,Open_Interest_All\nA,2023-01-01,3x\n"),
	                  NULL, &scratch, cftc_record, &cr, &e));
	o = no_options();
	o.delimiter = FG_DELIMITER_TAB;
	finra_reset(&fr, t);
	DD_EXPECT_STATUS(t, DD_MALFORMED,
	                 fg_finra_parse(text("Month\tDebit balances\n2023-01\t\"12\"oops\n"), &o, &scratch, finra_record,
	                                &fr, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_finra_parse(finra, NULL, NULL, finra_record, &fr, &e));
	o.delimiter = (fg_delimiter)7;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_finra_parse(finra, &o, &scratch, finra_record, &fr, &e));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	if (session_open(t, &s, fetches, 2))
	{
		cftc_reset(&cr, t);
		finra_reset(&fr, t);
		DD_EXPECT_OK(t, fg_cftc_fetch(s.client, text("https://public.example/cftc.csv"), NULL, &s.scratch, cftc_record,
		                              &cr, &e));
		DD_EXPECT(t, cr.n == 3 && !cr.records[0].has_knowledge_time);
		o = no_options();
		o.delimiter = FG_DELIMITER_TAB;
		DD_EXPECT_OK(t, fg_finra_fetch(s.client, text("https://public.example/finra.tsv"), &o, &s.scratch, finra_record,
		                               &fr, &e));
		DD_EXPECT_EQ_U64(t, 2, fr.n);
		session_close(t, &s);
	}
	if (session_open(t, &s, NULL, 0))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 fg_cftc_fetch(s.client, text("https://secret@public.example/data"), NULL, &s.scratch,
		                               cftc_record, &cr, &e));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 fg_finra_fetch(s.client, text("http://public.example/data"), NULL, &s.scratch, finra_record,
		                                &fr, &e));
		session_close(t, &s);
	}
}

static void sources_edges(dd_test* t)
{
	static const char quoted_tsv[] =
		"Month\tDebit balances\tExtra\r\n2023-01\t\"1,234.5\"\t\"line one,\nline \"\"two\"\"\"\r\n";
	static const step response[] = {
		{"/observations?", "output_type=4", "observation_start=2023-01-01", "observation_end=2023-01-01", NULL, NULL,
	     "{\"output_type\":4,\"count\":1,\"offset\":0,\"limit\":100000,\"observations\":[{\"date\":\"2023-01-01\",\"realtime_start\":"
	     "\"2023-03-08\",\"realtime_end\":\"9999-12-31\",\"value\":\"-0.125\"}]}",
	     NULL, 0}};
	fg_fred_options fo = fred_options();
	fg_positioning_options o = no_options();
	fred_result fred;
	finra_result fr;
	cftc_result cr;
	dd_arena scratch;
	dd_error e;
	step failure;
	session s;
	fred_reset(&fred, t);
	finra_reset(&fr, t);
	cftc_reset(&cr, t);
	fo.observation_start = text("2023-01-01");
	fo.observation_end = text("2023-01-01");
	if (session_open(t, &s, response, 1))
	{
		DD_EXPECT_OK(t, fg_fred_observations(s.client, &fo, &s.scratch, fred_record, &fred, &e));
		DD_EXPECT(t, fred.n == 1 && fred.records[0].value == -0.125);
		session_close(t, &s);
	}
	fg_test_arena(t, &scratch);
	o.delimiter = FG_DELIMITER_TAB;
	DD_EXPECT_OK(t, fg_finra_parse(text(quoted_tsv), &o, &scratch, finra_record, &fr, &e));
	DD_EXPECT(t, fr.n == 1 && fr.records[0].debit_balances == 1234.5);
	o = no_options();
	o.known_date_column = text("Published");
	DD_EXPECT_STATUS(t, DD_MALFORMED,
	                 fg_finra_parse(text("Month,Debit balances,Published\n2023-01,100,2022-12-31\n"), &o, &scratch,
	                                finra_record, &fr, &e));
	DD_EXPECT_STATUS(t, DD_MALFORMED,
	                 fg_cftc_parse(text("Market_and_Exchange_Names,Report_Date_as_YYYY-MM-DD,Open_Interest_All,"
	                                    "Published\nA,2023-01-03,1,2023-01-02\n"),
	                               &o, &scratch, cftc_record, &cr, &e));
	dd_arena_free(&scratch);
	memset(&failure, 0, sizeof failure);
	failure.url = "https://public.example/data";
	failure.status = 404;
	failure.body = "Not found";
	if (session_open(t, &s, &failure, 1))
	{
		DD_EXPECT_STATUS(t, DD_REFUSED,
		                 fg_cftc_fetch(s.client, text("https://public.example/data"), NULL, &s.scratch, cftc_record,
		                               &cr, &e));
		DD_EXPECT_EQ_I64(t, 404, fg_client_http_status(s.client));
		session_close(t, &s);
	}
	failure.status = 302;
	failure.headers = "Location: https://other.example/data\r\n";
	if (session_open(t, &s, &failure, 1))
	{
		DD_EXPECT_STATUS(t, DD_REFUSED,
		                 fg_finra_fetch(s.client, text("https://public.example/data"), NULL, &s.scratch, finra_record,
		                                &fr, &e));
		session_close(t, &s);
	}
}

/* ---- Helpers ------------------------------------------------------------------------------------------------ */

static void sources_utils(dd_test* t)
{
	static const uint8_t nul[] = {'a', 0, 'b'};
	dd_memory_file url;
	dd_arena arena;
	dd_error e;
	fg_json* tree = NULL;
	fg_s_tokens tokens;
	dd_string next = dd_string_make(NULL, 0);
	int64_t timestamp = 0;
	uint32_t ns = 0;
	uint8_t formatted[FG_S_TIME_TEXT];
	fg_test_arena(t, &arena);
	DD_EXPECT_OK(t, fg_s_timestamp(text("2024-02-29T01:30:00.123456789+01:30"), &timestamp, &ns, &e));
	DD_EXPECT(t, timestamp == INT64_C(1709164800) && ns == 123456789);
	DD_EXPECT_OK(t, fg_s_format_time(timestamp, dd_slice_u8_make(formatted, sizeof formatted), false, &e));
	DD_EXPECT(t, strcmp((const char*)formatted, "2024-02-29T00:00:00Z") == 0);
	DD_EXPECT_OK(t, fg_s_format_time(timestamp, dd_slice_u8_make(formatted, sizeof formatted), true, &e));
	DD_EXPECT(t, strcmp((const char*)formatted, "2024-02-29") == 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, fg_s_format_time(timestamp, dd_slice_u8_make(formatted, 20), false, &e));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_timestamp(text("2023-02-29T00:00:00Z"), &timestamp, &ns, &e));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_timestamp(text("2024-02-29T00:00:00+24:00"), &timestamp, &ns, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_s_format_time(INT64_MAX, dd_slice_u8_make(formatted, sizeof formatted), false, &e));
	DD_EXPECT(t, !fg_s_valid(dd_string_make(nul, sizeof nul), true));
	DD_EXPECT(t, fg_s_iequal(text("Mixed"), text("mIXED")));
	dd_memory_file_growable(&url, &arena);
	DD_EXPECT_OK(t, fg_test_put(&url, "https://example.test/?fixed=1"));
	DD_EXPECT_OK(t, fg_s_query(&url, "value", text("a/+&"), &e));
	DD_EXPECT_STR(t, "https://example.test/?fixed=1&value=a%2F%2B%26", dd_string_make(url.p, url.len));
	fg_s_tokens_init(&tokens, &arena);
	if (DD_EXPECT_OK(t, fg_json_parse(text("{\"next_page_token\":\"a/+&\"}"), &arena, &tree, &e)))
	{
		DD_EXPECT_OK(t, fg_s_next(tree, &tokens, &next, &e));
		DD_EXPECT_STR(t, "a/+&", next);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_next(tree, &tokens, &next, &e));
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("{\"next_page_token\":null}"), &arena, &tree, &e)))
	{
		DD_EXPECT_OK(t, fg_s_next(tree, &tokens, &next, &e));
		DD_EXPECT_EQ_U64(t, 0, next.len);
	}
	if (DD_EXPECT_OK(t, fg_json_parse(text("{}"), &arena, &tree, &e)))
	{
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_next(tree, &tokens, &next, &e));
	}
	DD_EXPECT_EQ_U64(t, 1, tokens.len);
	dd_arena_free(&arena);
}

/* fg_s_string's optional member: a missing or null one is empty, while one of another kind, or with control bytes, fails. */
static void sources_optional(dd_test* t)
{
	static const char source[] = "{\"absent\":null,\"text\":\"x\",\"number\":5,\"control\":\"a\\u0001\"}";
	dd_arena arena;
	dd_string out = dd_string_make(NULL, 0);
	fg_json* tree = NULL;
	dd_error e;
	fg_test_arena(t, &arena);
	if (DD_EXPECT_OK(t, fg_json_parse(text(source), &arena, &tree, &e)))
	{
		DD_EXPECT_OK(t, fg_s_string(tree, "absent", true, &out, &e));
		DD_EXPECT_EQ_U64(t, 0, out.len);
		DD_EXPECT_OK(t, fg_s_string(tree, "missing", true, &out, &e));
		DD_EXPECT_EQ_U64(t, 0, out.len);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_string(tree, "absent", false, &out, &e));
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_string(tree, "number", true, &out, &e));
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_string(tree, "control", true, &out, &e));
		DD_EXPECT_OK(t, fg_s_string(tree, "text", true, &out, &e));
		DD_EXPECT_STR(t, "x", out);
	}
	dd_arena_free(&arena);
}

/* Grouped numbers as CFTC and FINRA write them: thousands separators in threes after a first group of one to three
   digits, no leading zero except in a lone 0, and a decimal part of digits. A count is a whole number; a balance may
   carry a decimal part. */
static void sources_grouped(dd_test* t)
{
	static const struct
	{
		const char* text;
		uint64_t value;
	} counts[] = {{"0", 0},
	              {"10", 10},
	              {"1,000", 1000},
	              {"100,000", 100000},
	              {"1,000.00", 1000},
	              {" 9,007,199,254,740,993 ", UINT64_C(9007199254740993)},
	              {"18,446,744,073,709,551,615", UINT64_MAX}};
	static const char* const bad_counts[] = {"007",    "00",       "0,123",     "00,123",
	                                         "01,000", "1000,000", "1,00",      "1,0000",
	                                         "1,000,", ",000",     "1,,000",    "1,000.5",
	                                         "1,000.", ".5",       "",          "0,000",
	                                         "1 000",  "-1",       "+1",        "1.5",
	                                         "12a",    "1.2.3",    "1,000.0e1", "18,446,744,073,709,551,616"};
	static const struct
	{
		const char* text;
		double value;
	} decimals[] = {{"0", 0.0},    {"0.5", 0.5}, {"1234", 1234.0}, {"1,234.50", 1234.5}, {"1,000,000.25", 1000000.25},
	                {"0.000", 0.0}};
	static const char* const bad_decimals[] = {"00.5",     "007.5", "0,000.5", "01,000", "1,000.",    ".5", "1.5,000",
	                                           "1,0000.5", "1e3",   "-1",      "+1",     "1,000.5.5", "",   "  "};
	static const char* const bad_rows[] =
		{"Market_and_Exchange_Names,Report_Date_as_YYYY-MM-DD,Open_Interest_All\nA,2023-01-03,007\n",
	     "Market_and_Exchange_Names,Report_Date_as_YYYY-MM-DD,Open_Interest_All\nA,2023-01-03,\"0,123\"\n",
	     "Market_and_Exchange_Names,Report_Date_as_YYYY-MM-DD,Open_Interest_All\nA,2023-01-03,\"0,000\"\n"};
	static const char* const bad_balances[] = {"Month,Debit balances\n2023-01,00.5\n",
	                                           "Month,Debit balances\n2023-01,\"0,000.5\"\n",
	                                           "Month,Debit balances\n2023-01,007\n"};
	dd_arena scratch;
	dd_error e;
	cftc_result cr;
	finra_result fr;
	size_t i;
	fg_test_arena(t, &scratch);
	for (i = 0; i < sizeof counts / sizeof counts[0]; ++i)
	{
		uint64_t value = 17;
		dd_arena_mark mark = dd_arena_save(&scratch);
		DD_EXPECT_OK(t, fg_s_grouped_count(text(counts[i].text), &scratch, &value, &e));
		DD_EXPECT_EQ_U64(t, counts[i].value, value);
		dd_arena_restore(&scratch, mark);
	}
	for (i = 0; i < sizeof bad_counts / sizeof bad_counts[0]; ++i)
	{
		uint64_t value = 17;
		dd_arena_mark mark = dd_arena_save(&scratch);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_grouped_count(text(bad_counts[i]), &scratch, &value, &e));
		DD_EXPECT_EQ_U64(t, 17, value);
		dd_arena_restore(&scratch, mark);
	}
	for (i = 0; i < sizeof decimals / sizeof decimals[0]; ++i)
	{
		double value = 17.0;
		dd_arena_mark mark = dd_arena_save(&scratch);
		DD_EXPECT_OK(t, fg_s_grouped_decimal(text(decimals[i].text), &scratch, &value, &e));
		DD_EXPECT(t, value == decimals[i].value);
		dd_arena_restore(&scratch, mark);
	}
	for (i = 0; i < sizeof bad_decimals / sizeof bad_decimals[0]; ++i)
	{
		double value = 17.0;
		dd_arena_mark mark = dd_arena_save(&scratch);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_s_grouped_decimal(text(bad_decimals[i]), &scratch, &value, &e));
		DD_EXPECT(t, value == 17.0);
		dd_arena_restore(&scratch, mark);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	{
		uint64_t value = 17;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_s_grouped_count(fg_test_bad_string(3), &scratch, &value, &e));
		DD_EXPECT_EQ_U64(t, 17, value);
	}
	cftc_reset(&cr, t);
	DD_EXPECT_OK(t, fg_cftc_parse(text("Market_and_Exchange_Names,Report_Date_as_YYYY-MM-DD,Open_Interest_All\n"
	                                   "A,2023-01-03,0\n"),
	                              NULL, &scratch, cftc_record, &cr, &e));
	DD_EXPECT(t, cr.n == 1 && cr.records[0].open_interest == 0);
	for (i = 0; i < sizeof bad_rows / sizeof bad_rows[0]; ++i)
	{
		cftc_reset(&cr, t);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_cftc_parse(text(bad_rows[i]), NULL, &scratch, cftc_record, &cr, &e));
	}
	finra_reset(&fr, t);
	DD_EXPECT_OK(t, fg_finra_parse(text("Month,Debit balances\n2023-01,0\n"), NULL, &scratch, finra_record, &fr, &e));
	DD_EXPECT(t, fr.n == 1 && fr.records[0].has_debit_balances && fr.records[0].debit_balances == 0.0);
	for (i = 0; i < sizeof bad_balances / sizeof bad_balances[0]; ++i)
	{
		finra_reset(&fr, t);
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_finra_parse(text(bad_balances[i]), NULL, &scratch, finra_record, &fr, &e));
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
}

/* ---- Memory ------------------------------------------------------------------------------------------------- */

/* Both positioning files parsed with a scratch that grows from alloc, its chunks small enough to take several. */
static dd_status positioning_round_trip(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	cftc_result cr;
	finra_result fr;
	fg_positioning_options o = no_options();
	dd_arena scratch;
	dd_status s;
	(void)ctx;
	cftc_reset(&cr, t);
	finra_reset(&fr, t);
	dd_arena_init_growable(&scratch, alloc, 512);
	s = fg_cftc_parse(fg_test_text(t, "sources/cftc.csv"), NULL, &scratch, cftc_record, &cr, NULL);
	if (s == DD_OK)
	{
		o.delimiter = FG_DELIMITER_TAB;
		s = fg_finra_parse(fg_test_text(t, "sources/finra.tsv"), &o, &scratch, finra_record, &fr, NULL);
	}
	if (s == DD_OK && (cr.n != 3 || fr.n != 2))
	{
		s = DD_MALFORMED;
	}
	dd_arena_free(&scratch);
	return s;
}

static void sources_refuse_each(dd_test* t)
{
	dd_test_refuse_each(t, positioning_round_trip, NULL);
}

static const dd_test_case sources_cases[] = {
	{"fred", sources_fred},
	{"positioning", sources_positioning},
	{"edges", sources_edges},
	{"utils", sources_utils},
	{"optional", sources_optional},
	{"grouped", sources_grouped},
	{"refuse_each", sources_refuse_each},
};

const dd_test_suite fg_sources_suite = {"sources", sources_cases, sizeof sources_cases / sizeof sources_cases[0]};
