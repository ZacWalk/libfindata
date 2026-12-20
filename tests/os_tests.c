/* os_tests.c - findata_os: whole-file reads, the system's transport refusing what it must, and - when
   tests/transport-loopback.ps1 gives --loopback - the transport against a server on the loopback interface.
   Files are made in the test's own working directory, which CTest gives each suite.
   SPDX-License-Identifier: MIT */

#include "fg_test.h"

#include "fg_os.h"

static dd_string text(const char* s)
{
	return dd_string_cstr(s);
}

static fg_header_list headers_of(const fg_header* p, size_t len)
{
	fg_header_list list;
	list.p = p;
	list.len = len;
	return list;
}

static bool write_file(const char* path, dd_view_u8 bytes)
{
	FILE* f = dd_test_open(path, "wb");
	bool ok;
	if (f == NULL)
	{
		return false;
	}
	ok = bytes.len == 0 || fwrite(bytes.p, 1, bytes.len, f) == bytes.len;
	return fclose(f) == 0 && ok;
}

static void os_files(dd_test* t)
{
	static const uint8_t bytes[] = {'a', 0, 'b', 0xff};
	static const uint8_t nul_path[] = {'n', 'a', 'm', 'e', 0, 'h'};
	char path[4096];
	dd_arena arena;
	dd_arena_mark mark;
	dd_string data = dd_string_make(NULL, 0);
	dd_error error;
	fg_test_arena(t, &arena);
	if (!DD_EXPECT(t, write_file("fg_os_file.bin", dd_view_u8_make(bytes, sizeof bytes))))
	{
		dd_arena_free(&arena);
		return;
	}
	DD_EXPECT_OK(t, fg_os_read_file(text("fg_os_file.bin"), sizeof bytes, &arena, &data, &error));
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes, sizeof bytes), dd_string_bytes(data));
	DD_EXPECT(t, data.p != NULL && data.p[data.len] == 0);
	mark = dd_arena_save(&arena);
	DD_EXPECT_STATUS(t, DD_LIMIT, fg_os_read_file(text("fg_os_file.bin"), 3, &arena, &data, &error));
	DD_EXPECT(t, arena.used == mark.used && arena.chunks == mark.chunks);
	DD_EXPECT_EQ_U64(t, sizeof bytes, data.len);
	DD_EXPECT_OK(t, fg_os_read_file(text("fg_os_file.bin"), 0, &arena, &data, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_os_read_file(fg_test_bad_string(1), 0, &arena, &data, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_os_read_file(dd_string_make(nul_path, sizeof nul_path), 0, &arena, &data, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_os_read_file(text(""), 0, &arena, &data, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_os_read_file(text("fg_os_file.bin"), 0, NULL, &data, &error));
	DD_EXPECT(t, remove("fg_os_file.bin") == 0);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, fg_os_read_file(text("fg_os_file.bin"), 0, &arena, &data, &error));
	DD_EXPECT(t, strstr(error.text, "OS error") != NULL && data.len == sizeof bytes);
	/* A UTF-8 name reaches the system's wide API intact. */
	if (DD_EXPECT(t, t->data_dir != NULL))
	{
		(void)snprintf(path, sizeof path, "%s/utf8-\xce\xbb.txt", t->data_dir);
		DD_EXPECT_OK(t, fg_os_read_file(text(path), 2, &arena, &data, &error));
		DD_EXPECT_STR(t, "\xce\xbb", data);
	}
	DD_EXPECT_STATUS(t, DD_IO, fg_os_read_file(text("."), 1, &arena, &data, &error));
	dd_arena_free(&arena);
}

static void os_read_file_memory(dd_test* t)
{
	uint8_t block[96];
	dd_arena arena;
	dd_string data = dd_string_make(NULL, 0);
	dd_error error;
	uint8_t big[300];
	memset(big, 'x', sizeof big);
	if (!DD_EXPECT(t, write_file("fg_os_big.bin", dd_view_u8_make(big, sizeof big))))
	{
		return;
	}
	/* A fixed arena too small for the file refuses, its budget reached, and is as it was. */
	dd_arena_init(&arena, dd_slice_u8_make(block, sizeof block));
	DD_EXPECT_STATUS(t, DD_LIMIT, fg_os_read_file(text("fg_os_big.bin"), 0, &arena, &data, &error));
	DD_EXPECT_EQ_U64(t, 0, arena.used);
	DD_EXPECT(t, !arena.failed);
	DD_EXPECT(t, remove("fg_os_big.bin") == 0);
}

static void os_native_validation(dd_test* t)
{
	fg_transport transport;
	fg_request request;
	fg_response response;
	fg_header bad;
	dd_arena arena;
	dd_error error;
	size_t i;
	bad.name = text("X-Test");
	bad.value = text("evil\r\nHeader: value");
	fg_test_arena(t, &arena);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_os_transport_open(t->alloc, NULL, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, fg_os_transport_open(NULL, &transport, &error));
	for (i = 0; i < 3; ++i)
	{
		if (!DD_EXPECT_OK(t, fg_os_transport_open(t->alloc, &transport, &error)))
		{
			break;
		}
		if (!DD_EXPECT(t, transport.ctx != NULL && transport.get != NULL && transport.post != NULL))
		{
			fg_os_transport_close(&transport, t->alloc);
			break;
		}
		fg_response_init(&response, &arena);
		memset(&request, 0, sizeof request);
		request.url = text("http://external.example/");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, transport.get(transport.ctx, &request, &response, &error));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, transport.post(transport.ctx, &request, &response, &error));
		request.url = text("https://example.com");
		request.headers = headers_of(&bad, 1);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, transport.get(transport.ctx, &request, &response, &error));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, transport.post(transport.ctx, &request, &response, &error));
		request.headers = headers_of(NULL, 0);
		request.body = text("GET body not allowed");
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, transport.get(transport.ctx, &request, &response, &error));
		request.body = dd_string_make(NULL, 0);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, transport.get(NULL, &request, &response, &error));
		DD_EXPECT_EQ_U64(t, 0, response.body.len + response.headers.len);
		fg_os_transport_close(&transport, t->alloc);
		fg_os_transport_close(&transport, t->alloc);
		DD_EXPECT(t, transport.ctx == NULL && transport.get == NULL && transport.post == NULL);
	}
	fg_os_transport_close(NULL, t->alloc);
	dd_arena_free(&arena);
}

