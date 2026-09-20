/* sec_tests.c - SEC EDGAR over a replay: tickers, submissions and their older pages, filings, archive documents and
   their paths, companyfacts; Markdown and inline XBRL from HTML; and the failures each refuses.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

#include "fg_sec.h"

static const char agent[] = "offline-sec-test (configured by caller)";

/* The inline XBRL namespace, and a document element binding it to the ix prefix. */
#define IX_URI "http://www.xbrl.org/2013/inlineXBRL"
#define IX_HTML "<html xmlns:ix='" IX_URI "'>"

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

static dd_string file_text(const dd_memory_file* m)
{
	return dd_string_make(m->p, m->len);
}

static const fg_json* get(const fg_json* v, const char* key)
{
	return fg_json_get(v, text(key));
}

static bool same(const fg_json* v, const char* s)
{
	return fg_test_is(fg_json_string(v), s);
}

static bool number_same(const fg_json* v, const char* s)
{
	return fg_test_is(fg_json_number_text(v), s);
}

/* A client over replay and clock, with the test's User-Agent or none. */
static dd_status make_client(dd_test* t, fg_transport* transport, fg_test_replay* replay, fg_test_clock* clock,
                             bool user_agent, fg_client** out)
{
	fg_client_config config;
	*transport = fg_test_replay_transport(replay);
	memset(&config, 0, sizeof config);
	config.transport = transport;
	config.clock = fg_test_clock_table(clock);
	config.user_agent = user_agent ? text(agent) : dd_string_make(NULL, 0);
	return fg_client_create(&config, t->alloc, out, NULL);
}

static fg_test_fixture fixture(const char* url, dd_string body, int32_t status)
{
	fg_test_fixture f;
	f.url = url;
	f.body = body;
	f.status = status;
	f.headers = "";
	f.required_header = "User-Agent";
	f.required_value = agent;
	return f;
}

typedef struct filing_state
{
	size_t count;
	char acc[4][32];
	bool stop;
} filing_state;

static dd_status on_filing(void* user, const fg_sec_filing* f, dd_error* e)
{
	filing_state* s = (filing_state*)user;
	if (s->stop)
	{
		return dd_fail(e, DD_IO, text("callback stopped"));
	}
	if (s->count >= 4 || f->cik != 42 || f->accession.len != 20)
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, text("Unexpected filing"));
	}
	memcpy(s->acc[s->count], f->accession.p, 20);
	s->acc[s->count][20] = '\0';
	s->count += 1;
	return DD_OK;
}

typedef struct facts_state
{
	size_t count;
	bool exact;
	bool instant;
	bool text;
	size_t usd;
	int64_t knowledge[2];
	bool stop;
} facts_state;

static dd_status on_fact(void* user, const fg_sec_companyfact* f, dd_error* e)
{
	facts_state* s = (facts_state*)user;
	if (s->stop)
	{
		return dd_fail(e, DD_IO, text("fact callback stopped"));
	}
	if (f->cik != 42 || f->knowledge_time < 1714521600 || f->period_end > f->knowledge_time)
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, text("Incorrect companyfact times"));
	}
	s->count += 1;
	if (number_same(f->value, "10000000000000001"))
	{
		s->exact = true;
		if (f->has_start || f->period_start != 0)
		{
			return dd_fail(e, DD_INVALID_ARGUMENT, text("Instant has start"));
		}
		s->instant = true;
	}
	if (fg_json_type(f->value) == FG_JSON_STRING)
	{
		if (f->period_end != 1709164800)
		{
			return dd_fail(e, DD_INVALID_ARGUMENT, text("Leap day conversion"));
		}
		s->text = true;
	}
	if (fg_test_is(f->name, "Revenues") && fg_test_is(f->unit, "USD"))
	{
		if (!f->has_start || f->period_start != 1704067200 || f->period_end != 1711843200 || s->usd >= 2)
		{
			return dd_fail(e, DD_INVALID_ARGUMENT, text("Duration dates"));
		}
		s->knowledge[s->usd] = f->knowledge_time;
		s->usd += 1;
	}
	return DD_OK;
}

static void check_markdown(dd_test* t, dd_string md)
{
	DD_EXPECT(t, fg_test_contains(md, "## PART I") && fg_test_contains(md, "### Item 1."));
	DD_EXPECT(t, fg_test_contains(md, "#### CONDENSED CONSOLIDATED BALANCE SHEETS"));
	DD_EXPECT(t, !fg_test_contains(md, "REMOVE HEAD") && !fg_test_contains(md, "REMOVE SCRIPT"));
	DD_EXPECT(t, !fg_test_contains(md, "REMOVE HIDDEN") && !fg_test_contains(md, "REMOVE COVER"));
	DD_EXPECT(t, !fg_test_contains(md, "REMOVE COMMENT") && !fg_test_contains(md, "xbrli:"));
	DD_EXPECT(t,
	          fg_test_contains(md, "| Metric") && fg_test_contains(md, "84,000") && fg_test_contains(md, "\\| pipe"));
	DD_EXPECT(t, fg_test_contains(md, "\xc3\xa9") && fg_test_contains(md, "\xe2\x82\xac") &&
	                 fg_test_contains(md, "\xf0\x9f\x9a\x80"));
	DD_EXPECT(t, fg_test_contains(md, "Words stay spaced.") && fg_test_contains(md, "\nNext line."));
	DD_EXPECT(t, fg_test_contains(md, "&unknown;") && !fg_test_contains(md, "Form 10-Q |"));
	DD_EXPECT(t, fg_test_contains(md, "- First item") && fg_test_contains(md, "End of synthetic filing."));
}

static void check_xbrl(dd_test* t, const fg_json* xbrl)
{
	DD_EXPECT_EQ_U64(t, 5, fg_json_size(xbrl));
	DD_EXPECT(t, number_same(get(fg_json_at(xbrl, 0), "value"), "84000e6"));
	DD_EXPECT(t, same(get(fg_json_at(xbrl, 0), "decimals"), "-6"));
	DD_EXPECT(t, same(get(fg_json_at(xbrl, 0), "unit"), "USD"));
	DD_EXPECT(t, same(get(fg_json_at(xbrl, 0), "start"), "2024-01-01"));
	DD_EXPECT(t, same(get(fg_json_at(xbrl, 0), "end"), "2024-03-31"));
	DD_EXPECT(t, number_same(get(fg_json_at(xbrl, 1), "value"), "-1250e-2"));
	DD_EXPECT(t, same(get(fg_json_at(xbrl, 2), "text"), "Synthetic & Co. Second part. Final."));
	DD_EXPECT(t, same(get(fg_json_at(xbrl, 2), "instant"), "2024-02-29"));
	DD_EXPECT(t, fg_json_type(get(fg_json_at(xbrl, 3), "value")) == FG_JSON_NULL);
	DD_EXPECT(t, number_same(get(fg_json_at(xbrl, 4), "value"), "10000000000000001"));
}

