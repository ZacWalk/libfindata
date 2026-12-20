/* core_tests.c - the client: requests, their checks and policy, SEC's pacing, URL encoding, and the instance and its
   results in the caller's memory.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

/* A transport that records what it is asked and answers what it is told to. */
typedef struct recorder
{
	fg_test_clock* clock; /* null: every start is 0 */
	uint64_t starts[32];
	size_t calls;
	bool post;
	int32_t code; /* 0: 200 */
	size_t seen_limit;
	uint32_t seen_timeout;
	dd_status failure;
	uint8_t body[64];
	size_t body_len;
	char agent[128];
	const char* response_body; /* null: "fixture response" */
} recorder;

static dd_status record_request(recorder* r, const fg_request* request, fg_response* response, bool post,
                                dd_error* error)
{
	const char* body = r->response_body != NULL ? r->response_body : "fixture response";
	size_t i;
	dd_status s;
	if (r->calls < 32)
	{
		r->starts[r->calls] = r->clock != NULL ? r->clock->now : 0;
	}
	r->calls += 1;
	r->post = post;
	r->seen_limit = request->max_bytes;
	r->seen_timeout = request->timeout_ms;
	r->body_len = request->body.len < sizeof r->body ? request->body.len : sizeof r->body;
	if (r->body_len != 0)
	{
		memcpy(r->body, request->body.p, r->body_len);
	}
	r->agent[0] = '\0';
	for (i = 0; i < request->headers.len; ++i)
	{
		const fg_header* h = &request->headers.p[i];
		if (fg_test_is(h->name, "User-Agent") || fg_test_is(h->name, "user-agent"))
		{
			size_t n = h->value.len < sizeof r->agent - 1 ? h->value.len : sizeof r->agent - 1;
			if (n != 0)
			{
				memcpy(r->agent, h->value.p, n);
			}
			r->agent[n] = '\0';
		}
	}
	response->http_status = r->code != 0 ? r->code : 200;
	s = dd_memory_file_write_at(&response->body, 0, dd_string_bytes(dd_string_cstr(body)));
	if (s == DD_OK)
	{
		s = dd_memory_file_write_at(&response->headers, 0,
		                            dd_string_bytes(dd_string_cstr("Set-Cookie: A=seed; Secure\r\n")));
	}
	if (s != DD_OK)
	{
		return dd_fail(error, s, dd_string_cstr("fixture write failed"));
	}
	return r->failure != DD_OK ? dd_fail(error, r->failure, dd_string_cstr("fixture failure 123")) : DD_OK;
}

static dd_status record_get(void* ctx, const fg_request* request, fg_response* response, dd_error* error)
{
	return record_request((recorder*)ctx, request, response, false, error);
}

static dd_status record_post(void* ctx, const fg_request* request, fg_response* response, dd_error* error)
{
	return record_request((recorder*)ctx, request, response, true, error);
}

static fg_transport recorder_transport(recorder* r)
{
	fg_transport transport;
	transport.get = record_get;
	transport.post = record_post;
	transport.ctx = r;
	return transport;
}

static fg_header_list headers_of(const fg_header* p, size_t len)
{
	fg_header_list list;
	list.p = p;
	list.len = len;
	return list;
}

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

/* ---- Text --------------------------------------------------------------------------------------------------- */