static dd_status open_and_close(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	fg_transport transport;
	dd_status s = fg_os_transport_open(alloc, &transport, NULL);
	(void)t;
	(void)ctx;
	if (s == DD_OK)
	{
		fg_os_transport_close(&transport, alloc);
	}
	return s;
}

static void os_transport_refuse_each(dd_test* t)
{
	dd_test_refuse_each(t, open_and_close, NULL);
}

static void os_clock(dd_test* t)
{
	fg_clock clock = fg_os_clock();
	uint64_t a;
	uint64_t b;
	if (!DD_EXPECT(t, clock.now_ms != NULL && clock.sleep_ms != NULL))
	{
		return;
	}
	a = clock.now_ms(clock.ctx);
	clock.sleep_ms(clock.ctx, 2);
	b = clock.now_ms(clock.ctx);
	DD_EXPECT(t, a != UINT64_MAX && b != UINT64_MAX && b >= a + 1);
}

static bool env_selected(const uint8_t* chosen, const char* directory, size_t len)
{
	const char* path = (const char*)chosen;
	return strlen(path) == len + sizeof ".env" && strncmp(path, directory, len) == 0 &&
	       (path[len] == '/' || path[len] == '\\') && strcmp(path + len + 1, ".env") == 0;
}

static void os_env_load_upward(dd_test* t)
{
	char path[4096];
	uint8_t chosen[4096];
	const dd_slice_u8 selected = dd_slice_u8_make(chosen, sizeof chosen);
	dd_arena arena;
	dd_arena scratch;
	fg_env env;
	dd_string value;
	dd_error error;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	memset(&env, 0, sizeof env);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_os_env_load_upward(text("relative-path"), 1, &arena, &scratch, &env, selected, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 fg_os_env_load_upward(text("/x"), 1, &arena, &arena, &env, selected, &error));
	if (DD_EXPECT(t, t->data_dir != NULL))
	{
		(void)snprintf(path, sizeof path, "%s/core/nested", t->data_dir);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND,
		                 fg_os_env_load_upward(text(path), 1, &arena, &scratch, &env, selected, &error));
		DD_EXPECT(t, env.len == 0 && env.p == NULL && chosen[0] == 0);
		DD_EXPECT_STATUS(t, DD_LIMIT,
		                 fg_os_env_load_upward(text(path), 2, &arena, &scratch, &env, dd_slice_u8_make(chosen, 1),
		                                       &error));
		DD_EXPECT(t, env.len == 0 && env.p == NULL && chosen[0] == 0);
		if (DD_EXPECT_OK(t, fg_os_env_load_upward(text(path), 2, &arena, &scratch, &env, selected, &error)))
		{
			DD_EXPECT_OK(t, fg_env_get(&env, text("FG_SYNTHETIC_TEST"), &value, &error));
			DD_EXPECT_STR(t, "fixture-only", value);
			DD_EXPECT(t, env_selected(chosen, path, strlen(path) - (sizeof "/nested" - 1)));
		}
		memset(&env, 0, sizeof env);
		(void)snprintf(path, sizeof path, "%s/core/malformed", t->data_dir);
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 fg_os_env_load_upward(text(path), 2, &arena, &scratch, &env, selected, &error));
		DD_EXPECT(t, env.len == 0 && env.p == NULL && env_selected(chosen, path, strlen(path)));
		(void)snprintf(path, sizeof path, "%s/core/utf8-\xc2\xb5", t->data_dir);
		if (DD_EXPECT_OK(t, fg_os_env_load_upward(text(path), 1, &arena, &scratch, &env, selected, &error)))
		{
			DD_EXPECT_OK(t, fg_env_get(&env, text("FG_SYNTHETIC_UTF8"), &value, &error));
			DD_EXPECT_STR(t, "unicode-path", value);
		}
	}
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