static void sec_acquisition(dd_test* t)
{
	dd_string html = fg_test_text(t, "sec/filing.htm");
	fg_test_fixture items[5];
	fg_test_replay replay;
	fg_test_clock clock;
	fg_transport transport;
	fg_client* client = NULL;
	fg_json* map = NULL;
	fg_json* tree = NULL;
	fg_json* xbrl = NULL;
	dd_string body = dd_string_make(NULL, 0);
	dd_memory_file md;
	dd_arena arena;
	dd_arena scratch;
	dd_error e;
	uint64_t cik = 0;
	filing_state filings;
	facts_state facts;
	items[0] = fixture("https://www.sec.gov/files/company_tickers.json", fg_test_text(t, "sec/tickers.json"), 200);
	items[1] = fixture("https://data.sec.gov/submissions/CIK0000000042.json", fg_test_text(t, "sec/submissions.json"),
	                   200);
	items[2] = fixture("https://data.sec.gov/submissions/CIK0000000042-submissions-001.json",
	                   fg_test_text(t, "sec/older.json"), 200);
	items[3] = fixture("https://www.sec.gov/Archives/edgar/data/42/000000004224000001/quarter.htm", html, 200);
	items[4] = fixture("https://data.sec.gov/api/xbrl/companyfacts/CIK0000000042.json",
	                   fg_test_text(t, "sec/companyfacts.json"), 200);
	memset(&replay, 0, sizeof replay);
	replay.items = items;
	replay.count = 5;
	memset(&clock, 0, sizeof clock);
	memset(&filings, 0, sizeof filings);
	memset(&facts, 0, sizeof facts);
	if (!DD_EXPECT_OK(t, make_client(t, &transport, &replay, &clock, true, &client)))
	{
		return;
	}
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	dd_memory_file_growable(&md, &arena);
	DD_EXPECT_OK(t, fg_sec_tickers(client, &arena, &scratch, &map, &e));
	DD_EXPECT_OK(t, fg_sec_ticker_cik(map, text("demo"), &cik, &e));
	DD_EXPECT_EQ_U64(t, 42, cik);
	DD_EXPECT_OK(t, fg_sec_ticker_cik(map, text("DEMO.B"), &cik, &e));
	DD_EXPECT_EQ_U64(t, 43, cik);
	DD_EXPECT_OK(t, fg_sec_ticker_cik(map, text("demo/b"), &cik, &e));
	DD_EXPECT_EQ_U64(t, 43, cik);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, fg_sec_ticker_cik(map, text("missing"), &cik, &e));
	DD_EXPECT_EQ_U64(t, 43, cik);
	DD_EXPECT_OK(t, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
	DD_EXPECT(t, filings.count == 2 && strcmp(filings.acc[1], "0000000042-22-000003") == 0);
	DD_EXPECT_OK(t, fg_sec_filing_fetch(client, 42, text(filings.acc[0]), text("quarter.htm"), &arena, &body, &e));
	DD_EXPECT_EQ_U64(t, html.len, body.len);
	DD_EXPECT_OK(t, fg_html_to_markdown(body, &scratch, &md, &e));
	check_markdown(t, file_text(&md));
	if (DD_EXPECT_OK(t, fg_xbrl_extract(body, &arena, &scratch, &xbrl, &e)))
	{
		check_xbrl(t, xbrl);
	}
	DD_EXPECT_OK(t, fg_sec_companyfacts(client, 42, &arena, &scratch, &tree, &e));
	DD_EXPECT_OK(t, fg_sec_companyfacts_extract(tree, on_fact, &facts, &e));
	DD_EXPECT(t, facts.count == 5 && facts.exact && facts.instant && facts.text && facts.usd == 2);
	DD_EXPECT(t, facts.knowledge[0] == 1714521600 && facts.knowledge[1] == 1714608000);
	DD_EXPECT(t, replay.next == 5 && clock.now == 480 && clock.sleep_count == 4);
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

typedef struct html_case
{
	const char* html;
	const char* expected;
} html_case;

static void sec_html_cases(dd_test* t)
{
	static const html_case cases[] =
		{{"<div>Hello</div><div>World</div>", "Hello\nWorld\n"},
	     {"<p>A &amp; B &lt; C &gt; D &quot;x&quot; &apos;y&apos;.</p>", "A & B < C > D \"x\" 'y'.\n"},
	     {"<p>&#x1f600; &#128512; &#xD800; &#0; &#9999999999999999999999;</p>",
	      "\xf0\x9f\x98\x80 \xf0\x9f\x98\x80 \xef\xbf\xbd \xef\xbf\xbd \xef\xbf\xbd\n"},
	     {"<p>&#x; &bogus; &amp;lt;</p>", "&#x; &bogus; &lt;\n"},
	     {"<table><tr><td>A</td><td>B</td></tr><tr><td>C</td><td>D</td></tr></table>",
	      "| A   | B   |\n| --- | --- |\n| C   | D   |\n"},
	     {"<table><tr><td>&nbsp;</td></tr></table><p>Kept</p>", "Kept\n"},
	     {"<table><tr><td colspan='2'>A</td></tr><tr><td>B</td><td>C</td></tr></table>",
	      "| A   |     |\n| --- | --- |\n| B   | C   |\n"},
	     {"<table><tr><td>A<table><tr><td>B</td><td>C</td></tr></table>D</td><td>E</td></tr></table>",
	      "| A B C D | E   |\n| ------- | --- |\n"},
	     {"<h2>Title</h2><p> spaced \t words </p><script>var a = '<';</script><p>After</p>",
	      "## Title\nspaced words\nAfter\n"},
	     {IX_HTML "<div hidden><div>hidden</div></div><p>visible</p><ix:header>metadata</ix:header></html>",
	      "visible\n"},
	     {"<html xmlns:i='" IX_URI "'><i:header>metadata</i:header><p>visible</p></html>", "visible\n"},
	     {"<div xmlns:ix='urn:other'><ix:header>kept</ix:header></div>", "kept\n"},
	     {"<p>2 < 3 and 4 > 1</p>", "2 < 3 and 4 > 1\n"},
	     {"<p>Form 10-Q | Financial data</p><table><tr><td>Form 10-Q</td><td>123</td></tr></table>",
	      "| Form 10-Q | 123 |\n| --------- | --- |\n"},
	     {"<div>UNITED STATES</div><div>SECURITIES AND EXCHANGE COMMISSION</div><div>Cover</div>"
	      "<div>PART II</div><div>Item 2. Other Information</div>",
	      "## PART II\n### Item 2. Other Information\n"},
	     {"<div>UNITED STATES</div><div>SECURITIES AND EXCHANGE COMMISSION</div><div>FORM 8-K</div>"
	      "<div>Item 2.02 Results of Operations</div><p>Body</p>",
	      "UNITED STATES\n#### SECURITIES AND EXCHANGE COMMISSION\nFORM 8-K\n"
	      "### Item 2.02 Results of Operations\nBody\n"},
	     {"<table><tr><td>\xe2\x80\x99</td><td>B</td></tr><tr><td>Caf\xc3\xa9s</td><td>D</td></tr></table>",
	      "| \xe2\x80\x99     | B   |\n| ----- | --- |\n| Caf\xc3\xa9s | D   |\n"},
	     {"<p>A</p><!--><p>B</p>", "A\nB\n"},
	     {"<p>A</p><!---><p>B</p>", "A\nB\n"},
	     {"<!---><p>Kept</p><!-- note --><p>End</p>", "Kept\nEnd\n"},
	     {"<p>A</p><!-- note --!><p>B</p>", "A\nB\n"},
	     {"<!-- a --!><p>Kept</p><!-- b --><p>End</p>", "Kept\nEnd\n"},
	     {"<!---!><p>Hidden</p>--><p>Shown</p>", "Shown\n"},
	     {"<table><tr><td colspan='abc'>A</td><td colspan='0'>B</td><td colspan='-2'>C</td></tr>"
	      "<tr><td>1</td><td>2</td><td>3</td></tr></table>",
	      "| A   | B   | C   |\n| --- | --- | --- |\n| 1   | 2   | 3   |\n"},
	     {"<table><tr><td colspan=' +2px'>A</td><td>B</td></tr><tr><td>1</td><td>2</td><td>3</td></tr></table>",
	      "| A   |     | B   |\n| --- | --- | --- |\n| 1   | 2   | 3   |\n"},
	     {"<span>Unicode\xc2\xa0space</span>", "Unicode space\n"}};
	static const char* const clamped[] = {"<table><td colspan='1001'>x</td></table>",
	                                      "<table><td colspan='1000000'>x</td></table>",
	                                      "<table><td colspan='99999999999999999999999999'>x</td></table>"};
	static const uint8_t nul[] = {'a', 0, 'b'};
	dd_memory_file md;
	dd_arena arena;
	dd_arena scratch;
	dd_error e;
	size_t i;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	dd_memory_file_growable(&md, &arena);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		md.len = 0;
		DD_EXPECT_OK(t, fg_html_to_markdown(text(cases[i].html), &scratch, &md, &e));
		DD_EXPECT_STR(t, cases[i].expected, file_text(&md));
	}
	md.len = 0;
	DD_EXPECT_OK(t, fg_test_put(&md, "unchanged"));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_html_to_markdown(text("<div a='oops>"), &scratch, &md, &e));
	DD_EXPECT_STR(t, "unchanged", file_text(&md));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_html_to_markdown(text("<!--"), &scratch, &md, &e));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_html_to_markdown(text("<head>not closed"), &scratch, &md, &e));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_html_to_markdown(text("\xc0\xaf"), &scratch, &md, &e));
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_html_to_markdown(dd_string_make(nul, sizeof nul), &scratch, &md, &e));
	DD_EXPECT_STR(t, "unchanged", file_text(&md));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_html_to_markdown(text("<p>x</p>"), &arena, &md, &e));
	/* Browsers clamp colspan at 1000; the row's limit of 1024 columns still holds. */
	for (i = 0; i < sizeof clamped / sizeof clamped[0]; ++i)
	{
		size_t k;
		size_t bars = 0;
		md.len = 0;
		DD_EXPECT_OK(t, fg_html_to_markdown(text(clamped[i]), &scratch, &md, &e));
		for (k = 0; k < md.len && md.p[k] != '\n'; ++k)
		{
			bars += md.p[k] == '|' ? 1u : 0u;
		}
		DD_EXPECT_EQ_U64(t, 1001, bars);
	}
	DD_EXPECT_STATUS(t, DD_LIMIT,
	                 fg_html_to_markdown(text("<table><td colspan='1000'>x</td><td colspan='25'>y</td></table>"),
	                                     &scratch, &md, &e));
	md.len = 0;
	DD_EXPECT_OK(t, fg_html_to_markdown(dd_string_make(NULL, 0), &scratch, &md, &e));
	DD_EXPECT_EQ_U64(t, 0, md.len);
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

