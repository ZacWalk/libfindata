/* fg_os_curl.c - fg_os.h's transport over libcurl, where Windows' WinHTTP is not. Fenced: libcurl.
   SPDX-License-Identifier: MIT

   A request's working memory - its URL and header lines as C strings - comes from an arena over the session's
   allocator, freed when the request returns; libcurl keeps its own. */

#define _GNU_SOURCE 1

#include "fg_os.h"

#include <curl/curl.h>

#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>

/* libcurl's global state, set up by the first transport that opens and never torn down: curl_global_init and
   curl_global_cleanup are not thread-safe before libcurl 7.84, and transports open and close on any thread. The lock
   is held only while the state is set up; a setup that failed is tried again by the next open. */
static pthread_mutex_t curl_global_lock = PTHREAD_MUTEX_INITIALIZER;
static bool curl_global_ready;

typedef struct curl_session
{
	CURL* easy;
	const dd_allocator* alloc;
} curl_session;

/* One request: what it holds, released by call_close, and what the receiving callbacks report. */
typedef struct curl_call
{
	curl_session* native;
	const fg_request* input;
	fg_response* out;
	dd_error* error;
	dd_arena temp;
	struct curl_slist* headers;
	size_t limit;
	dd_status status; /* the callbacks' */
} curl_call;

static dd_status fail(dd_error* error, dd_status status, const char* text)
{
	return dd_fail(error, status, dd_string_cstr(text));
}

static dd_status curl_fail(dd_error* error, CURLcode code, const char* operation, long os_error)
{
	char text[256];
	dd_status status = DD_IO;
	int n;
	if (code == CURLE_OUT_OF_MEMORY)
	{
		status = DD_NO_MEMORY;
	}
	else if (code == CURLE_OPERATION_TIMEDOUT)
	{
		status = DD_TIMEOUT;
	}
	n = snprintf(text, sizeof text, "%s failed (curl error %d: %s)", operation, (int)code, curl_easy_strerror(code));
	if (os_error != 0 && n > 0 && (size_t)n < sizeof text)
	{
		(void)snprintf(text + n, sizeof text - (size_t)n, " (OS error %" PRId64 ")", (int64_t)os_error);
	}
	return dd_fail(error, status, dd_string_cstr(text));
}

static void call_close(curl_call* c)
{
	/* The handle keeps pointers to this call's callbacks and the request's memory until it is reset. */
	curl_easy_reset(c->native->easy);
	curl_slist_free_all(c->headers);
	dd_arena_free(&c->temp);
}

static size_t receive(curl_call* c, dd_memory_file* target, const char* data, size_t size, size_t count)
{
	size_t bytes;
	if (c->status != DD_OK)
	{
		return 0;
	}
	if (!dd_mul_size(size, count, &bytes))
	{
		c->status = fail(c->error, DD_LIMIT, "HTTP response size overflow");
		return 0;
	}
	c->status = fg_response_append(target, dd_view_u8_make((const uint8_t*)data, bytes), c->limit, c->error);
	return c->status == DD_OK ? bytes : 0;
}

static size_t receive_body(char* data, size_t size, size_t count, void* user)
{
	curl_call* c = (curl_call*)user;
	return receive(c, &c->out->body, data, size, count);
}

static size_t receive_headers(char* data, size_t size, size_t count, void* user)
{
	curl_call* c = (curl_call*)user;
	return receive(c, &c->out->headers, data, size, count);
}

static dd_status put(dd_memory_file* out, dd_string text, dd_error* error)
{
	dd_status s = dd_memory_file_write_at(out, (uint64_t)out->len, dd_string_bytes(text));
	if (s == DD_OK)
	{
		return DD_OK;
	}
	return fail(error, s == DD_NO_MEMORY ? DD_NO_MEMORY : DD_LIMIT, "Cannot allocate HTTP headers");
}

/* The request's headers as libcurl's list: "Name: value", or "Name;" for an empty value - "Name:" would instead remove
   a header libcurl makes of that name. */