/* The current directory's .env. CTest's findata-os-cwd runs this case in tests/fixtures/core; run anywhere else, it
   finds none there and is skipped. The search goes one level up at most, so it never reaches the user's files. */
static void os_env_current_directory(dd_test* t)
{
	dd_arena arena;
	dd_arena scratch;
	fg_env env;
	dd_string value;
	dd_error error;
	dd_status s;
	fg_test_arena(t, &arena);
	fg_test_arena(t, &scratch);
	s = fg_os_env_load_upward(dd_string_make(NULL, 0), 1, &arena, &scratch, &env, (dd_slice_u8){0}, &error);
	if (s == DD_NOT_FOUND)
	{
		dd_test_skip(t, "no .env in the working directory: findata-os-cwd runs this in tests/fixtures/core");
	}
	else if (DD_EXPECT_OK(t, s))
	{
		DD_EXPECT_OK(t, fg_env_get(&env, text("FG_SYNTHETIC_TEST"), &value, &error));
		DD_EXPECT_STR(t, "fixture-only", value);
	}
	dd_arena_free(&scratch);
	dd_arena_free(&arena);
}

static const dd_test_case os_cases[] = {
	{"files", os_files},
	{"read_file_memory", os_read_file_memory},
	{"native_validation", os_native_validation},
	{"transport_refuse_each", os_transport_refuse_each},
	{"clock", os_clock},
	{"env_load_upward", os_env_load_upward},
	{"env_current_directory", os_env_current_directory},
};

const dd_test_suite fg_os_suite = {"os", os_cases, sizeof os_cases / sizeof os_cases[0]};

/* ---- The loopback ------------------------------------------------------------------------------------------- */

static dd_string url_of(char* buffer, size_t size, const char* base, const char* path)
{
	(void)snprintf(buffer, size, "%s%s", base, path);
	return text(buffer);
}