static void core_text(dd_test* t)
{
	static const uint8_t binary[] = {'a', 0, 'b'};
	uint8_t small[4];
	dd_memory_file out;
	dd_arena arena;
	dd_error error;
	fg_test_arena(t, &arena);
	dd_memory_file_growable(&out, &arena);
	DD_EXPECT_OK(t, fg_url_encode(text("a b/\xc3\xa9?"), &out, &error));
	DD_EXPECT_STR(t, "a%20b%2F%C3%A9%3F", dd_string_make(out.p, out.len));
	out.len = 0;
	DD_EXPECT_OK(t, fg_url_encode(dd_string_make(binary, sizeof binary), &out, &error));
	DD_EXPECT_STR(t, "a%00b", dd_string_make(out.p, out.len));
	DD_EXPECT_STATUS(t, DD_LIMIT, fg_url_encode(dd_string_make(binary, SIZE_MAX), &out, &error));
	DD_EXPECT_STR(t, "a%00b", dd_string_make(out.p, out.len));
	DD_EXPECT_OK(t, fg_url_encode(text("AZaz09-_.~"), &out, &error));
	DD_EXPECT_STR(t, "a%00bAZaz09-_.~", dd_string_make(out.p, out.len));
	DD_EXPECT_OK(t, fg_url_encode(dd_string_make(NULL, 0), &out, &error));
	DD_EXPECT_EQ_U64(t, 15, out.len);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_url_encode(fg_test_bad_string(1), &out, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_url_encode(text("x"), NULL, &error));
	/* A fixed output that cannot hold the whole encoding keeps the length it had. */
	dd_memory_file_fixed(&out, dd_slice_u8_make(small, sizeof small), 1);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, fg_url_encode(text("a b"), &out, &error));
	DD_EXPECT_EQ_U64(t, 1, out.len);
	DD_EXPECT(t, error.status == DD_TOO_SMALL && error.text[0] != '\0');
	DD_EXPECT(t, fg_utf8_valid(text("\xc3\xa9\xe2\x82\xac"), true));
	DD_EXPECT(t, !fg_utf8_valid(dd_string_make(binary, sizeof binary), false));
	DD_EXPECT(t, !fg_utf8_valid(text("\xc0\xaf"), false));
	DD_EXPECT(t, !fg_utf8_valid(text("tab\tcontrol"), true) && fg_utf8_valid(text("tab\tcontrol"), false));
	DD_EXPECT(t, fg_ascii_iequal(text("User-AGENT"), "user-agent") && !fg_ascii_iequal(text("user"), "user-agent"));
	dd_arena_free(&arena);
}

/* ---- Requests ----------------------------------------------------------------------------------------------- */