static dd_status header_list(curl_call* c, dd_error* error)
{
	static const uint8_t nul = 0;
	dd_memory_file line;
	size_t i;
	dd_status s = DD_OK;
	dd_memory_file_growable(&line, &c->temp);
	for (i = 0; i < c->input->headers.len && s == DD_OK; ++i)
	{
		const fg_header* header = &c->input->headers.p[i];
		struct curl_slist* next;
		line.len = 0;
		s = put(&line, header->name, error);
		if (s == DD_OK)
		{
			s = put(&line, dd_string_cstr(header->value.len != 0 ? ": " : ";"), error);
		}
		if (s == DD_OK)
		{
			s = put(&line, header->value, error);
		}
		if (s == DD_OK)
		{
			s = put(&line, dd_string_make(&nul, 1), error);
		}
		if (s != DD_OK)
		{
			break;
		}
		next = curl_slist_append(c->headers, (const char*)line.p);
		if (next == NULL)
		{
			s = fail(error, DD_NO_MEMORY, "Cannot allocate HTTP headers");
		}
		else
		{
			c->headers = next;
		}
	}
	return s;
}

/* What every request is told: no signal, the deadline, certificate and host checks, no redirect, cookie, proxy or
   .netrc, http and https alone, any encoding libcurl decodes, and this call's callbacks. */
static CURLcode request_options(curl_call* c, const char* url, long timeout)
{
	CURL* easy = c->native->easy;
	CURLcode code = curl_easy_setopt(easy, CURLOPT_URL, url);
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_NOSIGNAL, (long)1);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, timeout);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, timeout);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, (long)1);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, (long)2);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, (long)0);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_MAXREDIRS, (long)0);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_UNRESTRICTED_AUTH, (long)0);
	}
#if LIBCURL_VERSION_NUM >= 0x075500
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "https");
	}
#else
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
	}
#endif
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_PROXY, "");
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_NETRC, (long)CURL_NETRC_IGNORED);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_FAILONERROR, (long)0);
	}
	/* libcurl's cookie engine stays off: only a Cookie header the caller scopes applies. */
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_COOKIEFILE, (char*)NULL);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_HTTPHEADER, c->headers);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, receive_body);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_WRITEDATA, c);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, receive_headers);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_HEADERDATA, c);
	}
	return code;
}

static CURLcode method_options(curl_call* c, bool post)
{
	CURL* easy = c->native->easy;
	const void* body = c->input->body.p;
	CURLcode code;
	if (!post)
	{
		return curl_easy_setopt(easy, CURLOPT_HTTPGET, (long)1);
	}
	if (body == NULL)
	{
		body = "";
	}
	code = curl_easy_setopt(easy, CURLOPT_POST, (long)1);
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_POSTFIELDS, body);
	}
	if (code == CURLE_OK)
	{
		code = curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)c->input->body.len);
	}
	return code;
}

static dd_status curl_run(curl_call* c, bool post, uint32_t timeout, dd_error* error)
{
	dd_string url = dd_arena_string(&c->temp, c->input->url);
	long http_status = 0;
	long os_error = 0;
	CURLcode code;
	dd_status s;
	if (url.p == NULL)
	{
		return fail(error, DD_NO_MEMORY, "Cannot allocate HTTP URL");
	}
	s = header_list(c, error);
	if (s != DD_OK)
	{
		return s;
	}
	curl_easy_reset(c->native->easy);
	code = request_options(c, (const char*)url.p, (long)timeout);
	if (code == CURLE_OK)
	{
		code = method_options(c, post);
	}
	if (code != CURLE_OK)
	{
		return curl_fail(error, code, "HTTP option", 0);
	}
	code = curl_easy_perform(c->native->easy);
	/* The status stays 0 when libcurl read no status line. */
	(void)curl_easy_getinfo(c->native->easy, CURLINFO_RESPONSE_CODE, &http_status);
	c->out->http_status = http_status >= 0 && http_status <= INT32_MAX ? (int32_t)http_status : 0;
	if (c->status != DD_OK)
	{
		return c->status;
	}
	if (code != CURLE_OK)
	{
		(void)curl_easy_getinfo(c->native->easy, CURLINFO_OS_ERRNO, &os_error);
		return curl_fail(error, code, "HTTP request", os_error);
	}
	return DD_OK;
}