typedef struct xbrl_case
{
	const char* attrs;
	const char* text;
	const char* value; /* empty: null */
} xbrl_case;

/* The transformation registry's namespace, which the cases bind to the prefixes ixt, old and legacy. */
static const char xbrl_registry[] = "http://www.xbrl.org/inlineXBRL/transformation/";

/* One ix:nonFraction with attrs and text_value under the registry: its value is value's exact number, or null when value
   is empty. */
static void xbrl_value(dd_test* t, const char* attrs, const char* text_value, const char* value, dd_arena* arena,
                       dd_arena* scratch)
{
	char html[1024];
	fg_json* v = NULL;
	dd_error e;
	dd_arena_mark mark = dd_arena_save(arena);
	(void)snprintf(html, sizeof html,
	               "<html xmlns:ix='" IX_URI "' xmlns:ixt='%s2020-02-12' xmlns:old='%s2015-02-26' "
	               "xmlns:legacy='%s2010-04-20'>"
	               "<ix:nonFraction name='demo:Value' contextRef='unresolved' unitRef='USD' %s>%s</ix:nonFraction>"
	               "</html>",
	               xbrl_registry, xbrl_registry, xbrl_registry, attrs, text_value);
	if (DD_EXPECT_OK(t, fg_xbrl_extract(text(html), arena, scratch, &v, &e)))
	{
		DD_EXPECT_EQ_U64(t, 1, fg_json_size(v));
		if (value[0] != '\0')
		{
			DD_EXPECT_STR(t, value, fg_json_number_text(get(fg_json_at(v, 0), "value")));
		}
		else
		{
			DD_EXPECT(t, fg_json_type(get(fg_json_at(v, 0), "value")) == FG_JSON_NULL);
		}
	}
	dd_arena_restore(arena, mark);
}