static void core_requests(dd_test* t)
{
	static const char* const invalid_urls[] = {"",
	                                           "file:///secret",
	                                           "http://example.com/",
	                                           "ftp://example.com/",
	                                           "https://user:password@example.com/",
	                                           "https://example.com/\r\nX: a",
	                                           "https://example.com/a b",
	                                           "https://example.com\\@evil.test/",
	                                           "https://example.com/#fragment",
	                                           "https://example.com:0/",
	                                           "https://example.com:65536/",
	                                           "https://example.com:/",
	                                           "https://example.com:abc/",
	                                           "https:///x",
	                                           "https://.example.com/",
	                                           "https://example..com/",
	                                           "https://example.com./",
	                                           "https://-example.com/",
	                                           "https://example-.com/",
	                                           "https://example.com/%G0",
	                                           "https://example.com/%",
	                                           "https://example.com/\xc0\xaf",
	                                           "https://[::1",
	                                           "https://[::g]/",
	                                           "http://127.0.0.1.evil.test/",
	                                           "http://localhost.evil.test/",
	                                           "http://127.1/"};
	static const uint8_t binary[] = {'a', 0, 'b'};
	static const uint8_t nul_url[] = "https://example.com/\0secret";
	static const uint8_t nul_value[] = {'n', 'u', 'l', 0, 'v'};
	recorder r;
	fg_transport transport;
	fg_client* client = NULL;
	fg_client_config config;
	fg_response response;
	dd_error error;
	dd_arena arena;
	fg_header header;
	fg_header_list none = headers_of(NULL, 0);
	size_t i;
	size_t calls;
	memset(&r, 0, sizeof r);
	transport = recorder_transport(&r);
	header.name = text("X-API-Key");
	header.value = text("private-value");
	fg_test_arena(t, &arena);
	if (!DD_EXPECT_OK(t, fg_test_client(t, &transport, NULL, &client)))
	{
		dd_arena_free(&arena);
		return;
	}
	DD_EXPECT_OK(t, fg_get(client, text("https://example.com/path?x=1"), headers_of(&header, 1), &arena, &response,
	                       &error));
	DD_EXPECT(t, !r.post && r.calls == 1 && response.http_status == 200);
	DD_EXPECT(t, r.seen_limit == (size_t)FG_DEFAULT_MAX_RESPONSE && r.seen_timeout == (uint32_t)FG_DEFAULT_TIMEOUT_MS);
	DD_EXPECT_STR(t, "fixture response", fg_test_body(&response));
	DD_EXPECT_EQ_I64(t, 200, fg_client_http_status(client));
	DD_EXPECT_OK(t, fg_post(client, text("https://example.com/post"), headers_of(&header, 1),
	                        dd_string_make(binary, sizeof binary), &arena, &response, &error));
	DD_EXPECT(t, r.post && r.body_len == sizeof binary && memcmp(r.body, binary, sizeof binary) == 0);
	DD_EXPECT_OK(t, fg_post(client, text("https://example.com/post"), none, dd_string_make(NULL, 0), &arena, &response,
	                        &error));
	DD_EXPECT(t, r.post && r.body_len == 0);
	for (i = 0; i < sizeof invalid_urls / sizeof invalid_urls[0]; ++i)
	{
		calls = r.calls;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 fg_get(client, text(invalid_urls[i]), none, &arena, &response, &error));
		DD_EXPECT_EQ_U64(t, calls, r.calls);
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_get(client, dd_string_make(nul_url, sizeof nul_url - 1), none, &arena, &response, &error));
	DD_EXPECT_OK(t, fg_get(client, dd_string_make((const uint8_t*)"https://example.com/suffix", 19), none, &arena,
	                       &response, &error));
	DD_EXPECT_OK(t, fg_get(client, text("http://localhost:1234/"), none, &arena, &response, &error));
	DD_EXPECT_OK(t, fg_get(client, text("http://127.0.0.1:1234/"), none, &arena, &response, &error));
	DD_EXPECT_OK(t, fg_get(client, text("http://[::1]:1234/"), none, &arena, &response, &error));
	calls = r.calls;
	header.name = text("Bad Header");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_get(client, text("https://example.com"), headers_of(&header, 1), &arena, &response, &error));
	header.name = text("X-Test\r\nEvil");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_get(client, text("https://example.com"), headers_of(&header, 1), &arena, &response, &error));
	header.name = text("X-Test");
	header.value = text("value\r\nEvil: bad");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_get(client, text("https://example.com"), headers_of(&header, 1), &arena, &response, &error));
	header.value = dd_string_make(nul_value, sizeof nul_value);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_get(client, text("https://example.com"), headers_of(&header, 1), &arena, &response, &error));
	header.name = text("Host");
	header.value = text("evil.test");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_get(client, text("https://example.com"), headers_of(&header, 1), &arena, &response, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_get(client, text("https://example.com"), headers_of(NULL, 1), &arena, &response, &error));
	DD_EXPECT_STATUS(t, DD_LIMIT,
	                 fg_get(client, text("https://example.com"), headers_of(&header, SIZE_MAX), &arena, &response,
	                        &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_post(client, text("https://example.com"), none, fg_test_bad_string(1), &arena, &response,
	                         &error));
	DD_EXPECT_EQ_U64(t, calls, r.calls);
	r.code = 404;
	DD_EXPECT_STATUS(t, DD_REFUSED,
	                 fg_get(client, text("https://example.test/missing"), none, &arena, &response, &error));
	DD_EXPECT(t, response.http_status == 404 && fg_client_http_status(client) == 404 && error.status == DD_REFUSED);
	DD_EXPECT(t, response.body.len != 0 && fg_test_contains(fg_test_headers(&response), "Set-Cookie: A=seed"));
	DD_EXPECT(t, strstr(error.text, "private-value") == NULL && strstr(error.text, "fixture response") == NULL);
	r.code = 302;
	DD_EXPECT_STATUS(t, DD_REFUSED,
	                 fg_get(client, text("https://example.com/redirect"), none, &arena, &response, &error));
	DD_EXPECT_EQ_I64(t, 302, fg_client_http_status(client));
	r.code = 99;
	DD_EXPECT_STATUS(t, DD_REFUSED, fg_get(client, text("https://example.com"), none, &arena, &response, &error));
	r.code = 500;
	r.failure = DD_IO;
	DD_EXPECT_STATUS(t, DD_IO, fg_get(client, text("https://example.com"), none, &arena, &response, &error));
	DD_EXPECT(t, error.status == DD_IO && strcmp(error.text, "fixture failure 123") == 0);
	DD_EXPECT(t, response.http_status == 500 && fg_client_http_status(client) == 500 && response.body.len != 0);
	r.failure = DD_OK;
	r.code = 204;
	r.response_body = "";
	DD_EXPECT_OK(t, fg_get(client, text("https://example.com"), none, &arena, &response, &error));
	DD_EXPECT(t, response.http_status == 204 && response.body.len == 0);
	fg_client_destroy(client, t->alloc);
	client = NULL;
	memset(&config, 0, sizeof config);
	config.transport = &transport;
	config.clock = fg_test_still_clock();
	config.max_response_bytes = 32;
	config.timeout_ms = 750;
	config.user_agent = text("research-client");
	if (DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &client, &error)))
	{
		r.response_body = "01234567890123456789012345678901";
		DD_EXPECT_OK(t, fg_get(client, text("https://example.com"), none, &arena, &response, &error));
		DD_EXPECT(t, r.seen_limit == 32 && r.seen_timeout == 750);
		DD_EXPECT(t, strcmp(r.agent, "research-client") == 0);
		header.name = text("user-agent");
		header.value = text("explicit-agent");
		DD_EXPECT_OK(t, fg_get(client, text("https://example.com"), headers_of(&header, 1), &arena, &response, &error));
		DD_EXPECT(t, strcmp(r.agent, "explicit-agent") == 0);
		r.response_body = "012345678901234567890123456789012";
		DD_EXPECT_STATUS(t, DD_LIMIT, fg_get(client, text("https://example.com"), none, &arena, &response, &error));
		DD_EXPECT(t, response.body.len <= 32 && error.status == DD_LIMIT);
		fg_client_destroy(client, t->alloc);
		client = NULL;
	}
	transport.post = NULL;
	if (DD_EXPECT_OK(t, fg_test_client(t, &transport, NULL, &client)))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 fg_post(client, text("https://example.com"), none, text(""), &arena, &response, &error));
		fg_client_destroy(client, t->alloc);
	}
	dd_arena_free(&arena);
}