static dd_status curl_request(void* ctx, const fg_request* input, fg_response* out, bool post, dd_error* error)
{
	curl_session* native = (curl_session*)ctx;
	curl_call c;
	uint32_t timeout;
	dd_status s = fg_request_check(input, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (native == NULL || native->easy == NULL || out == NULL)
	{
		return fail(error, DD_INVALID_ARGUMENT, "Invalid default transport context");
	}
	if (!post && input->body.len != 0)
	{
		return fail(error, DD_INVALID_ARGUMENT, "GET requests cannot carry a body");
	}
#if SIZE_MAX > INT64_MAX
	if (input->body.len > (size_t)INT64_MAX)
	{
		return fail(error, DD_LIMIT, "HTTP request body exceeds curl limit");
	}
#endif
	timeout = input->timeout_ms != 0 ? input->timeout_ms : (uint32_t)FG_DEFAULT_TIMEOUT_MS;
#if UINT32_MAX > LONG_MAX
	if (timeout > (uint32_t)LONG_MAX)
	{
		return fail(error, DD_LIMIT, "HTTP timeout exceeds curl limit");
	}
#endif
	memset(&c, 0, sizeof c);
	c.native = native;
	c.input = input;
	c.out = out;
	c.error = error;
	c.limit = input->max_bytes != 0 ? input->max_bytes : (size_t)FG_DEFAULT_MAX_RESPONSE;
	c.status = DD_OK;
	dd_arena_init_growable(&c.temp, native->alloc, 0);
	s = curl_run(&c, post, timeout, error);
	call_close(&c);
	return s;
}

static dd_status curl_get(void* ctx, const fg_request* request, fg_response* response, dd_error* error)
{
	return curl_request(ctx, request, response, false, error);
}

static dd_status curl_post(void* ctx, const fg_request* request, fg_response* response, dd_error* error)
{
	return curl_request(ctx, request, response, true, error);
}

static CURLcode curl_global_setup(void)
{
	CURLcode code = CURLE_OK;
	if (pthread_mutex_lock(&curl_global_lock) != 0)
	{
		return CURLE_FAILED_INIT;
	}
	if (!curl_global_ready)
	{
		code = curl_global_init(CURL_GLOBAL_DEFAULT);
		curl_global_ready = code == CURLE_OK;
	}
	(void)pthread_mutex_unlock(&curl_global_lock);
	return code;
}

dd_status fg_os_transport_open(const dd_allocator* alloc, fg_transport* out, dd_error* error)
{
	curl_session* native;
	CURLcode code;
	if (out == NULL || alloc == NULL)
	{
		return fail(error, DD_INVALID_ARGUMENT, "Missing default transport output or allocator");
	}
	memset(out, 0, sizeof *out);
	code = curl_global_setup();
	if (code != CURLE_OK)
	{
		return curl_fail(error, code, "curl initialization", 0);
	}
	native = (curl_session*)alloc->alloc(alloc->ctx, sizeof *native);
	if (native == NULL)
	{
		return fail(error, DD_NO_MEMORY, "Cannot allocate default transport");
	}
	native->alloc = alloc;
	native->easy = curl_easy_init();
	if (native->easy == NULL)
	{
		alloc->free(alloc->ctx, native, sizeof *native);
		return fail(error, DD_NO_MEMORY, "Cannot allocate curl session");
	}
	out->get = curl_get;
	out->post = curl_post;
	out->ctx = native;
	return DD_OK;
}

void fg_os_transport_close(fg_transport* transport, const dd_allocator* alloc)
{
	curl_session* native;
	if (transport == NULL || transport->get != curl_get || transport->post != curl_post)
	{
		return;
	}
	native = (curl_session*)transport->ctx;
	if (native != NULL)
	{
		if (native->easy != NULL)
		{
			curl_easy_cleanup(native->easy);
		}
		alloc->free(alloc->ctx, native, sizeof *native);
	}
	memset(transport, 0, sizeof *transport);
}