static void sec_xbrl_cases(dd_test* t)
{
	static const xbrl_case cases[] = {{"format='ixt:num-dot-decimal'", "1,234.500", "1234.500"},
	                                  {"format='ixt:num-dot-decimal' sign='-' scale='3' decimals='-3'", "1,234",
	                                   "-1234e3"},
	                                  {"", "(123)", "-123"},
	                                  {"scale='-2'", "000.125", "0.125e-2"},
	                                  {"", "&#x2212;42", "-42"},
	                                  {"format='ixt:num-dot-decimal'", "12&#160;345", "12345"},
	                                  {"format='ixt:num-dot-decimal'", ".5 0", "0.50"},
	                                  {"format='ixt:num-comma-decimal'", "1.234,56", "1234.56"},
	                                  {"format='legacy:numspacecomma'", "1 234,56", "1234.56"},
	                                  {"format='old:numdotdecimal'", "1234,567", "1234567"},
	                                  {"format='old:zerodash'", "&mdash;", "0"},
	                                  {"format='ixt:fixed-zero'", "any", "0"},
	                                  {"format='ixt:fixed-zero'", "", "0"},
	                                  {"format='ixt:fixed-zero' xsi:nil='true'", "", ""},
	                                  {"", ".50", "0.50"},
	                                  {"", "12.", "12.0"},
	                                  {"scale='3'", "1.25e2", "1.25e5"},
	                                  {"scale='-3'", "1.25E+2", "1.25e-1"},
	                                  {"", "-", ""},
	                                  {"", "N/A", ""},
	                                  {"xsi:nil='1'", "", ""},
	                                  {"format='foreign:num-dot-decimal'", "123", ""},
	                                  {"format='foreign:num-dot-decimal' xmlns:foreign='urn:example'", "123", ""},
	                                  {"format='ixt:num-dot-decimal' xmlns:ixt='urn:example'", "123", ""},
	                                  {"format='old:num-dot-decimal'", "123", ""},
	                                  {"format='ixt:unsupported-transform'", "123", ""}};
	static const char* const bad_formats[][2] =
		{{"ixt:num-dot-decimal", "-1"},       {"ixt:num-dot-decimal", "1.00%"},  {"ixt:num-dot-decimal", "1.2,3"},
	     {"ixt:num-comma-decimal", "1,"},     {"old:numdotdecimal", "1,23"},     {"old:zerodash", "123"},
	     {"legacy:numspacecomma", "1.234,5"}, {"legacy:numcommadot", "1234,567"}};
	/* Two continuation chains too long for a line, named so that the list below concatenates nothing. */
	static const char continued_cycle[] = "<ix:nonNumeric name='x' continuedAt='c'>A</ix:nonNumeric>"
										  "<ix:continuation id='c' continuedAt='c'>B</ix:continuation>";
	static const char continued_twice[] = "<ix:nonNumeric name='x' continuedAt='c'>A</ix:nonNumeric>"
										  "<ix:continuation id='c'>B</ix:continuation>"
										  "<ix:continuation id='c'>C</ix:continuation>";
	static const char* const bad[] =
		{"<ix:nonFraction name='x'>12oops</ix:nonFraction>",
	     "<ix:nonFraction name='x'>$1%2</ix:nonFraction>",
	     "<ix:nonFraction name='x'>1,234</ix:nonFraction>",
	     "<ix:nonFraction name='x' scale='oops'>12</ix:nonFraction>",
	     "<ix:nonFraction name='x' decimals='3.5'>12</ix:nonFraction>",
	     "<ix:nonFraction name='x' sign='oops'>12</ix:nonFraction>",
	     "<ix:nonFraction name='x' xsi:nil='maybe'>12</ix:nonFraction>",
	     "<ix:nonFraction name='x'>1.2.3</ix:nonFraction>",
	     "<ix:nonFraction name='x'>1e</ix:nonFraction>",
	     "<ix:nonFraction name='x'>1e2oops</ix:nonFraction>",
	     "<ix:nonFraction name='x'>1",
	     "<ix:nonNumeric name='x' continuedAt='missing'>A</ix:nonNumeric>",
	     continued_cycle,
	     continued_twice,
	     "<xbrli:context id='c'><xbrli:period><xbrli:instant>2023-02-29</xbrli:instant></xbrli:period></xbrli:context>",
	     "<context id='c'><period><startDate>2024-03-31</startDate><endDate>2024-01-01</endDate></period></context>",
	     "<context id='c'><period><instant>2024-01-01</instant><endDate>2024-01-02</endDate></period></context>",
	     "<context id='c'><period><startDate>2024-01-01</startDate></period>"
	     "<period><endDate>2024-03-31</endDate></period></context>",
	     "<context id='c'><period><instant>2024-01-01</instant></period><period><forever/></period></context>",
	     "<ix:nonNumeric>no name</ix:nonNumeric>"};
	dd_arena arena;
	dd_arena scratch;
	dd_error e;
	fg_json* v = NULL;
	char html[1024];
	size_t i;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		xbrl_value(t, cases[i].attrs, cases[i].text, cases[i].value, &arena, &scratch);
	}
	for (i = 0; i < sizeof bad_formats / sizeof bad_formats[0]; ++i)
	{
		(void)snprintf(html, sizeof html,
		               "<html xmlns:ix='" IX_URI "' xmlns:ixt='%s2020-02-12' xmlns:old='%s2015-02-26' "
		               "xmlns:legacy='%s2010-04-20'>"
		               "<ix:nonFraction name='x' format='%s'>%s</ix:nonFraction></html>",
		               xbrl_registry, xbrl_registry, xbrl_registry, bad_formats[i][0], bad_formats[i][1]);
		v = NULL;
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_xbrl_extract(text(html), &arena, &scratch, &v, &e));
		DD_EXPECT(t, v == NULL && arena.used == 0);
	}
	{
		dd_arena_mark mark = dd_arena_save(&arena);
		(void)snprintf(html, sizeof html,
		               "<html xmlns:ix='" IX_URI "' xmlns:alias='%s2022-02-16'><div xmlns:alias='urn:foreign'>"
		               "<ix:nonFraction name='x' format='alias:num-dot-decimal'>123</ix:nonFraction></div>"
		               "<ix:nonFraction name='x' format='alias:num-dot-decimal'>1,234</ix:nonFraction></html>",
		               xbrl_registry);
		if (DD_EXPECT_OK(t, fg_xbrl_extract(text(html), &arena, &scratch, &v, &e)))
		{
			DD_EXPECT_EQ_U64(t, 2, fg_json_size(v));
			DD_EXPECT(t, fg_json_type(get(fg_json_at(v, 0), "value")) == FG_JSON_NULL);
			DD_EXPECT_STR(t, "1234", fg_json_number_text(get(fg_json_at(v, 1), "value")));
		}
		dd_arena_restore(&arena, mark);
	}
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		(void)snprintf(html, sizeof html, IX_HTML "%s</html>", bad[i]);
		v = NULL;
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_xbrl_extract(text(html), &arena, &scratch, &v, &e));
		DD_EXPECT(t, v == NULL && arena.used == 0);
	}
	/* Elements are inline XBRL by their namespace, not their prefix: any prefix bound to it, in its scope. */
	{
		static const char by_namespace[] =
			"<html xmlns:i='" IX_URI "'><body xmlns='" IX_URI "'>"
			"<i:nonFraction name='a'>1</i:nonFraction>"
			"<ix:nonFraction name='unbound'>2</ix:nonFraction>"
			"<div xmlns:ix='urn:other'><ix:nonNumeric name='foreign'>3</ix:nonNumeric></div>"
			"<nonNumeric name='b' continuedAt='more'>B <i:exclude>dropped</i:exclude> <ix:exclude>kept</ix:exclude>"
			"</nonNumeric>"
			"<span xmlns:x='" IX_URI "'><x:continuation id='more'>C<x:exclude>dropped</x:exclude></x:continuation>"
			"</span></body></html>";
		dd_arena_mark mark = dd_arena_save(&arena);
		if (DD_EXPECT_OK(t, fg_xbrl_extract(text(by_namespace), &arena, &scratch, &v, &e)))
		{
			DD_EXPECT_EQ_U64(t, 2, fg_json_size(v));
			DD_EXPECT(t, same(get(fg_json_at(v, 0), "name"), "a"));
			DD_EXPECT(t, number_same(get(fg_json_at(v, 0), "value"), "1"));
			DD_EXPECT(t, same(get(fg_json_at(v, 1), "name"), "b"));
			DD_EXPECT(t, same(get(fg_json_at(v, 1), "text"), "B kept C"));
		}
		dd_arena_restore(&arena, mark);
	}
	if (DD_EXPECT_OK(t, fg_xbrl_extract(text(IX_HTML "<ix:nonNumeric name='a' contextRef='c'>A<ix:nonNumeric name='b'>B"
	                                                 "</ix:nonNumeric>C</ix:nonNumeric>"
	                                                 "<context id='c'><period><instant>2024-01-01</instant></period>"
	                                                 "</context></html>"),
	                                    &arena, &scratch, &v, &e)))
	{
		DD_EXPECT(t, fg_json_size(v) == 2 && same(get(fg_json_at(v, 0), "text"), "ABC"));
		DD_EXPECT(t, same(get(fg_json_at(v, 0), "instant"), "2024-01-01"));
	}
	v = NULL;
	DD_EXPECT_STATUS(t, DD_LIMIT,
	                 fg_xbrl_extract(text(IX_HTML "<ix:nonFraction name='x' scale='99999999999999999999'>1"
	                                              "</ix:nonFraction></html>"),
	                                 &arena, &scratch, &v, &e));
	DD_EXPECT(t, v == NULL);
	if (DD_EXPECT_OK(t, fg_xbrl_extract(text("<html>No facts</html>"), &arena, &scratch, &v, &e)))
	{
		DD_EXPECT_EQ_U64(t, 0, fg_json_size(v));
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_xbrl_extract(text("<html/>"), &arena, &arena, &v, &e));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