/* ---- SEC's pacing ------------------------------------------------------------------------------------------- */

static void core_sec(dd_test* t)
{
	static const char* const invalid[] =
		{"https://sec.gov.evil.test/", "https://evilsec.gov/", "https://sec.gov@evil.test/",
	     "https://evil.test/",         "http://sec.gov/",      "https://sec.gov:444/",
	     "http://127.0.0.1/",          "https://sec.gov./"};
	recorder r;
	fg_test_clock clock;
	fg_transport transport;
	fg_client_config config;
	fg_client* client = NULL;
	fg_response response;
	dd_error error;
	dd_arena arena;
	size_t calls;
	size_t i;
	memset(&r, 0, sizeof r);
	memset(&clock, 0, sizeof clock);
	r.clock = &clock;
	transport = recorder_transport(&r);
	fg_test_arena(t, &arena);
	memset(&config, 0, sizeof config);
	config.transport = &transport;
	config.clock = fg_test_clock_table(&clock);
	config.clock.sleep_ms = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_client_create(&config, t->alloc, &client, &error));
	DD_EXPECT(t, client == NULL);
	config.clock = fg_test_clock_table(&clock);
	if (DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &client, &error)))
	{
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 fg_sec_get(client, text("https://data.sec.gov/x"), &arena, &response, &error));
		DD_EXPECT_EQ_U64(t, 0, r.calls);
		fg_client_destroy(client, t->alloc);
		client = NULL;
	}
	config.user_agent = text("configured-by-the-caller");
	if (!DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &client, &error)))
	{
		dd_arena_free(&arena);
		return;
	}
	DD_EXPECT_OK(t, fg_sec_get(client, text("https://data.sec.gov/x"), &arena, &response, &error));
	DD_EXPECT_OK(t, fg_sec_get(client, text("https://www.sec.gov/y"), &arena, &response, &error));
	DD_EXPECT(t, r.calls == 2 && r.starts[0] == 0 && r.starts[1] == 120);
	DD_EXPECT(t, clock.sleep_count == 1 && clock.sleeps[0] == 120);
	DD_EXPECT(t, strcmp(r.agent, "configured-by-the-caller") == 0);
	clock.now += 40;
	DD_EXPECT_OK(t, fg_sec_get(client, text("https://SEC.GOV:443/z"), &arena, &response, &error));
	DD_EXPECT(t, r.starts[2] == 240 && clock.sleeps[1] == 80);
	clock.now += 1000;
	DD_EXPECT_OK(t, fg_sec_get(client, text("https://www.sec.gov/z"), &arena, &response, &error));
	DD_EXPECT(t, clock.sleep_count == 2 && r.starts[3] == 1240);
	r.failure = DD_IO;
	DD_EXPECT_STATUS(t, DD_IO, fg_sec_get(client, text("https://www.sec.gov/z"), &arena, &response, &error));
	r.failure = DD_OK;
	DD_EXPECT_OK(t, fg_sec_get(client, text("https://www.sec.gov/z"), &arena, &response, &error));
	DD_EXPECT_EQ_U64(t, 120, r.starts[5] - r.starts[4]);
	for (i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
	{
		calls = r.calls;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_sec_get(client, text(invalid[i]), &arena, &response, &error));
		DD_EXPECT_EQ_U64(t, calls, r.calls);
	}
	calls = r.calls;
	clock.now -= 1;
	DD_EXPECT_STATUS(t, DD_IO, fg_sec_get(client, text("https://www.sec.gov/z"), &arena, &response, &error));
	DD_EXPECT_EQ_U64(t, calls, r.calls);
	clock.now += 1;
	clock.mode = FG_TEST_CLOCK_STUCK;
	DD_EXPECT_STATUS(t, DD_IO, fg_sec_get(client, text("https://www.sec.gov/z"), &arena, &response, &error));
	DD_EXPECT_EQ_U64(t, calls, r.calls);
	clock.mode = FG_TEST_CLOCK_BACK;
	DD_EXPECT_STATUS(t, DD_IO, fg_sec_get(client, text("https://www.sec.gov/z"), &arena, &response, &error));
	DD_EXPECT_EQ_U64(t, calls, r.calls);
	clock.now += 1;
	clock.mode = FG_TEST_CLOCK_CREEPS;
	DD_EXPECT_OK(t, fg_sec_get(client, text("https://www.sec.gov/z"), &arena, &response, &error));
	DD_EXPECT(t, r.starts[6] - r.starts[5] >= 120);
	fg_client_destroy(client, t->alloc);
	dd_arena_free(&arena);
}

