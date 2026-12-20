/* cli_tests.c - findata_cli end to end over a replay transport, a test clock, an injected environment and files in
   the test's own working directory: arguments it refuses before any request, each command's output, credentials'
   precedence, local files, and output that cannot be written.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

#include "fg_cli.h"

enum
{
	MAX_ARGS = 26,
	MAX_ARG = 2048
};

/* One request the replay expects, and what it answers. */
typedef struct step
{
	const char* url;
	const char* query;
	const char* query2;
	const char* forbidden;
	const char* file; /* a fixture, or null for body */
	const char* body;
	const char* headers;
	const char* agent; /* the User-Agent it must carry, or null */
	int32_t http;      /* 0: 200 */
	dd_status failure; /* the transport's own failure, whose words a CLI must never print */
} step;

typedef struct world
{
	dd_test* t;
	bool environment; /* the process environment holds the synthetic credentials */
	const step* steps;
	size_t count;
	size_t next;
	dd_arena arena; /* the outputs read back */
} world;

typedef struct result
{
	int status;
	dd_string output;
	dd_string errors;
} result;

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

static dd_string lookup(void* ctx, const char* name)
{
	world* w = (world*)ctx;
	if (!w->environment)
	{
		return dd_string_make(NULL, 0);
	}
	if (strcmp(name, "SEC_USER_AGENT") == 0)
	{
		return text("cli-test-agent-process");
	}
	if (strcmp(name, "FRED_API_KEY") == 0)
	{
		return text("cli-test-fred-process");
	}
	return dd_string_make(NULL, 0);
}

static dd_string header(const fg_request* r, const char* name)
{
	size_t i;
	for (i = 0; i < r->headers.len; ++i)
	{
		if (fg_test_is(r->headers.p[i].name, name))
		{
			return r->headers.p[i].value;
		}
	}
	return dd_string_make(NULL, 0);
}

static dd_status replay(void* ctx, const fg_request* request, fg_response* response, dd_error* e)
{
	world* w = (world*)ctx;
	const step* s;
	dd_string body;
	dd_status status;
	if (!DD_EXPECT(w->t, w->next < w->count))
	{
		return dd_fail(e, DD_IO, text("Unexpected request"));
	}
	s = &w->steps[w->next];
	w->next += 1;
	DD_EXPECT(w->t, fg_test_contains(request->url, s->url));
	DD_EXPECT(w->t, s->query == NULL || fg_test_contains(request->url, s->query));
	DD_EXPECT(w->t, s->query2 == NULL || fg_test_contains(request->url, s->query2));
	DD_EXPECT(w->t, s->forbidden == NULL || !fg_test_contains(request->url, s->forbidden));
	DD_EXPECT(w->t, header(request, "Authorization").len == 0 && header(request, "Cookie").len == 0);
	DD_EXPECT(w->t, s->agent == NULL || fg_test_is(header(request, "User-Agent"), s->agent));
	body = s->file != NULL ? fg_test_text(w->t, s->file) : text(s->body);
	response->http_status = s->http != 0 ? s->http : 200;
	status = dd_memory_file_write_at(&response->body, 0, dd_string_bytes(body));
	if (status == DD_OK)
	{
		status = dd_memory_file_write_at(&response->headers, 0, dd_string_bytes(text(s->headers)));
	}
	if (status != DD_OK)
	{
		return dd_fail(e, status, text("Replay write failed"));
	}
	return s->failure != DD_OK ? dd_fail(e, s->failure, text("cli-test-fred-process echoed by transport")) : DD_OK;
}

static void path_of(dd_test* t, char* out, size_t size, const char* name)
{
	int n = snprintf(out, size, "%s/%s", t->data_dir != NULL ? t->data_dir : ".", name);
	DD_EXPECT(t, n > 0 && (size_t)n < size);
}