/* A sign attribute of '-' negates a value once: text that already carries its minus, parentheses or U+2212 stays
   negative, and a zero is never negative. */
static void sec_xbrl_signs(dd_test* t)
{
	static const xbrl_case cases[] = {{"sign='-'", "1250", "-1250"},
	                                  {"sign='-'", "-1250", "-1250"},
	                                  {"sign='-'", "(1250)", "-1250"},
	                                  {"sign='-'", "&#x2212;1250", "-1250"},
	                                  {"sign='-' scale='-2'", "-1250", "-1250e-2"},
	                                  {"sign='+'", "-1250", "-1250"},
	                                  {"sign='+'", "1250", "1250"},
	                                  {"format='ixt:num-dot-decimal' sign='-'", "1,250", "-1250"},
	                                  {"format='old:zerodash' sign='-'", "&mdash;", "0"},
	                                  {"sign='-'", "0", "0"},
	                                  {"", "-0", "0"},
	                                  {"", "-1250", "-1250"}};
	dd_arena arena;
	dd_arena scratch;
	size_t i;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		xbrl_value(t, cases[i].attrs, cases[i].text, cases[i].value, &arena, &scratch);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

/* What one fact's extraction saw: each fact, and how many had every optional member absent. */
typedef struct absent_fact_state
{
	size_t count;
	size_t absent;
} absent_fact_state;

static const char prose_label[] = "Net\tsales";
static const char prose_description[] = "One.\nTwo.";

static dd_status on_prose_fact(void* user, const fg_sec_companyfact* f, dd_error* e)
{
	if (!dd_string_eq(f->label, text(prose_label)) || !dd_string_eq(f->description, text(prose_description)))
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, text("The text changed"));
	}
	*(size_t*)user += 1;
	return DD_OK;
}

static dd_status on_absent_fact(void* user, const fg_sec_companyfact* f, dd_error* e)
{
	absent_fact_state* s = (absent_fact_state*)user;
	s->count += 1;
	if (f->has_start || f->period_start != 0 || f->label.len != 0 || f->description.len != 0 || f->form.len != 0 ||
	    f->accession.len != 0 || f->fiscal_period.len != 0 || f->frame.len != 0 || f->fiscal_year != NULL ||
	    !number_same(f->value, "123.4500"))
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, text("Optional member is not absent"));
	}
	s->absent += 1;
	return DD_OK;
}

/* A companyfacts tree with one fact of Revenues: payload and fact are members to insert, the fact's led by a comma. */
static dd_status extract_members(const char* payload, const char* fact, fg_sec_companyfact_callback callback,
                                 void* state, dd_arena* arena, dd_error* e)
{
	char json[768];
	fg_json* tree = NULL;
	dd_status s;
	(void)snprintf(json, sizeof json,
	               "{\"cik\":42,\"entityName\":\"X\",\"facts\":{\"us-gaap\":{\"Revenues\":{%s,\"units\":{\"USD\":[{"
	               "\"end\":\"2024-03-31\",\"val\":123.4500,\"filed\":\"2024-05-01\"%s}]}}}}}",
	               payload, fact);
	s = fg_json_parse(text(json), arena, &tree, e);
	return s == DD_OK ? fg_sec_companyfacts_extract(tree, callback, state, e) : s;
}

/* A null optional member is absent, as an omitted one is; a member of another kind still fails the extraction. */
static void sec_optional_facts(dd_test* t)
{
	static const char* const bad[][2] = {{"\"label\":\"Revenue\"", ",\"start\":5"},
	                                     {"\"label\":\"Revenue\"", ",\"frame\":{}"},
	                                     {"\"label\":\"Revenue\"", ",\"fy\":\"2024\""},
	                                     {"\"label\":[]", ""},
	                                     {"\"label\":\"Revenue\",\"description\":7", ""}};
	absent_fact_state state;
	dd_arena arena;
	dd_error e;
	size_t prose = 0;
	size_t i;
	memset(&state, 0, sizeof state);
	fg_test_arena(t, &arena);
	DD_EXPECT_OK(t,
	             extract_members("\"label\":null,\"description\":null",
	                             ",\"start\":null,\"accn\":null,\"form\":null,\"fp\":null,\"frame\":null,\"fy\":null",
	                             on_absent_fact, &state, &arena, &e));
	DD_EXPECT(t, state.count == 1 && state.absent == 1);
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		DD_EXPECT_STATUS(t, DD_MALFORMED, extract_members(bad[i][0], bad[i][1], on_absent_fact, &state, &arena, &e));
	}
	DD_EXPECT_EQ_U64(t, 1, state.count);
	/* A label and a description are prose, so a line break in one is text like any other. */
	DD_EXPECT_OK(t, extract_members("\"label\":\"Net\\tsales\",\"description\":\"One.\\nTwo.\"", "", on_prose_fact,
	                                &prose, &arena, &e));
	DD_EXPECT_EQ_U64(t, 1, prose);
	dd_arena_free(&arena);
}

/* What a filings walk saw: each filing, and how many carried a report date or an acceptance time. */
typedef struct dated_filings
{
	size_t count;
	size_t report_dates;
	size_t acceptances;
} dated_filings;

static dd_status on_dated_filing(void* user, const fg_sec_filing* f, dd_error* e)
{
	dated_filings* s = (dated_filings*)user;
	if (f->cik != 42 || f->accession.len != 20 || s->count >= 8)
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, text("Unexpected filing"));
	}
	s->count += 1;
	s->report_dates += f->report_date.len != 0 ? 1u : 0u;
	s->acceptances += f->acceptance_datetime.len != 0 ? 1u : 0u;
	return DD_OK;
}

/* Null in the optional filing columns and older files is absent: a null entry, a null column, a null file end and a null
   files array are read as the omitted ones are. A null required column or a column of another kind still fails. */