static void core_shared_fixture(dd_test* t)
{
	static const fg_test_fixture item =
		{"https://fixture.example/value", DD_STR("value"), 200, "", "User-Agent", "fixture-client"};
	fg_test_replay replay;
	fg_transport transport;
	fg_client* client = NULL;
	fg_response response;
	dd_arena arena;
	memset(&replay, 0, sizeof replay);
	replay.items = &item;
	replay.count = 1;
	transport = fg_test_replay_transport(&replay);
	fg_test_arena(t, &arena);
	if (DD_EXPECT_OK(t, fg_test_client(t, &transport, "fixture-client", &client)))
	{
		DD_EXPECT_OK(t, fg_get(client, text(item.url), headers_of(NULL, 0), &arena, &response, NULL));
		DD_EXPECT(t, replay.next == 1 && response.http_status == 200);
		DD_EXPECT_STR(t, "value", fg_test_body(&response));
		fg_client_destroy(client, t->alloc);
	}
	dd_arena_free(&arena);
}

/* ---- The instance and its results --------------------------------------------------------------------------- */

static void core_client_instance(dd_test* t)
{
	uint64_t block[256];
	recorder r;
	fg_transport transport;
	fg_transport empty;
	fg_client_config config;
	fg_client* client = NULL;
	fg_response response;
	dd_arena arena;
	uint8_t agent[FG_MAX_USER_AGENT + 1];
	size_t size;
	memset(&r, 0, sizeof r);
	memset(&empty, 0, sizeof empty);
	transport = recorder_transport(&r);
	memset(&config, 0, sizeof config);
	config.transport = &transport;
	config.clock = fg_test_still_clock();
	config.user_agent = text("instance-test");
	size = fg_client_size(&config);
	DD_EXPECT(t, size != 0 && size % 8 == 0 && size <= sizeof block);
	/* In a block the caller gives, the client allocates nothing. */
	DD_EXPECT_OK(t, fg_client_init(dd_slice_u8_make((uint8_t*)block, sizeof block), &config, &client, NULL));
	DD_EXPECT_EQ_U64(t, 0, t->tally.asked);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 fg_client_init(dd_slice_u8_make((uint8_t*)block, size - 1), &config, &client, NULL));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 fg_client_init(dd_slice_u8_make((uint8_t*)block + 4, sizeof block - 8), &config, &client, NULL));
	/* Its responses grow in the caller's arena: a fixed one too small refuses, its budget reached. */
	dd_arena_init(&arena, dd_slice_u8_make((uint8_t*)block + size, 64));
	DD_EXPECT_STATUS(t, DD_LIMIT,
	                 fg_get(client, text("https://example.com"), headers_of(NULL, 0), &arena, &response, NULL));
	DD_EXPECT(t, strcmp(r.agent, "instance-test") == 0);
	/* Configurations it refuses. */
	config.transport = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_client_create(&config, t->alloc, &client, NULL));
	config.transport = &empty;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_client_create(&config, t->alloc, &client, NULL));
	config.transport = &transport;
	config.clock.now_ms = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_client_create(&config, t->alloc, &client, NULL));
	config.clock = fg_test_still_clock();
	config.user_agent = text("   ");
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_client_create(&config, t->alloc, &client, NULL));
	memset(agent, 'a', sizeof agent);
	config.user_agent = dd_string_make(agent, sizeof agent);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_client_create(&config, t->alloc, &client, NULL));
	config.user_agent = dd_string_make(agent, FG_MAX_USER_AGENT);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_client_create(&config, NULL, &client, NULL));
	if (DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &client, NULL)))
	{
		DD_EXPECT_EQ_U64(t, 1, t->tally.live_count);
		fg_client_destroy(client, t->alloc);
	}
	fg_client_destroy(NULL, t->alloc);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
}