static void loopback_run(dd_test* t, const char* base, const fg_transport* transport, dd_arena* arena)
{
	static const uint8_t binary[] = {'a', 0, 'b'};
	fg_client_config config;
	fg_client* client = NULL;
	fg_response response;
	dd_error error;
	fg_header secret;
	fg_header cookie;
	char url[1024];
	fg_header_list none = headers_of(NULL, 0);
	size_t i;
	secret.name = text("Authorization");
	secret.value = text("Bearer loopback-test-only");
	cookie.name = text("Cookie");
	cookie.value = text("seed=retained");
	memset(&config, 0, sizeof config);
	config.transport = transport;
	config.clock = fg_os_clock();
	config.user_agent = text("offline-loopback-test");
	/* Ordinary requests get a bound far above what the PowerShell listener needs under load; /slow, below, is the one
	   request that must time out. */
	config.timeout_ms = 30000;
	if (!DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &client, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, fg_get(client, url_of(url, sizeof url, base, "/ok"), headers_of(&secret, 1), arena, &response,
	                       &error));
	DD_EXPECT(t, response.http_status == 200 && fg_test_is(fg_test_body(&response), "success"));
	DD_EXPECT_OK(t, fg_post(client, url_of(url, sizeof url, base, "/post"), none, dd_string_make(binary, sizeof binary),
	                        arena, &response, &error));
	DD_EXPECT_BYTES(t, dd_view_u8_make(binary, sizeof binary), dd_memory_file_bytes(&response.body));
	DD_EXPECT_STATUS(t, DD_REFUSED,
	                 fg_get(client, url_of(url, sizeof url, base, "/seed"), none, arena, &response, &error));
	DD_EXPECT(t, response.http_status == 404 && fg_client_http_status(client) == 404);
	DD_EXPECT(t, fg_test_is(fg_test_body(&response), "cookie seed") &&
	                 fg_test_contains(fg_test_headers(&response), "Set-Cookie: seed=retained"));
	DD_EXPECT_OK(t, fg_get(client, url_of(url, sizeof url, base, "/cookie"), none, arena, &response, &error));
	DD_EXPECT_STR(t, "no cookie", fg_test_body(&response));
	DD_EXPECT_OK(t, fg_get(client, url_of(url, sizeof url, base, "/cookie"), headers_of(&cookie, 1), arena, &response,
	                       &error));
	DD_EXPECT_STR(t, "cookie accepted", fg_test_body(&response));
	DD_EXPECT_OK(t, fg_get(client, url_of(url, sizeof url, base, "/cookie"), none, arena, &response, &error));
	DD_EXPECT_STR(t, "no cookie", fg_test_body(&response));
	DD_EXPECT_STATUS(t, DD_REFUSED,
	                 fg_get(client, url_of(url, sizeof url, base, "/redirect"), headers_of(&secret, 1), arena,
	                        &response, &error));
	DD_EXPECT(t, response.http_status == 302 && fg_test_is(fg_test_body(&response), "not followed"));
	fg_client_destroy(client, t->alloc);
	client = NULL;
	config.max_response_bytes = 256;
	if (DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &client, &error)))
	{
		DD_EXPECT_STATUS(t, DD_LIMIT,
		                 fg_get(client, url_of(url, sizeof url, base, "/large"), none, arena, &response, &error));
		DD_EXPECT(t, response.body.len <= 256 && error.status == DD_LIMIT);
		fg_client_destroy(client, t->alloc);
		client = NULL;
	}
	config.timeout_ms = 100;
	if (DD_EXPECT_OK(t, fg_client_create(&config, t->alloc, &client, &error)))
	{
		DD_EXPECT_STATUS(t, DD_TIMEOUT,
		                 fg_get(client, url_of(url, sizeof url, base, "/slow"), none, arena, &response, &error));
		DD_EXPECT(t, strstr(error.text, "OS error") != NULL || strstr(error.text, "curl error") != NULL);
		for (i = 0; i < sizeof error.text && error.text[i] != '\0'; ++i)
		{
		}
		DD_EXPECT(t, i < sizeof error.text);
		fg_client_destroy(client, t->alloc);
	}
}

static void transport_native_loopback(dd_test* t)
{
	const char* base = fg_test_loopback;
	fg_transport transport;
	dd_arena arena;
	if (base == NULL || base[0] == '\0')
	{
		dd_test_skip(t, "no --loopback URL: tests/transport-loopback.ps1 runs this against its server");
		return;
	}
	if (!DD_EXPECT_OK(t, fg_os_transport_open(t->alloc, &transport, NULL)))
	{
		return;
	}
	fg_test_arena(t, &arena);
	loopback_run(t, base, &transport, &arena);
	dd_arena_free(&arena);
	fg_os_transport_close(&transport, t->alloc);
}

static const dd_test_case transport_cases[] = {
	{"native_loopback", transport_native_loopback},
};

const dd_test_suite fg_transport_suite = {"transport", transport_cases,
                                          sizeof transport_cases / sizeof transport_cases[0]};