static void sec_optional_filings(dd_test* t)
{
	static const char nulls[] =
		"{\"cik\":null,\"filings\":{\"recent\":{\"accessionNumber\":[\"0000000042-24-000001\",\"0000000042-24-000002\"],"
		"\"form\":[\"10-Q\",\"8-K\"],\"filingDate\":[\"2024-05-01\",\"2024-04-01\"],"
		"\"primaryDocument\":[\"quarter.htm\",\"event.htm\"],\"reportDate\":[null,\"2024-04-01\"],"
		"\"acceptanceDateTime\":null},\"files\":[{\"name\":\"CIK0000000042-submissions-001.json\","
		"\"filingFrom\":\"2022-01-01\",\"filingTo\":null}]}}";
	static const char no_files[] =
		"{\"cik\":42,\"filings\":{\"recent\":{\"accessionNumber\":[\"0000000042-24-000001\"],\"form\":[\"10-Q\"],"
		"\"filingDate\":[\"2024-05-01\"],\"primaryDocument\":[\"quarter.htm\"],\"reportDate\":null},\"files\":null}}";
	static const char* const bad[] =
		{"{\"filings\":{\"recent\":{\"accessionNumber\":[null],\"form\":[\"10-Q\"],\"filingDate\":[\"2024-05-01\"],"
	     "\"primaryDocument\":[\"quarter.htm\"]}}}",
	     "{\"filings\":{\"recent\":{\"accessionNumber\":[\"0000000042-24-000001\"],\"form\":[\"10-Q\"],"
	     "\"filingDate\":[\"2024-05-01\"],\"primaryDocument\":[\"quarter.htm\"],\"reportDate\":[5]}}}",
	     "{\"filings\":{\"recent\":{\"accessionNumber\":[\"0000000042-24-000001\"],\"form\":[\"10-Q\"],"
	     "\"filingDate\":[\"2024-05-01\"],\"primaryDocument\":[\"quarter.htm\"],\"acceptanceDateTime\":\"2024\"}}}",
	     "{\"filings\":{\"recent\":{\"accessionNumber\":[\"0000000042-24-000001\"],\"form\":[\"10-Q\"],"
	     "\"filingDate\":[\"2024-05-01\"],\"primaryDocument\":[\"quarter.htm\"]},\"files\":5}}",
	     "{\"cik\":43,\"filings\":{\"recent\":{\"accessionNumber\":[\"0000000042-24-000001\"],\"form\":[\"10-Q\"],"
	     "\"filingDate\":[\"2024-05-01\"],\"primaryDocument\":[\"quarter.htm\"]}}}"};
	static const dd_string all_forms[] = {DD_STR("")};
	fg_test_fixture items[2];
	fg_test_replay replay;
	fg_test_clock clock;
	fg_transport transport;
	fg_client* client = NULL;
	fg_sec_filings_options options;
	dated_filings dated;
	dd_arena scratch;
	dd_error e;
	size_t i;
	items[0] = fixture("https://data.sec.gov/submissions/CIK0000000042.json", text(nulls), 200);
	items[1] = fixture("https://data.sec.gov/submissions/CIK0000000042-submissions-001.json",
	                   fg_test_text(t, "sec/older.json"), 200);
	memset(&replay, 0, sizeof replay);
	replay.items = items;
	replay.count = 2;
	memset(&clock, 0, sizeof clock);
	memset(&options, 0, sizeof options);
	options.forms = all_forms;
	memset(&dated, 0, sizeof dated);
	if (!DD_EXPECT_OK(t, make_client(t, &transport, &replay, &clock, true, &client)))
	{
		return;
	}
	fg_test_arena(t, &scratch);
	DD_EXPECT_OK(t, fg_sec_filings(client, 42, &options, &scratch, on_dated_filing, &dated, &e));
	DD_EXPECT(t, dated.count == 3 && dated.report_dates == 1 && dated.acceptances == 0 && replay.next == 2);
	replay.items = items;
	replay.count = 1;
	replay.next = 0;
	items[0].body = text(no_files);
	memset(&dated, 0, sizeof dated);
	DD_EXPECT_OK(t, fg_sec_filings(client, 42, &options, &scratch, on_dated_filing, &dated, &e));
	DD_EXPECT(t, dated.count == 1 && dated.report_dates == 0 && replay.next == 1);
	for (i = 0; i < sizeof bad / sizeof bad[0]; ++i)
	{
		items[0].body = text(bad[i]);
		replay.next = 0;
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_filings(client, 42, &options, &scratch, on_dated_filing, &dated, &e));
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&scratch);
}