typedef struct refuse_context
{
	recorder* r;
	fg_transport* transport;
} refuse_context;

/* A client made, used and destroyed, every byte from alloc. */
static dd_status client_round_trip(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	refuse_context* c = (refuse_context*)ctx;
	fg_client_config config;
	fg_client* client = NULL;
	fg_response response;
	dd_arena arena;
	dd_status s;
	(void)t;
	memset(&config, 0, sizeof config);
	config.transport = c->transport;
	config.clock = fg_test_still_clock();
	config.user_agent = text("refuse-each");
	s = fg_client_create(&config, alloc, &client, NULL);
	if (s != DD_OK)
	{
		return s;
	}
	dd_arena_init_growable(&arena, alloc, 256);
	s = fg_get(client, text("https://example.com/a"), headers_of(NULL, 0), &arena, &response, NULL);
	if (s == DD_OK)
	{
		s = fg_post(client, text("https://example.com/b"), headers_of(NULL, 0), text("body"), &arena, &response, NULL);
	}
	dd_arena_free(&arena);
	fg_client_destroy(client, alloc);
	return s;
}

static void core_refuse_each(dd_test* t)
{
	recorder r;
	fg_transport transport;
	refuse_context c;
	memset(&r, 0, sizeof r);
	transport = recorder_transport(&r);
	c.r = &r;
	c.transport = &transport;
	dd_test_refuse_each(t, client_round_trip, &c);
}

static const dd_test_case core_cases[] = {
	{"text", core_text},
	{"requests", core_requests},
	{"sec", core_sec},
	{"shared_fixture", core_shared_fixture},
	{"client_instance", core_client_instance},
	{"refuse_each", core_refuse_each},
};

const dd_test_suite fg_core_suite = {"core", core_cases, sizeof core_cases / sizeof core_cases[0]};