/* A stream's bytes, read back into the world's arena. */
static dd_string read_back(world* w, FILE* stream)
{
	dd_memory_file m;
	uint8_t block[4096];
	size_t n;
	dd_memory_file_growable(&m, &w->arena);
	DD_EXPECT(w->t, fflush(stream) == 0 && fseek(stream, 0, SEEK_SET) == 0);
	while ((n = fread(block, 1, sizeof block, stream)) != 0)
	{
		DD_EXPECT_OK(w->t, dd_memory_file_write_at(&m, (uint64_t)m.len, dd_view_u8_make(block, n)));
	}
	DD_EXPECT(w->t, ferror(stream) == 0);
	return dd_string_make(m.p, m.len);
}

/* Runs the command line args against steps, every one of which must be asked for. With write_failure, the output is a
   file open only for reading, so every write fails. */
static result invoke(world* w, const char* const* args, size_t argc, const step* steps, size_t count,
                     bool write_failure)
{
	static char storage[MAX_ARGS][MAX_ARG];
	char* argv[MAX_ARGS];
	fg_test_clock clock;
	fg_transport transport;
	fg_cli_env env;
	FILE* output = NULL;
	FILE* errors = NULL;
	result r;
	size_t i;
	memset(&r, 0, sizeof r);
	for (i = 0; i < argc && i < MAX_ARGS; ++i)
	{
		(void)snprintf(storage[i], sizeof storage[i], "%s", args[i]);
		argv[i] = storage[i];
	}
	memset(&clock, 0, sizeof clock);
	w->steps = steps;
	w->count = count;
	w->next = 0;
	transport.get = replay;
	transport.post = NULL;
	transport.ctx = w;
	if (write_failure)
	{
		char path[MAX_ARG];
		path_of(w->t, path, sizeof path, "sec/tickers.json");
		output = dd_test_open(path, "rb");
		if (output != NULL)
		{
			DD_EXPECT(w->t, setvbuf(output, NULL, _IONBF, 0) == 0);
		}
	}
	else
	{
		output = dd_test_open("fg_cli_output.tmp", "w+b");
	}
	errors = dd_test_open("fg_cli_errors.tmp", "w+b");
	if (!DD_EXPECT(w->t, output != NULL && errors != NULL))
	{
		r.status = -1;
		if (output != NULL)
		{
			(void)fclose(output);
		}
		if (errors != NULL)
		{
			(void)fclose(errors);
		}
		return r;
	}
	memset(&env, 0, sizeof env);
	env.transport = &transport;
	env.clock = fg_test_clock_table(&clock);
	env.alloc = w->t->alloc;
	env.environment = lookup;
	env.environment_ctx = w;
	env.output = output;
	env.errors = errors;
	r.status = fg_cli_run((int)argc, argv, &env);
	DD_EXPECT_EQ_U64(w->t, count, w->next);
	if (write_failure)
	{
		DD_EXPECT_EQ_I64(w->t, DD_IO, r.status);
	}
	else
	{
		r.output = read_back(w, output);
	}
	r.errors = read_back(w, errors);
	DD_EXPECT(w->t, fclose(output) == 0 && fclose(errors) == 0);
	(void)remove("fg_cli_output.tmp");
	(void)remove("fg_cli_errors.tmp");
	DD_EXPECT(w->t, !fg_test_contains(r.errors, "cli-test-") && !fg_test_contains(r.output, "cli-test-fred"));
	DD_EXPECT(w->t, r.status == 0 ? r.errors.len == 0 : r.errors.len != 0);
	return r;
}

static fg_json* json(world* w, const result* r)
{
	fg_json* tree = NULL;
	DD_EXPECT_EQ_I64(w->t, 0, r->status);
	DD_EXPECT_OK(w->t, fg_json_parse(r->output, &w->arena, &tree, NULL));
	return tree;
}

static size_t lines(const result* r)
{
	size_t i;
	size_t n = 0;
	for (i = 0; i < r->output.len; ++i)
	{
		n += r->output.p[i] == '\n' ? 1u : 0u;
	}
	return n;
}

static fg_json* line(world* w, const result* r, size_t index)
{
	size_t i;
	size_t start = 0;
	size_t n = 0;
	fg_json* tree = NULL;
	for (i = 0; i < r->output.len; ++i)
	{
		if (r->output.p[i] != '\n')
		{
			continue;
		}
		if (n == index)
		{
			DD_EXPECT_OK(w->t, fg_json_parse(dd_string_make(r->output.p + start, i - start), &w->arena, &tree, NULL));
			return tree;
		}
		n += 1;
		start = i + 1;
	}
	DD_EXPECT(w->t, false);
	return NULL;
}