static void sec_failures(dd_test* t)
{
	static const char* const bad_tickers[] = {"[]",
	                                          "{",
	                                          "{\"0\":{\"cik_str\":1.5,\"ticker\":\"X\",\"title\":\"X\"}}",
	                                          "{\"0\":{\"cik_str\":10000000000,\"ticker\":\"X\",\"title\":\"X\"}}",
	                                          "{\"0\":{\"cik_str\":\"42oops\",\"ticker\":\"X\",\"title\":\"X\"}}",
	                                          "{\"0\":{\"cik_str\":42,\"ticker\":\"X\"}}"};
	static const char* const bad_facts[] =
		{"{\"cik\":42,\"entityName\":\"X\",\"facts\":[]}",
	     "{\"cik\":42,\"entityName\":\"X\",\"facts\":{\"demo\":{\"x\":{\"units\":{\"USD\":{}}}}}}",
	     "{\"cik\":42,\"entityName\":\"X\",\"facts\":{\"demo\":{\"x\":{\"units\":{\"USD\":[{\"val\":null,\"end\":"
	     "\"2024-01-01\",\"filed\":\"2024-02-01\"}]}}}}}",
	     "{\"cik\":42,\"entityName\":\"X\",\"facts\":{\"demo\":{\"x\":{\"units\":{\"USD\":[{\"val\":1,\"end\":"
	     "\"2024-02-30\",\"filed\":\"2024-03-01\"}]}}}}}",
	     "{\"cik\":42,\"entityName\":\"X\",\"facts\":{\"demo\":{\"x\":{\"units\":{\"USD\":[{\"val\":1,\"end\":"
	     "\"2024-02-01\"}]}}}}}"};
	static const uint8_t nul_document[] = {'a', 0, '.', 'h', 't', 'm'};
	static const dd_string all_forms[] = {DD_STR("")};
	fg_test_fixture item;
	fg_test_fixture pages[2];
	fg_test_replay replay;
	fg_test_clock clock;
	fg_transport transport;
	fg_client* client = NULL;
	fg_json* v = NULL;
	dd_string body = text("untouched");
	dd_arena arena;
	dd_arena scratch;
	dd_error e;
	fg_sec_filings_options options;
	filing_state filings;
	facts_state facts;
	size_t i;
	item = fixture("https://www.sec.gov/files/company_tickers.json", text("{}"), 200);
	item.required_header = NULL;
	memset(&replay, 0, sizeof replay);
	replay.items = &item;
	replay.count = 1;
	memset(&clock, 0, sizeof clock);
	memset(&filings, 0, sizeof filings);
	memset(&facts, 0, sizeof facts);
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	if (DD_EXPECT_OK(t, make_client(t, &transport, &replay, &clock, false, &client)))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_sec_tickers(client, &arena, &scratch, &v, &e));
		DD_EXPECT(t, replay.next == 0 && v == NULL);
		fg_client_destroy(client, t->alloc);
		client = NULL;
	}
	if (!DD_EXPECT_OK(t, make_client(t, &transport, &replay, &clock, true, &client)))
	{
		dd_arena_free(&scratch);
		dd_arena_free(&arena);
		return;
	}
	for (i = 0; i < sizeof bad_tickers / sizeof bad_tickers[0]; ++i)
	{
		item.body = text(bad_tickers[i]);
		replay.next = 0;
		DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_tickers(client, &arena, &scratch, &v, &e));
		DD_EXPECT(t, v == NULL);
	}
	item.status = 429;
	item.body = text("rate limit");
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_REFUSED, fg_sec_tickers(client, &arena, &scratch, &v, &e));
	DD_EXPECT(t, fg_client_http_status(client) == 429 && v == NULL);
	item.status = 302;
	item.headers = "Location: https://example.invalid/";
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_REFUSED, fg_sec_tickers(client, &arena, &scratch, &v, &e));
	DD_EXPECT_EQ_U64(t, 1, replay.next);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_sec_submissions(client, 0, &arena, &scratch, &v, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_sec_companyfacts(client, UINT64_MAX, &arena, &scratch, &v, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_sec_tickers(client, &arena, &arena, &v, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"), text("../evil"), &arena, &body, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"), text("https://example.invalid/a"),
	                                     &arena, &body, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"), text("a%2f..htm"), &arena, &body,
	                                     &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_sec_filing_fetch(client, 42, text("000000004224000001"), text("a.htm"), &arena, &body, &e));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"),
	                                     dd_string_make(nul_document, sizeof nul_document), &arena, &body, &e));
	DD_EXPECT_STR(t, "untouched", body);
	item = fixture("https://www.sec.gov/Archives/edgar/data/42/000000004224000001/a.htm", text("gone"), 404);
	item.required_header = NULL;
	replay.next = 0;
	{
		const size_t used = arena.used;
		DD_EXPECT_STATUS(t, DD_REFUSED,
		                 fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"), text("a.htm"), &arena, &body,
		                                     &e));
		DD_EXPECT(t, fg_test_is(body, "untouched") && fg_client_http_status(client) == 404);
		DD_EXPECT_EQ_U64(t, used, arena.used);
	}
	for (i = 0; i < sizeof bad_facts / sizeof bad_facts[0]; ++i)
	{
		if (DD_EXPECT_OK(t, fg_json_parse(text(bad_facts[i]), &arena, &v, &e)))
		{
			DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_companyfacts_extract(v, on_fact, &facts, &e));
		}
	}
	pages[0] = fixture("https://data.sec.gov/submissions/CIK0000000042.json", fg_test_text(t, "sec/submissions.json"),
	                   200);
	pages[1] = fixture("https://data.sec.gov/submissions/CIK0000000042-submissions-001.json", text("older unavailable"),
	                   503);
	replay.items = pages;
	replay.count = 2;
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_REFUSED, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
	DD_EXPECT(t, filings.count == 1 && fg_client_http_status(client) == 503);
	pages[1].status = 200;
	pages[1].body = text("{bad");
	replay.next = 0;
	filings.count = 0;
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
	memset(&options, 0, sizeof options);
	options.recent_only = true;
	replay.next = 0;
	filings.count = 0;
	DD_EXPECT_OK(t, fg_sec_filings(client, 42, &options, &scratch, on_filing, &filings, &e));
	DD_EXPECT(t, filings.count == 1 && replay.next == 1);
	options.forms = all_forms;
	options.form_count = 0;
	replay.next = 0;
	filings.count = 0;
	DD_EXPECT_OK(t, fg_sec_filings(client, 42, &options, &scratch, on_filing, &filings, &e));
	DD_EXPECT_EQ_U64(t, 2, filings.count);
	options.since = text("2024-02-30");
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_sec_filings(client, 42, &options, &scratch, on_filing, &filings, &e));
	DD_EXPECT_EQ_U64(t, 0, replay.next);
	filings.stop = true;
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_IO, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
	DD_EXPECT_EQ_U64(t, 1, replay.next);
	filings.stop = false;
	pages[0].body = text(
		"{\"filings\":{\"recent\":{\"accessionNumber\":[],\"form\":[],\"filingDate\":[\"x\"],\"primaryDocument\":[]}}}");
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
	pages[0].body = text("{\"filings\":{\"recent\":{\"accessionNumber\":[],\"form\":[],\"filingDate\":[],"
	                     "\"primaryDocument\":[]},\"files\":[{\"name\":\"https://evil.invalid/a\"}]}}");
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
	DD_EXPECT_EQ_U64(t, 1, replay.next);
	pages[0].body = text(
		"{\"filings\":{\"recent\":{\"accessionNumber\":[],\"form\":[],\"filingDate\":[],"
		"\"primaryDocument\":[]},\"files\":[{\"name\":\"CIK0000000042-submissions-dir/page.json\"}]}}");
	replay.next = 0;
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
	DD_EXPECT_EQ_U64(t, 1, replay.next);
	/* A recent-only walk must not reserve accession slots for older pages it will not read. */
	{
		const size_t block_size = (size_t)512 << 10;
		uint8_t* block = (uint8_t*)dd_alloc(t->alloc, block_size);
		dd_arena listing_arena;
		dd_arena fixed;
		dd_memory_file listing;
		dd_status put;
		fg_test_arena(t, &listing_arena);
		dd_memory_file_growable(&listing, &listing_arena);
		put = fg_test_put(&listing, "{\"filings\":{\"recent\":{\"accessionNumber\":[],\"form\":[],\"filingDate\":[],"
		                            "\"primaryDocument\":[]},\"files\":[{}");
		for (i = 1; put == DD_OK && i < 1000; ++i)
		{
			put = fg_test_put(&listing, ",{}");
		}
		if (put == DD_OK)
		{
			put = fg_test_put(&listing, "]}}");
		}
		if (DD_EXPECT_OK(t, put) && DD_EXPECT(t, block != NULL))
		{
			dd_arena_init(&fixed, dd_slice_u8_make(block, block_size));
			pages[0].body = file_text(&listing);
			memset(&options, 0, sizeof options);
			options.recent_only = true;
			replay.next = 0;
			DD_EXPECT_OK(t, fg_sec_filings(client, 42, &options, &fixed, on_filing, &filings, &e));
			DD_EXPECT_EQ_U64(t, 0, fixed.used);
		}
		dd_free(t->alloc, block, block_size);
		dd_arena_free(&listing_arena);
	}
	item = fixture("https://data.sec.gov/api/xbrl/companyfacts/CIK0000000043.json",
	               fg_test_text(t, "sec/companyfacts.json"), 200);
	replay.items = &item;
	replay.count = 1;
	replay.next = 0;
	v = NULL;
	DD_EXPECT_STATUS(t, DD_MALFORMED, fg_sec_companyfacts(client, 43, &arena, &scratch, &v, &e));
	DD_EXPECT(t, v == NULL);
	if (DD_EXPECT_OK(t, fg_json_parse(item.body, &arena, &v, &e)))
	{
		facts.stop = true;
		DD_EXPECT_STATUS(t, DD_IO, fg_sec_companyfacts_extract(v, on_fact, &facts, &e));
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

typedef struct document_state
{
	fg_client* client;
	dd_string expected;
	dd_arena* arena;
	size_t count;
} document_state;

static dd_status download_filing(void* user, const fg_sec_filing* f, dd_error* e)
{
	document_state* state = (document_state*)user;
	dd_string body = dd_string_make(NULL, 0);
	dd_arena_mark mark = dd_arena_save(state->arena);
	dd_status s;
	if (!dd_string_eq(f->primary_document, state->expected))
	{
		return dd_fail(e, DD_INVALID_ARGUMENT, text("Unexpected archive document path"));
	}
	s = fg_sec_filing_fetch(state->client, f->cik, f->accession, f->primary_document, state->arena, &body, e);
	if (s == DD_OK && !fg_test_is(body, "document"))
	{
		s = dd_fail(e, DD_MALFORMED, text("Unexpected archive document body"));
	}
	dd_arena_restore(state->arena, mark);
	if (s == DD_OK)
	{
		state->count += 1;
	}
	return s;
}

static void sec_document_paths(dd_test* t)
{
	static const uint8_t nul_path[] = {'x', '/', 'a', 0, 'b'};
	char too_long[257];
	char payload[4096];
	char url[400];
	dd_string paths[26];
	fg_test_fixture items[2];
	fg_test_replay replay;
	fg_test_clock clock;
	fg_transport transport;
	fg_client* client = NULL;
	dd_string form = text("4");
	fg_sec_filings_options options;
	dd_string body = text("untouched");
	dd_arena arena;
	dd_arena scratch;
	dd_error e;
	size_t i;
	memset(too_long, 'a', sizeof too_long);
	too_long[256] = '\0';
	paths[0] = text("xslF345X03/edgardoc.xml");
	paths[1] = text("nested/ASCII_09-1/a..b.htm");
	paths[2] = text("../evil");
	paths[3] = text("x/../evil");
	paths[4] = text("./a");
	paths[5] = text("x/./a");
	paths[6] = text(".");
	paths[7] = text("..");
	paths[8] = text("x/.");
	paths[9] = text("x/..");
	paths[10] = text("/a");
	paths[11] = text("//evil/a");
	paths[12] = text("x//a");
	paths[13] = text("x/");
	paths[14] = text("\\evil");
	paths[15] = text("x\\a");
	paths[16] = text("https://evil.invalid/a");
	paths[17] = text("x/a?query");
	paths[18] = text("x/a#fragment");
	paths[19] = text("x/%2e%2e/a");
	paths[20] = text("x%2fa");
	paths[21] = text("x/a b");
	paths[22] = text("x/\xc3\xa9");
	paths[23] = dd_string_make(nul_path, sizeof nul_path);
	paths[24] = text("x/a\nb");
	paths[25] = dd_string_make((const uint8_t*)too_long, 256);
	items[0] = fixture("https://data.sec.gov/submissions/CIK0000000042.json", dd_string_make(NULL, 0), 200);
	items[1] = fixture("", text("document"), 200);
	memset(&replay, 0, sizeof replay);
	replay.items = items;
	replay.count = 2;
	memset(&clock, 0, sizeof clock);
	if (!DD_EXPECT_OK(t, make_client(t, &transport, &replay, &clock, true, &client)))
	{
		return;
	}
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	memset(&options, 0, sizeof options);
	options.forms = &form;
	options.form_count = 1;
	for (i = 0; i < sizeof paths / sizeof paths[0]; ++i)
	{
		dd_arena_mark mark = dd_arena_save(&arena);
		fg_json* path_json = NULL;
		dd_memory_file encoded;
		filing_state filings;
		document_state download;
		int length;
		memset(&filings, 0, sizeof filings);
		download.client = client;
		download.expected = paths[i];
		download.arena = &arena;
		download.count = 0;
		dd_memory_file_growable(&encoded, &arena);
		if (!DD_EXPECT_OK(t, fg_json_new_string(paths[i], &arena, &path_json, &e)) ||
		    !DD_EXPECT_OK(t, fg_json_write(path_json, &encoded, &e)))
		{
			break;
		}
		length = snprintf(payload, sizeof payload,
		                  "{\"filings\":{\"recent\":{\"accessionNumber\":[\"0000000042-24-000001\","
		                  "\"0000000042-24-000002\"],\"form\":[\"4\",\"10-Q\"],"
		                  "\"filingDate\":[\"2024-05-01\",\"2024-05-02\"],"
		                  "\"primaryDocument\":[%.*s,\"quarter.htm\"]}}}",
		                  (int)encoded.len, (const char*)encoded.p);
		if (!DD_EXPECT(t, length > 0 && (size_t)length < sizeof payload))
		{
			break;
		}
		items[0].body = dd_string_make((const uint8_t*)payload, (size_t)length);
		replay.next = 0;
		DD_EXPECT_OK(t, fg_sec_filings(client, 42, NULL, &scratch, on_filing, &filings, &e));
		DD_EXPECT(t, filings.count == 1 && strcmp(filings.acc[0], "0000000042-24-000002") == 0);
		DD_EXPECT_EQ_U64(t, 1, replay.next);
		replay.next = 0;
		options.since = dd_string_make(NULL, 0);
		if (i < 2)
		{
			(void)snprintf(url, sizeof url, "https://www.sec.gov/Archives/edgar/data/42/000000004224000001/%.*s",
			               (int)paths[i].len, (const char*)paths[i].p);
			items[1].url = url;
			DD_EXPECT_OK(t, fg_sec_filings(client, 42, &options, &scratch, download_filing, &download, &e));
			DD_EXPECT(t, download.count == 1 && replay.next == 2);
		}
		else
		{
			DD_EXPECT_STATUS(t, DD_MALFORMED,
			                 fg_sec_filings(client, 42, &options, &scratch, download_filing, &download, &e));
			DD_EXPECT(t, download.count == 0 && replay.next == 1);
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
			                 fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"), paths[i], &arena, &body,
			                                     &e));
			DD_EXPECT(t, fg_test_is(body, "untouched") && replay.next == 1);
		}
		replay.next = 0;
		filings.count = 0;
		options.since = text("2025-01-01");
		DD_EXPECT_OK(t, fg_sec_filings(client, 42, &options, &scratch, on_filing, &filings, &e));
		DD_EXPECT(t, filings.count == 0 && replay.next == 1);
		dd_arena_restore(&arena, mark);
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"), text(""), &arena, &body, &e));
	/* The longest path accepted fits without cutting the accession's URL. */
	too_long[255] = '\0';
	(void)snprintf(url, sizeof url, "https://www.sec.gov/Archives/edgar/data/42/000000004224000001/%s", too_long);
	items[1].url = url;
	replay.next = 1;
	DD_EXPECT_OK(t, fg_sec_filing_fetch(client, 42, text("0000000042-24-000001"), text(too_long), &arena, &body, &e));
	DD_EXPECT(t, replay.next == 2 && fg_test_is(body, "document"));
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

static void sec_bounded_inputs(dd_test* t)
{
	dd_string html = fg_test_text(t, "sec/filing.htm");
	dd_memory_file md;
	dd_arena arena;
	dd_arena scratch;
	dd_arena out_arena;
	dd_error e;
	size_t n;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	fg_test_arena(t, &out_arena);
	dd_memory_file_growable(&md, &out_arena);
	/* Each prefix is a view of the whole, with no terminator at its end. */
	for (n = 0; n < html.len; n += 7)
	{
		dd_string prefix = dd_string_make(html.p, n);
		fg_json* v = NULL;
		dd_status s;
		md.len = 0;
		DD_EXPECT_OK(t, fg_test_put(&md, "sentinel"));
		s = fg_html_to_markdown(prefix, &scratch, &md, &e);
		DD_EXPECT(t, s == DD_OK || s == DD_MALFORMED);
		if (s != DD_OK)
		{
			DD_EXPECT_STR(t, "sentinel", file_text(&md));
		}
		s = fg_xbrl_extract(prefix, &arena, &scratch, &v, &e);
		DD_EXPECT(t, s == DD_OK || s == DD_MALFORMED);
		if (s != DD_OK)
		{
			DD_EXPECT(t, v == NULL && arena.used == 0);
		}
		dd_arena_free(&arena);
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&out_arena);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

static const dd_test_case sec_cases[] = {
	{"acquisition", sec_acquisition},
	{"html_cases", sec_html_cases},
	{"xbrl_cases", sec_xbrl_cases},
	{"xbrl_signs", sec_xbrl_signs},
	{"optional_facts", sec_optional_facts},
	{"optional_filings", sec_optional_filings},
	{"failures", sec_failures},
	{"document_paths", sec_document_paths},
	{"bounded_inputs", sec_bounded_inputs},
};

const dd_test_suite fg_sec_suite = {"sec", sec_cases, sizeof sec_cases / sizeof sec_cases[0]};
