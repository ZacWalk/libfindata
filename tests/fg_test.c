/* fg_test.c - the suites' shared fixtures.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

static bool header_present(const fg_request* request, const char* name, const char* value)
{
	size_t i;
	for (i = 0; i < request->headers.len; ++i)
	{
		if (fg_test_is(request->headers.p[i].name, name) && fg_test_is(request->headers.p[i].value, value))
		{
			return true;
		}
	}
	return false;
}

dd_status fg_test_replay_get(void* ctx, const fg_request* request, fg_response* response, dd_error* error)
{
	fg_test_replay* replay = (fg_test_replay*)ctx;
	const fg_test_fixture* item;
	dd_status s;
	if (replay->next >= replay->count)
	{
		return dd_fail(error, DD_IO, dd_string_cstr("Unexpected fixture request"));
	}
	item = &replay->items[replay->next];
	replay->next += 1;
	if (!fg_test_is(request->url, item->url))
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("Fixture URL mismatch"));
	}
	if (item->required_header != NULL && !header_present(request, item->required_header, item->required_value))
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("Fixture header mismatch"));
	}
	response->http_status = item->status;
	s = dd_memory_file_write_at(&response->headers, 0, dd_string_bytes(dd_string_cstr(item->headers)));
	if (s == DD_OK)
	{
		s = dd_memory_file_write_at(&response->body, 0, dd_string_bytes(item->body));
	}
	return s == DD_OK ? DD_OK : dd_fail(error, s, dd_string_cstr("Fixture response could not be written"));
}

fg_transport fg_test_replay_transport(fg_test_replay* replay)
{
	fg_transport transport;
	transport.get = fg_test_replay_get;
	transport.post = NULL;
	transport.ctx = replay;
	return transport;
}

static uint64_t clock_now(void* ctx)
{
	return ((fg_test_clock*)ctx)->now;
}

static void clock_sleep(void* ctx, uint32_t ms)
{
	fg_test_clock* clock = (fg_test_clock*)ctx;
	if (clock->sleep_count < sizeof clock->sleeps / sizeof clock->sleeps[0])
	{
		clock->sleeps[clock->sleep_count] = ms;
		clock->sleep_count += 1;
	}
	switch (clock->mode)
	{
	case FG_TEST_CLOCK_SLEEPS: clock->now += ms; break;
	case FG_TEST_CLOCK_STUCK: break;
	case FG_TEST_CLOCK_BACK: clock->now -= 1; break;
	case FG_TEST_CLOCK_CREEPS: clock->now += 1; break;
	}
}

fg_clock fg_test_clock_table(fg_test_clock* clock)
{
	fg_clock c;
	c.now_ms = clock_now;
	c.sleep_ms = clock_sleep;
	c.ctx = clock;
	return c;
}

void fg_test_arena(dd_test* t, dd_arena* arena)
{
	dd_arena_init_growable(arena, t->alloc, 0);
}

static uint64_t still_now(void* ctx)
{
	(void)ctx;
	return 0;
}

static void still_sleep(void* ctx, uint32_t ms)
{
	(void)ctx;
	(void)ms;
}

fg_clock fg_test_still_clock(void)
{
	fg_clock c;
	c.now_ms = still_now;
	c.sleep_ms = still_sleep;
	c.ctx = NULL;
	return c;
}

dd_status fg_test_client(dd_test* t, const fg_transport* transport, const char* user_agent, fg_client** out)
{
	fg_client_config config;
	memset(&config, 0, sizeof config);
	config.transport = transport;
	config.clock = fg_test_still_clock();
	config.user_agent = dd_string_cstr(user_agent);
	return fg_client_create(&config, t->alloc, out, NULL);
}

dd_string fg_test_text(dd_test* t, const char* name)
{
	return dd_string_of_bytes(dd_test_fixture(t, name));
}

bool fg_test_contains(dd_string text, const char* needle)
{
	size_t n = strlen(needle);
	size_t i;
	if (n == 0)
	{
		return true;
	}
	for (i = 0; i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle, n) == 0)
		{
			return true;
		}
	}
	return false;
}

bool fg_test_is(dd_string text, const char* literal)
{
	return dd_string_eq(text, dd_string_cstr(literal));
}

dd_string fg_test_bad_string(size_t len)
{
	dd_string s;
	s.p = NULL;
	s.len = len;
	return s;
}

dd_string fg_test_body(const fg_response* response)
{
	return dd_string_make(response->body.p, response->body.len);
}

dd_string fg_test_headers(const fg_response* response)
{
	return dd_string_make(response->headers.p, response->headers.len);
}

dd_status fg_test_put(dd_memory_file* out, const char* literal)
{
	return dd_memory_file_write_at(out, (uint64_t)out->len, dd_string_bytes(dd_string_cstr(literal)));
}