static const fg_json* get(world* w, const fg_json* tree, const char* key)
{
	const fg_json* v = fg_json_get(tree, text(key));
	DD_EXPECT(w->t, v != NULL);
	return v;
}

static void exact(world* w, const fg_json* tree, const char* key, const char* value)
{
	DD_EXPECT_STR(w->t, value, fg_json_number_text(get(w, tree, key)));
}

static void check_bool(world* w, const fg_json* tree, const char* key, bool expected)
{
	bool value = !expected;
	DD_EXPECT_OK(w->t, fg_json_bool(get(w, tree, key), &value, NULL));
	DD_EXPECT(w->t, value == expected);
}

static void world_open(dd_test* t, world* w)
{
	memset(w, 0, sizeof *w);
	w->t = t;
	w->environment = true;
	fg_test_arena(t, &w->arena);
}

static void world_close(world* w)
{
	dd_arena_free(&w->arena);
}

/* ---- Arguments ---------------------------------------------------------------------------------------------- */

static void cli_no_requests(dd_test* t)
{
	static const char* const invalid[][MAX_ARGS] =
		{{"cli", "ingest"},
	     {"cli", "analyze"},
	     {"cli", "score"},
	     {"cli", "llm"},
	     {"cli", "--help", "--api-key", "cli-test-fred-flag"},
	     {"cli", "sec", "unknown", "--help"},
	     {"cli", "sec", "tickers", "--api-key", "cli-test-fred-flag"},
	     {"cli", "sec", "map"},
	     {"cli", "sec", "map", "--ticker"},
	     {"cli", "sec", "map", "--ticker", "DEMO", "extra"},
	     {"cli", "sec", "map", "--ticker", "DEMO", "--ticker", "OTHER"},
	     {"cli", "sec", "filings", "--cik", "42"},
	     {"cli", "sec", "filings", "--cik", "42", "--since", "2023-02-29"},
	     {"cli", "sec", "filings", "--cik", "42", "--since", "2023-01-01", "--form", "10-Q", "--all-forms"},
	     {"cli", "sec", "document", "--cik", "42", "--accession", "bad", "--document", "quarter.htm"},
	     {"cli", "sec", "companyfacts", "--cik", "0"},
	     {"cli", "sec", "companyfacts", "--cik", "4x"},
	     {"cli", "sec", "companyfacts", "--cik", "12345678901"},
	     {"cli", "sec", "tickers", "--env-dir", "relative"},
	     {"cli", "sec", "tickers", "--env-dir", "C:relative"},
	     {"cli", "fred", "observations", "--series", "X", "--start", "2023-01-01"},
	     {"cli", "fred", "observations", "--series", "X", "--start", "2023-02-30", "--end", "2023-03-01"},
	     {"cli", "fred", "observations", "--series", "X", "--start", "2023-03-01", "--end", "2023-01-01"},
	     {"cli", "cftc"},
	     {"cli", "cftc", "--url", "https://example.test/data", "--file", "unused"},
	     {"cli", "finra", "--url", "https://example.test/data", "--delimiter", "pipe"},
	     {"cli", "finra", "--url", "https://example.test/data", "--known-at", "1e3"},
	     {"cli", "cftc", "--file", "unused", "--user-agent", "unused"},
	     {"cli", "finra", "--url", "http://example.test/data"},
	     {"cli", "convert"},
	     {"cli", "convert", "--file", "unused", "--env-dir", "C:\\"},
	     {"cli", "xbrl", "--file", "unused", "--help"}};
	static const char* const tickers[] = {"cli", "sec", "tickers"};
	static const char* const help[] = {"cli", "--help"};
	static const char* const fred[] = {"cli",     "fred",       "observations", "--series",  "X",
	                                   "--start", "2023-01-01", "--end",        "2023-02-01"};
	static const char* const group_help[] = {"cli", "fred", "--help"};
	static const char* const command_help[] = {"cli", "fred", "observations", "--help"};
	world w;
	result r;
	result other;
	fg_cli_env env;
	char* bad[2];
	char name[] = "cli";
	char command[] = "no-such-command";
	size_t i;
	world_open(t, &w);
	for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
	{
		size_t n = 0;
		while (n < MAX_ARGS && invalid[i][n] != NULL)
		{
			n += 1;
		}
		r = invoke(&w, invalid[i], n, NULL, 0, false);
		DD_EXPECT(t, r.status != 0 && r.output.len == 0);
	}
	/* The run refuses an environment without streams or, for a command, without an allocator. */
	bad[0] = name;
	bad[1] = command;
	memset(&env, 0, sizeof env);
	DD_EXPECT_EQ_I64(t, DD_INVALID_ARGUMENT, fg_cli_run(2, bad, &env));
	w.environment = false;
	r = invoke(&w, tickers, 3, NULL, 0, false);
	DD_EXPECT_EQ_I64(t, DD_INVALID_ARGUMENT, r.status);
	r = invoke(&w, help, 2, NULL, 0, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	DD_EXPECT(t, fg_test_contains(r.output, "output_type=4") && fg_test_contains(r.output, "--env-dir"));
	DD_EXPECT(t, fg_test_contains(r.output, "No inferred publication lag") &&
	                 fg_test_contains(r.output, "unrecognized options fail."));
	other = invoke(&w, help, 1, NULL, 0, false);
	DD_EXPECT(t, other.status == 0 && dd_string_eq(r.output, other.output));
	/* Help into output that cannot be written: invoke holds the run to DD_IO. */
	invoke(&w, help, 2, NULL, 0, true);
	r = invoke(&w, fred, sizeof fred / sizeof fred[0], NULL, 0, false);
	DD_EXPECT(t, r.status == DD_INVALID_ARGUMENT && r.output.len == 0);
	r = invoke(&w, group_help, 3, NULL, 0, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	r = invoke(&w, command_help, 4, NULL, 0, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	world_close(&w);
}

/* ---- SEC ---------------------------------------------------------------------------------------------------- */

static void cli_sec(dd_test* t)
{
	static const char* const argv[] = {"cli", "sec", "tickers"};
	static const char* const map[] = {"cli", "sec", "map", "--ticker", "demo/b"};
	static const char* const missing[] = {"cli", "sec", "map", "--ticker", "missing"};
	static const char* const facts[] = {"cli", "sec", "companyfacts", "--cik", "0000000042"};
	static const char* const filings[] = {"cli", "sec",     "filings",    "--cik",
	                                      "42",  "--since", "2022-01-01", "--recent-only"};
	static const char* const all_forms[] = {"cli", "sec",     "filings",    "--cik",
	                                        "42",  "--since", "2022-01-01", "--all-forms"};
	static const char* const one_form[] = {"cli",     "sec",        "filings", "--cik", "42",
	                                       "--since", "2022-01-01", "--form",  "10-K"};
	static const char* const document[] =
		{"cli", "sec", "document", "--cik", "42", "--accession", "0000000042-24-000001", "--document", "quarter.htm"};
	static const char* const markdown[] =
		{"cli", "sec", "markdown", "--cik", "42", "--accession", "0000000042-24-000001", "--document", "quarter.htm"};
	static const char* const xbrl[] =
		{"cli", "sec", "xbrl", "--cik", "42", "--accession", "0000000042-24-000001", "--document", "quarter.htm"};
	step tickers;
	step facts_step;
	step pages[2];
	step document_step;
	world w;
	result r;
	fg_json* tree;
	memset(&tickers, 0, sizeof tickers);
	tickers.url = "https://www.sec.gov/files/company_tickers.json";
	tickers.file = "sec/tickers.json";
	tickers.agent = "cli-test-agent-process";
	world_open(t, &w);
	r = invoke(&w, argv, 3, &tickers, 1, false);
	tree = json(&w, &r);
	DD_EXPECT_EQ_U64(t, 2, fg_json_size(tree));
	r = invoke(&w, map, 5, &tickers, 1, false);
	tree = json(&w, &r);
	exact(&w, tree, "cik", "43");
	r = invoke(&w, missing, 5, &tickers, 1, false);
	DD_EXPECT(t, r.status == DD_NOT_FOUND && r.output.len == 0);
	memset(&facts_step, 0, sizeof facts_step);
	facts_step.url = "/api/xbrl/companyfacts/CIK0000000042.json";
	facts_step.file = "sec/companyfacts.json";
	r = invoke(&w, facts, 5, &facts_step, 1, false);
	tree = json(&w, &r);
	DD_EXPECT(t, fg_json_type(get(&w, tree, "facts")) == FG_JSON_OBJECT);
	DD_EXPECT(t, fg_test_contains(r.output, "10000000000000001"));
	memset(pages, 0, sizeof pages);
	pages[0].url = "/submissions/CIK0000000042.json";
	pages[0].file = "sec/submissions.json";
	pages[1].url = "/submissions/CIK0000000042-submissions-001.json";
	pages[1].file = "sec/older.json";
	r = invoke(&w, filings, 7, pages, 2, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 2);
	tree = line(&w, &r, 0);
	exact(&w, tree, "cik", "42");
	DD_EXPECT_STR(t, "10-Q", fg_json_string(get(&w, tree, "form")));
	r = invoke(&w, filings, 8, pages, 1, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 1);
	r = invoke(&w, filings, 7, pages, 1, true);
	pages[1].http = 500;
	r = invoke(&w, filings, 7, pages, 2, false);
	DD_EXPECT(t, r.status == DD_REFUSED && lines(&r) == 1);
	pages[1].http = 200;
	r = invoke(&w, all_forms, 8, pages, 2, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) >= 2);
	r = invoke(&w, one_form, 9, pages, 2, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 1);
	tree = line(&w, &r, 0);
	DD_EXPECT_STR(t, "10-K", fg_json_string(get(&w, tree, "form")));
	memset(&document_step, 0, sizeof document_step);
	document_step.url = "/Archives/edgar/data/42/000000004224000001/quarter.htm";
	document_step.file = "sec/filing.htm";
	r = invoke(&w, document, 9, &document_step, 1, false);
	tree = json(&w, &r);
	DD_EXPECT(t, fg_test_contains(fg_json_string(get(&w, tree, "html")), "ix:"));
	r = invoke(&w, markdown, 9, &document_step, 1, false);
	DD_EXPECT(t, r.status == 0 && fg_test_contains(r.output, "## PART I"));
	r = invoke(&w, xbrl, 9, &document_step, 1, false);
	tree = json(&w, &r);
	DD_EXPECT_EQ_U64(t, 5, fg_json_size(tree));
	exact(&w, fg_json_at(tree, 0), "value", "84000e6");
	tickers.http = 429;
	r = invoke(&w, argv, 3, &tickers, 1, false);
	DD_EXPECT(t, r.status == DD_REFUSED && r.output.len == 0);
	tickers.http = 200;
	tickers.failure = DD_IO;
	r = invoke(&w, argv, 3, &tickers, 1, false);
	DD_EXPECT(t, r.status == DD_IO && r.output.len == 0);
	tickers.failure = DD_OK;
	tickers.file = NULL;
	tickers.body = "{";
	r = invoke(&w, argv, 3, &tickers, 1, false);
	DD_EXPECT(t, r.status == DD_MALFORMED && r.output.len == 0);
	world_close(&w);
}

/* ---- FRED --------------------------------------------------------------------------------------------------- */

static void cli_fred(dd_test* t)
{
	static const char* const argv[] = {"cli",     "fred",       "observations", "--series",   "JTSJOL",
	                                   "--start", "2023-01-01", "--end",        "2023-03-01", "--latest"};
	step first[2];
	step latest;
	world w;
	result r;
	fg_json* tree;
	memset(first, 0, sizeof first);
	first[0].url = "/fred/series/observations?";
	first[0].query = "output_type=4";
	first[0].query2 = "api_key=cli-test-fred-process";
	first[0].forbidden = "output_type=1";
	first[0].file = "sources/fred_first_1.json";
	first[1].url = "realtime_start=1776-07-04&realtime_end=9999-12-31";
	first[1].query = "offset=2";
	first[1].query2 = "limit=100000";
	first[1].file = "sources/fred_first_2.json";
	memset(&latest, 0, sizeof latest);
	latest.url = "output_type=1";
	latest.forbidden = "output_type=4";
	latest.file = "sources/fred_latest.json";
	world_open(t, &w);
	r = invoke(&w, argv, 9, first, 2, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 3);
	tree = line(&w, &r, 0);
	exact(&w, tree, "value", "10824");
	exact(&w, tree, "knowledge_time", "1678233600");
	check_bool(&w, tree, "is_first_release", true);
	tree = line(&w, &r, 1);
	DD_EXPECT(t, fg_json_type(get(&w, tree, "value")) == FG_JSON_NULL);
	check_bool(&w, tree, "has_value", false);
	r = invoke(&w, argv, 10, &latest, 1, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 1);
	tree = line(&w, &r, 0);
	exact(&w, tree, "value", "10318");
	DD_EXPECT(t, fg_json_type(get(&w, tree, "knowledge_time")) == FG_JSON_NULL);
	check_bool(&w, tree, "is_first_release", false);
	r = invoke(&w, argv, 9, first, 1, true);
	first[0].http = 403;
	r = invoke(&w, argv, 9, first, 1, false);
	DD_EXPECT(t, r.status == DD_REFUSED && r.output.len == 0);
	first[0].http = 200;
	first[1].http = 500;
	r = invoke(&w, argv, 9, first, 2, false);
	DD_EXPECT(t, r.status == DD_REFUSED && lines(&r) == 2);
	first[0].file = NULL;
	first[0].body = "{}";
	r = invoke(&w, argv, 9, first, 1, false);
	DD_EXPECT(t, r.status == DD_MALFORMED && r.output.len == 0);
	first[0].body = "{\"output_type\":4,\"count\":1,\"offset\":0,\"limit\":100000,\"observations\":["
					"{\"date\":\"2023-01-01\",\"realtime_start\":\"2023-03-08\","
					"\"realtime_end\":\"9999-12-31\",\"value\":\"10000000000000001.123456789\"}]}";
	r = invoke(&w, argv, 9, first, 1, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	tree = line(&w, &r, 0);
	exact(&w, tree, "value", "10000000000000001.123456789");
	world_close(&w);
}

/* ---- Positioning -------------------------------------------------------------------------------------------- */

static void cli_positioning(dd_test* t)
{
	char path[MAX_ARG];
	const char* cftc[] = {"cli",
	                      "cftc",
	                      "--url",
	                      "https://example.test/cftc.csv",
	                      "--known-date-column",
	                      "Published",
	                      "--market-contains",
	                      "NASDAQ"};
	const char* known[] = {"cli",       "cftc",       "--file",    path, "--known-date-column",
	                       "Published", "--known-at", "1678838400"};
	const char* finra[] = {"cli",      "finra", "--url", "https://example.test/finra.csv", "--known-date-column",
	                       "Published"};
	const char* tsv[] = {"cli", "finra", "--file", path, "--delimiter", "tsv"};
	step cot;
	step margin;
	step tsv_step;
	world w;
	result r;
	fg_json* tree;
	memset(&cot, 0, sizeof cot);
	cot.url = "https://example.test/cftc.csv";
	cot.file = "sources/cftc.csv";
	world_open(t, &w);
	r = invoke(&w, cftc, 8, &cot, 1, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 2);
	tree = line(&w, &r, 0);
	exact(&w, tree, "open_interest", "9007199254740993");
	exact(&w, tree, "knowledge_time", "1672963200");
	DD_EXPECT(t, fg_test_contains(fg_json_string(get(&w, tree, "market")), "\"FIXTURE\"\r\n"));
	tree = line(&w, &r, 1);
	DD_EXPECT(t, fg_json_type(get(&w, tree, "knowledge_time")) == FG_JSON_NULL);
	DD_EXPECT(t, fg_json_type(get(&w, tree, "dealer_long")) == FG_JSON_NULL);
	r = invoke(&w, cftc, 8, &cot, 1, true);
	path_of(t, path, sizeof path, "sources/cftc.csv");
	cftc[2] = "--file";
	cftc[3] = path;
	r = invoke(&w, cftc, 8, NULL, 0, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 2);
	r = invoke(&w, known, 8, NULL, 0, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 3);
	tree = line(&w, &r, 2);
	exact(&w, tree, "knowledge_time", "1678838400");
	memset(&margin, 0, sizeof margin);
	margin.url = "https://example.test/finra.csv";
	margin.file = "sources/finra.csv";
	r = invoke(&w, finra, 6, &margin, 1, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 3);
	tree = line(&w, &r, 0);
	exact(&w, tree, "debit_balances", "641236.5");
	DD_EXPECT_STR(t, "641,236.50", fg_json_string(get(&w, tree, "debit_text")));
	tree = line(&w, &r, 1);
	DD_EXPECT(t, fg_json_type(get(&w, tree, "debit_balances")) == FG_JSON_NULL);
	check_bool(&w, tree, "has_debit_balances", false);
	r = invoke(&w, finra, 6, &margin, 1, true);
	margin.http = 503;
	r = invoke(&w, finra, 6, &margin, 1, false);
	DD_EXPECT_EQ_I64(t, DD_REFUSED, r.status);
	margin.http = 200;
	margin.file = NULL;
	margin.body = "<html>not CSV</html>";
	r = invoke(&w, finra, 6, &margin, 1, false);
	DD_EXPECT_EQ_I64(t, DD_MALFORMED, r.status);
	path_of(t, path, sizeof path, "sources/finra.csv");
	finra[2] = "--file";
	finra[3] = path;
	r = invoke(&w, finra, 6, NULL, 0, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) == 3);
	path_of(t, path, sizeof path, "sources/finra.tsv");
	r = invoke(&w, tsv, 6, NULL, 0, false);
	DD_EXPECT(t, r.status == 0 && lines(&r) > 0);
	tsv[2] = "--url";
	tsv[3] = "https://example.test/finra.tsv";
	memset(&tsv_step, 0, sizeof tsv_step);
	tsv_step.url = "https://example.test/finra.tsv";
	tsv_step.file = "sources/finra.tsv";
	r = invoke(&w, tsv, 6, &tsv_step, 1, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	world_close(&w);
}

/* ---- Local files and credentials ---------------------------------------------------------------------------- */

static void cli_local_and_environment(dd_test* t)
{
	char path[MAX_ARG];
	char directory[MAX_ARG];
	const char* local[] = {"cli", "convert", "--file", path};
	const char* fred[] = {"cli",
	                      "fred",
	                      "observations",
	                      "--series",
	                      "JTSJOL",
	                      "--start",
	                      "2023-01-01",
	                      "--end",
	                      "2023-03-01",
	                      "--env-dir",
	                      directory,
	                      "--api-key",
	                      "cli-test-fred-flag",
	                      "--latest"};
	const char* sec[] = {"cli", "sec", "tickers", "--env-dir", directory, "--user-agent", "cli-test-agent-flag"};
	step s;
	world w;
	result r;
	fg_json* tree;
	world_open(t, &w);
	w.environment = false;
	path_of(t, path, sizeof path, "sec/filing.htm");
	r = invoke(&w, local, 4, NULL, 0, false);
	DD_EXPECT(t, r.status == 0 && fg_test_contains(r.output, "## PART I"));
	r = invoke(&w, local, 4, NULL, 0, true);
	local[1] = "xbrl";
	r = invoke(&w, local, 4, NULL, 0, false);
	tree = json(&w, &r);
	DD_EXPECT_EQ_U64(t, 5, fg_json_size(tree));
	r = invoke(&w, local, 4, NULL, 0, true);
	path_of(t, path, sizeof path, "cli/bad-xbrl.htm");
	r = invoke(&w, local, 4, NULL, 0, false);
	DD_EXPECT(t, r.status == DD_MALFORMED && r.output.len == 0);
	path_of(t, path, sizeof path, "cli/no-such-file.htm");
	r = invoke(&w, local, 4, NULL, 0, false);
	DD_EXPECT(t, r.status == DD_NOT_FOUND && r.output.len == 0);
	local[1] = "convert";
	r = invoke(&w, local, 4, NULL, 0, false);
	DD_EXPECT(t, r.status == DD_NOT_FOUND && r.output.len == 0);
	path_of(t, path, sizeof path, "cli/bad-xbrl.htm");
	local[1] = "cftc";
	r = invoke(&w, local, 4, NULL, 0, false);
	DD_EXPECT(t, r.status == DD_MALFORMED && r.output.len == 0);
	local[1] = "finra";
	r = invoke(&w, local, 4, NULL, 0, false);
	DD_EXPECT(t, r.status == DD_MALFORMED && r.output.len == 0);
	/* A flag wins over the process's environment and the .env; the process's over the .env. */
	memset(&s, 0, sizeof s);
	s.url = "output_type=1";
	s.query = "api_key=cli-test-fred-flag";
	s.file = "sources/fred_latest.json";
	path_of(t, directory, sizeof directory, "cli/env");
	r = invoke(&w, fred, 14, &s, 1, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	fred[11] = "--latest";
	s.query = "api_key=cli-test-fred-file";
	r = invoke(&w, fred, 12, &s, 1, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	w.environment = true;
	s.query = "api_key=cli-test-fred-process";
	r = invoke(&w, fred, 12, &s, 1, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	path_of(t, directory, sizeof directory, "cli/invalid-env");
	r = invoke(&w, fred, 12, NULL, 0, false);
	DD_EXPECT(t, r.status == DD_MALFORMED && r.output.len == 0);
	memset(&s, 0, sizeof s);
	s.url = "/files/company_tickers.json";
	s.file = "sec/tickers.json";
	s.agent = "cli-test-agent-flag";
	path_of(t, directory, sizeof directory, "cli/env");
	r = invoke(&w, sec, 7, &s, 1, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	w.environment = false;
	s.agent = "cli-test-agent-file";
	r = invoke(&w, sec, 5, &s, 1, false);
	DD_EXPECT_EQ_I64(t, 0, r.status);
	world_close(&w);
}

/* ---- A missing .env ---------------------------------------------------------------------------------------- */

/* A directory with no .env above it up to the drive's root, so the upward search finds nothing and reads nothing that
   is not the test's own. */
#if defined(_WIN32)
#define CLI_MISSING_ENV_DIR "C:\\findata-missing-env-dir"
#else
#define CLI_MISSING_ENV_DIR "/findata-missing-env-dir"
#endif

static void cli_missing_env_file(dd_test* t)
{
	static const char* const flag[] =
		{"cli", "sec", "tickers", "--env-dir", CLI_MISSING_ENV_DIR, "--user-agent", "cli-test-agent-flag"};
	static const char* const none[] = {"cli", "sec", "tickers", "--env-dir", CLI_MISSING_ENV_DIR};
	step tickers;
	world w;
	result r;
	fg_json* tree;
	memset(&tickers, 0, sizeof tickers);
	tickers.url = "/files/company_tickers.json";
	tickers.file = "sec/tickers.json";
	tickers.agent = "cli-test-agent-flag";
	world_open(t, &w);
	w.environment = false;
	r = invoke(&w, flag, 7, &tickers, 1, false);
	tree = json(&w, &r);
	DD_EXPECT_EQ_U64(t, 2, fg_json_size(tree));
	r = invoke(&w, none, 5, NULL, 0, false);
	DD_EXPECT(t, r.status == DD_INVALID_ARGUMENT && r.output.len == 0);
	world_close(&w);
}

static const dd_test_case cli_cases[] = {
	{"no_requests", cli_no_requests},
	{"sec", cli_sec},
	{"fred", cli_fred},
	{"positioning", cli_positioning},
	{"local_and_environment", cli_local_and_environment},
	{"missing_env_file", cli_missing_env_file},
};

const dd_test_suite fg_cli_suite = {"cli", cli_cases, sizeof cli_cases / sizeof cli_cases[0]};
