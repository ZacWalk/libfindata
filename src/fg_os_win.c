/* fg_os_win.c - fg_os.h on Windows. Fenced: the Windows API and WinHTTP.
   SPDX-License-Identifier: MIT

   Text arrives as UTF-8 and goes to the wide API as UTF-16. A request's working memory - its wide URL, host, path and
   headers, and its read buffer - comes from an arena over the session's allocator, freed when the request returns. */

#include "fg_os.h"

#include "fg_os_internal.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>

enum
{
	READ_BLOCK = 16384,   /* the most one read of a response's body takes */
	FILE_BLOCK = 65536,   /* what a file's buffer grows by */
	MAX_READ = 0x40000000 /* the most one ReadFile is asked for */
};

static dd_status fail(dd_error* error, dd_status status, const char* text)
{
	return dd_fail(error, status, dd_string_cstr(text));
}

static dd_status os_fail(dd_error* error, dd_status status, const char* operation, DWORD code)
{
	char text[256];
	(void)snprintf(text, sizeof text, "%s failed (OS error %" PRIu32 ")", operation, (uint32_t)code);
	return dd_fail(error, status, dd_string_cstr(text));
}

/* A WinHTTP call's failure: DD_TIMEOUT when it ran out of time. */
static dd_status http_fail(dd_error* error, const char* operation, DWORD code)
{
	return os_fail(error, code == ERROR_WINHTTP_TIMEOUT ? DD_TIMEOUT : DD_IO, operation, code);
}

/* text as NUL-terminated UTF-16 in arena; bad is the status of text that will not convert. */
static dd_status wide_text(dd_arena* arena, dd_string text, const char* subject, dd_status bad, wchar_t** out,
                           dd_error* error)
{
	char words[128];
	wchar_t* wide;
	int length = 0;
	if (text.len > (size_t)INT_MAX)
	{
		(void)snprintf(words, sizeof words, "%s is too long", subject);
		return fail(error, DD_LIMIT, words);
	}
	if (text.len != 0)
	{
		length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)text.p, (int)text.len, NULL, 0);
		if (length == 0)
		{
			(void)snprintf(words, sizeof words, "%s conversion", subject);
			return os_fail(error, bad, words, GetLastError());
		}
	}
	wide = (wchar_t*)dd_arena_array(arena, (size_t)length + 1, sizeof(wchar_t), sizeof(wchar_t));
	if (wide == NULL)
	{
		(void)snprintf(words, sizeof words, "Cannot allocate %s", subject);
		return fail(error, arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT, words);
	}
	if (length != 0 &&
	    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)text.p, (int)text.len, wide, length) == 0)
	{
		(void)snprintf(words, sizeof words, "%s conversion", subject);
		return os_fail(error, bad, words, GetLastError());
	}
	*out = wide;
	return DD_OK;
}

/* ---- Paths -------------------------------------------------------------------------------------------------- */

bool fg_os_is_separator(uint8_t c)
{
	return c == '\\' || c == '/';
}

uint8_t fg_os_separator(void)
{
	return '\\';
}

static bool letter(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

dd_status fg_os_path_root(dd_string path, size_t* root, dd_error* error)
{
	if (path.len >= 3 && letter(path.p[0]) && path.p[1] == ':' && fg_os_is_separator(path.p[2]))
	{
		*root = 3;
		return DD_OK;
	}
	if (path.len >= 2 && fg_os_is_separator(path.p[0]) && fg_os_is_separator(path.p[1]))
	{
		size_t i = 2;
		size_t start;
		while (i < path.len && !fg_os_is_separator(path.p[i]))
		{
			i += 1;
		}
		if (i == 2 || i == path.len)
		{
			return fail(error, DD_INVALID_ARGUMENT, "UNC path requires server and share");
		}
		i += 1;
		start = i;
		while (i < path.len && !fg_os_is_separator(path.p[i]))
		{
			i += 1;
		}
		if (i == start)
		{
			return fail(error, DD_INVALID_ARGUMENT, "UNC path requires share");
		}
		*root = i;
		return DD_OK;
	}
	return fail(error, DD_INVALID_ARGUMENT, "Environment search directory must be absolute");
}

/* The wide form is left in out's arena, beside out. */
dd_status fg_os_current_directory(dd_memory_file* out, dd_error* error)
{
	DWORD need;
	DWORD length;
	wchar_t* wide;
	int bytes;
	dd_status s;
	if (out->arena == NULL)
	{
		return fail(error, DD_INVALID_ARGUMENT, "The current directory needs a growing output");
	}
	need = GetCurrentDirectoryW(0, NULL);
	if (need == 0)
	{
		return os_fail(error, DD_IO, "Current directory", GetLastError());
	}
	wide = (wchar_t*)dd_arena_array(out->arena, (size_t)need, sizeof(wchar_t), sizeof(wchar_t));
	if (wide == NULL)
	{
		return fail(error, out->arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT, "Cannot allocate current directory");
	}
	length = GetCurrentDirectoryW(need, wide);
	if (length == 0 || length >= need || length > (DWORD)INT_MAX)
	{
		return os_fail(error, DD_IO, "Current directory", GetLastError());
	}
	bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)length, NULL, 0, NULL, NULL);
	if (bytes == 0)
	{
		return fail(error, DD_IO, "Invalid Unicode in current directory");
	}
	s = dd_memory_file_reserve(out, (uint64_t)out->len + (uint64_t)bytes);
	if (s != DD_OK)
	{
		return fail(error, s == DD_NO_MEMORY ? DD_NO_MEMORY : DD_LIMIT, "Cannot hold current directory");
	}
	if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)length, (char*)out->p + out->len, bytes, NULL,
	                        NULL) == 0)
	{
		return fail(error, DD_IO, "Invalid Unicode in current directory");
	}
	out->len += (size_t)bytes;
	return DD_OK;
}

/* ---- The clock ---------------------------------------------------------------------------------------------- */

static uint64_t clock_now_ms(void* ctx)
{
	LARGE_INTEGER counter;
	LARGE_INTEGER frequency;
	(void)ctx;
	if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&counter) || frequency.QuadPart <= 0 ||
	    counter.QuadPart < 0)
	{
		return UINT64_MAX;
	}
	return (uint64_t)(counter.QuadPart / frequency.QuadPart) * 1000 +
	       (uint64_t)((counter.QuadPart % frequency.QuadPart) * 1000 / frequency.QuadPart);
}

static void clock_sleep_ms(void* ctx, uint32_t ms)
{
	(void)ctx;
	Sleep(ms);
}

fg_clock fg_os_clock(void)
{
	fg_clock c;
	c.now_ms = clock_now_ms;
	c.sleep_ms = clock_sleep_ms;
	c.ctx = NULL;
	return c;
}

/* ---- Files -------------------------------------------------------------------------------------------------- */

static dd_status file_room(dd_memory_file* text, size_t need, dd_error* error)
{
	dd_status s = dd_memory_file_reserve(text, (uint64_t)need);
	if (s == DD_OK)
	{
		return DD_OK;
	}
	return fail(error, s == DD_NO_MEMORY ? DD_NO_MEMORY : DD_LIMIT, "Cannot allocate file contents");
}

/* What is left of file, at most limit bytes in all, into text growing in arena, with a zero byte after it. */
static dd_status read_all(HANDLE file, size_t limit, dd_arena* arena, dd_memory_file* text, dd_error* error)
{
	LARGE_INTEGER size;
	size_t first = FILE_BLOCK;
	dd_status s;
	dd_memory_file_growable(text, arena);
	if (GetFileSizeEx(file, &size) && size.QuadPart >= 0)
	{
		if ((uint64_t)size.QuadPart > (uint64_t)limit)
		{
			return fail(error, DD_LIMIT, "File exceeds configured byte limit");
		}
		first = (size_t)size.QuadPart + 1;
	}
	s = file_room(text, first, error);
	while (s == DD_OK)
	{
		DWORD want;
		DWORD got = 0;
		size_t room;
		if (text->len == text->cap)
		{
			s = file_room(text, text->len + FILE_BLOCK, error);
			if (s != DD_OK)
			{
				break;
			}
		}
		room = text->cap - text->len;
		want = room > (size_t)MAX_READ ? (DWORD)MAX_READ : (DWORD)room;
		if (!ReadFile(file, text->p + text->len, want, &got, NULL))
		{
			s = os_fail(error, DD_IO, "File read", GetLastError());
		}
		else if (got == 0)
		{
			break;
		}
		else if ((size_t)got > limit - text->len)
		{
			s = fail(error, DD_LIMIT, "File exceeds configured byte limit");
		}
		else
		{
			text->len += (size_t)got;
		}
	}
	if (s == DD_OK)
	{
		s = file_room(text, text->len + 1, error);
	}
	if (s == DD_OK)
	{
		text->p[text->len] = 0;
	}
	return s;
}

dd_status fg_os_read_file(dd_string path, size_t max_bytes, dd_arena* arena, dd_string* out, dd_error* error)
{
	dd_arena_mark mark;
	wchar_t* wide = NULL;
	HANDLE file = INVALID_HANDLE_VALUE;
	dd_memory_file text;
	size_t limit = max_bytes != 0 ? max_bytes : (size_t)FG_OS_MAX_FILE;
	dd_status s;
	if (out == NULL || arena == NULL || path.len == 0 || !fg_utf8_valid(path, false))
	{
		return fail(error, DD_INVALID_ARGUMENT, "Invalid UTF-8 file path or output");
	}
	mark = dd_arena_save(arena);
	s = wide_text(arena, path, "File path", DD_INVALID_ARGUMENT, &wide, error);
	if (s == DD_OK)
	{
		file = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
		if (file == INVALID_HANDLE_VALUE)
		{
			DWORD code = GetLastError();
			bool missing = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
			s = os_fail(error, missing ? DD_NOT_FOUND : DD_IO, "File open", code);
		}
	}
	dd_arena_restore(arena, mark);
	if (s != DD_OK)
	{
		return s;
	}
	s = read_all(file, limit, arena, &text, error);
	if (!CloseHandle(file) && s == DD_OK)
	{
		s = os_fail(error, DD_IO, "File close", GetLastError());
	}
	if (s != DD_OK)
	{
		dd_arena_restore(arena, mark);
		return s;
	}
	*out = dd_string_make(text.p, text.len);
	return DD_OK;
}

/* ---- The transport ------------------------------------------------------------------------------------------ */

typedef struct winhttp_session
{
	HINTERNET session;
	const dd_allocator* alloc;
} winhttp_session;

/* One request: what it holds, released newest first by call_close. */
typedef struct winhttp_call
{
	const fg_request* input;
	fg_response* out;
	HINTERNET session;
	dd_arena temp;
	HINTERNET connection;
	HINTERNET request;
	ULONGLONG start;
	size_t limit;
	uint32_t timeout;
	bool post;
} winhttp_call;

static void call_close(winhttp_call* c)
{
	if (c->request != NULL)
	{
		(void)WinHttpCloseHandle(c->request);
	}
	if (c->connection != NULL)
	{
		(void)WinHttpCloseHandle(c->connection);
	}
	dd_arena_free(&c->temp);
}

/* The time left of the request's deadline, as WinHTTP's timeouts for its next step. */
static dd_status deadline(winhttp_call* c, dd_error* error)
{
	ULONGLONG elapsed = GetTickCount64() - c->start;
	uint32_t remaining;
	int ms;
	if (elapsed >= (ULONGLONG)c->timeout)
	{
		return os_fail(error, DD_TIMEOUT, "HTTP deadline", ERROR_WINHTTP_TIMEOUT);
	}
	remaining = c->timeout - (uint32_t)elapsed;
	ms = remaining > (uint32_t)INT_MAX ? INT_MAX : (int)remaining;
	if (!WinHttpSetTimeouts(c->request, ms, ms, ms, ms))
	{
		return http_fail(error, "HTTP timeout configuration", GetLastError());
	}
	return DD_OK;
}

/* The host, and the path with its query, of a cracked URL, as NUL-terminated copies. */
static dd_status url_parts(winhttp_call* c, const URL_COMPONENTS* parts, wchar_t** host, wchar_t** path,
                           dd_error* error)
{
	size_t host_len = (size_t)parts->dwHostNameLength;
	size_t path_len = (size_t)parts->dwUrlPathLength;
	size_t extra_len = (size_t)parts->dwExtraInfoLength;
	size_t offset = path_len != 0 ? 0 : 1;
	wchar_t* h = (wchar_t*)dd_arena_array(&c->temp, host_len + 1, sizeof(wchar_t), sizeof(wchar_t));
	wchar_t* p = (wchar_t*)dd_arena_array(&c->temp, offset + path_len + extra_len + 1, sizeof(wchar_t),
	                                      sizeof(wchar_t));
	if (h == NULL || p == NULL)
	{
		return fail(error, DD_NO_MEMORY, "Cannot allocate HTTP host and path");
	}
	if (host_len != 0)
	{
		memcpy(h, parts->lpszHostName, host_len * sizeof(wchar_t));
	}
	if (offset != 0)
	{
		p[0] = L'/';
	}
	if (path_len != 0)
	{
		memcpy(p + offset, parts->lpszUrlPath, path_len * sizeof(wchar_t));
	}
	if (extra_len != 0)
	{
		memcpy(p + offset + path_len, parts->lpszExtraInfo, extra_len * sizeof(wchar_t));
	}
	*host = h;
	*path = p;
	return DD_OK;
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

/* The request's headers as WinHTTP takes them: "Name: value" lines, each ended by CRLF; null for none. */
static dd_status header_text(winhttp_call* c, wchar_t** out, dd_error* error)
{
	dd_memory_file lines;
	size_t i;
	dd_status s = DD_OK;
	*out = NULL;
	if (c->input->headers.len == 0)
	{
		return DD_OK;
	}
	dd_memory_file_growable(&lines, &c->temp);
	for (i = 0; i < c->input->headers.len && s == DD_OK; ++i)
	{
		const fg_header* header = &c->input->headers.p[i];
		s = put(&lines, header->name, error);
		if (s == DD_OK)
		{
			s = put(&lines, dd_string_cstr(": "), error);
		}
		if (s == DD_OK)
		{
			s = put(&lines, header->value, error);
		}
		if (s == DD_OK)
		{
			s = put(&lines, dd_string_cstr("\r\n"), error);
		}
	}
	if (s == DD_OK)
	{
		s = wide_text(&c->temp, dd_string_make(lines.p, lines.len), "HTTP headers", DD_INVALID_ARGUMENT, out, error);
	}
	return s;
}

static dd_status open_request(winhttp_call* c, const URL_COMPONENTS* parts, const wchar_t* host, const wchar_t* path,
                              dd_error* error)
{
	DWORD option;
	DWORD flags = 0;
	if (parts->nScheme == INTERNET_SCHEME_HTTPS)
	{
		flags = WINHTTP_FLAG_SECURE;
	}
	c->start = GetTickCount64();
	c->connection = WinHttpConnect(c->session, host, parts->nPort, 0);
	if (c->connection == NULL)
	{
		return http_fail(error, "HTTP connect", GetLastError());
	}
	c->request = WinHttpOpenRequest(c->connection, c->post ? L"POST" : L"GET", path, NULL, WINHTTP_NO_REFERER,
	                                WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
	if (c->request == NULL)
	{
		return http_fail(error, "HTTP request creation", GetLastError());
	}
	/* WinHTTP keeps no cookie jar here: Set-Cookie headers come back as they are, for a source to scope a Cookie
	   header itself. Redirects are off, so no secret a caller adds can change origin. */
	option = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
	if (!WinHttpSetOption(c->request, WINHTTP_OPTION_DISABLE_FEATURE, &option, (DWORD)sizeof option))
	{
		return http_fail(error, "HTTP security configuration", GetLastError());
	}
	option = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
	if (!WinHttpSetOption(c->request, WINHTTP_OPTION_DECOMPRESSION, &option, (DWORD)sizeof option))
	{
		return http_fail(error, "HTTP decompression configuration", GetLastError());
	}
	/* No SECURITY_FLAG_IGNORE_* is ever set: WinHTTP's certificate and host-name checks stay in force. The session has
	   no proxy, and no Windows credential is offered. */
	return deadline(c, error);
}

/* Sends the headers and then the body - through WinHttpWriteData, which takes it as const - and waits for the
   response. */
static dd_status send_request(winhttp_call* c, const wchar_t* headers, dd_error* error)
{
	dd_string body = c->input->body;
	size_t done = 0;
	dd_status s;
	if (!WinHttpSendRequest(c->request, headers, headers != NULL ? MAXDWORD : 0, WINHTTP_NO_REQUEST_DATA, 0,
	                        (DWORD)body.len, 0))
	{
		return http_fail(error, "HTTP send", GetLastError());
	}
	while (done < body.len)
	{
		DWORD wrote = 0;
		if (!WinHttpWriteData(c->request, body.p + done, (DWORD)(body.len - done), &wrote))
		{
			return http_fail(error, "HTTP send", GetLastError());
		}
		if (wrote == 0)
		{
			return os_fail(error, DD_IO, "HTTP send", ERROR_WRITE_FAULT);
		}
		done += (size_t)wrote;
	}
	s = deadline(c, error);
	if (s == DD_OK && !WinHttpReceiveResponse(c->request, NULL))
	{
		s = http_fail(error, "HTTP receive", GetLastError());
	}
	return s;
}

/* The raw header lines, converted to UTF-8 and checked against the limit before and after. */
static dd_status raw_headers(winhttp_call* c, dd_error* error)
{
	DWORD size = 0;
	DWORD code;
	wchar_t* wide;
	uint8_t* text;
	size_t chars;
	size_t n;
	int length;
	if (WinHttpQueryHeaders(c->request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &size,
	                        WINHTTP_NO_HEADER_INDEX))
	{
		return DD_OK;
	}
	code = GetLastError();
	if (code != ERROR_INSUFFICIENT_BUFFER)
	{
		return http_fail(error, "HTTP response header sizing", code);
	}
	/* The raw form is UTF-16: its size is bounded before it is read, and the UTF-8 it becomes after. */
	chars = (size_t)size / sizeof(wchar_t);
	if (chars == 0 || chars - 1 > c->limit)
	{
		return fail(error, DD_LIMIT, "Response headers exceed configured byte limit");
	}
	wide = (wchar_t*)dd_arena_array(&c->temp, chars + 1, sizeof(wchar_t), sizeof(wchar_t));
	if (wide == NULL)
	{
		return fail(error, DD_NO_MEMORY, "Cannot allocate response headers");
	}
	if (!WinHttpQueryHeaders(c->request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, wide, &size,
	                         WINHTTP_NO_HEADER_INDEX))
	{
		return http_fail(error, "HTTP response header read", GetLastError());
	}
	chars = (size_t)size / sizeof(wchar_t);
	if (chars > (size_t)INT_MAX)
	{
		return fail(error, DD_LIMIT, "Response headers are too long");
	}
	if (chars == 0)
	{
		return DD_OK;
	}
	length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)chars, NULL, 0, NULL, NULL);
	if (length == 0)
	{
		return os_fail(error, DD_IO, "Response header conversion", GetLastError());
	}
	if ((size_t)length > c->limit)
	{
		return fail(error, DD_LIMIT, "Response headers exceed configured byte limit");
	}
	text = (uint8_t*)dd_arena_alloc_uninit(&c->temp, (size_t)length, 1);
	if (text == NULL)
	{
		return fail(error, DD_NO_MEMORY, "Cannot allocate response headers");
	}
	if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)chars, (char*)text, length, NULL, NULL) == 0)
	{
		return os_fail(error, DD_IO, "Response header conversion", GetLastError());
	}
	n = (size_t)length;
	while (n != 0 && text[n - 1] == 0)
	{
		n -= 1;
	}
	return fg_response_append(&c->out->headers, dd_view_u8_make(text, n), c->limit, error);
}

static dd_status read_response(winhttp_call* c, dd_error* error)
{
	DWORD status = 0;
	DWORD size = (DWORD)sizeof status;
	uint8_t* block;
	dd_status s;
	if (!WinHttpQueryHeaders(c->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
	                         WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
	{
		return http_fail(error, "HTTP status read", GetLastError());
	}
	c->out->http_status = status <= (DWORD)INT32_MAX ? (int32_t)status : 0;
	s = raw_headers(c, error);
	if (s != DD_OK)
	{
		return s;
	}
	block = (uint8_t*)dd_arena_alloc_uninit(&c->temp, READ_BLOCK, 8);
	if (block == NULL)
	{
		return fail(error, DD_NO_MEMORY, "Cannot allocate HTTP read buffer");
	}
	for (;;)
	{
		DWORD read = 0;
		s = deadline(c, error);
		if (s != DD_OK)
		{
			return s;
		}
		if (!WinHttpReadData(c->request, block, READ_BLOCK, &read))
		{
			return http_fail(error, "HTTP body read", GetLastError());
		}
		if (read == 0)
		{
			return DD_OK;
		}
		if ((size_t)read > c->limit - c->out->body.len)
		{
			return fail(error, DD_LIMIT, "Response body exceeds configured byte limit");
		}
		s = fg_response_append(&c->out->body, dd_view_u8_make(block, (size_t)read), c->limit, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
}

static dd_status winhttp_run(winhttp_call* c, dd_error* error)
{
	URL_COMPONENTS parts;
	wchar_t* url = NULL;
	wchar_t* host = NULL;
	wchar_t* path = NULL;
	wchar_t* headers = NULL;
	dd_status s = wide_text(&c->temp, c->input->url, "HTTP URL", DD_INVALID_ARGUMENT, &url, error);
	if (s != DD_OK)
	{
		return s;
	}
	memset(&parts, 0, sizeof parts);
	parts.dwStructSize = (DWORD)sizeof parts;
	parts.dwHostNameLength = MAXDWORD;
	parts.dwUrlPathLength = MAXDWORD;
	parts.dwExtraInfoLength = MAXDWORD;
	if (!WinHttpCrackUrl(url, 0, 0, &parts))
	{
		return os_fail(error, DD_INVALID_ARGUMENT, "HTTP URL parsing", GetLastError());
	}
	s = url_parts(c, &parts, &host, &path, error);
	if (s == DD_OK)
	{
		s = header_text(c, &headers, error);
	}
	if (s == DD_OK)
	{
		s = open_request(c, &parts, host, path, error);
	}
	if (s == DD_OK)
	{
		s = send_request(c, headers, error);
	}
	if (s == DD_OK)
	{
		s = read_response(c, error);
	}
	return s;
}

static dd_status winhttp_request(void* ctx, const fg_request* input, fg_response* out, bool post, dd_error* error)
{
	winhttp_session* native = (winhttp_session*)ctx;
	winhttp_call c;
	dd_status s = fg_request_check(input, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (native == NULL || native->session == NULL || out == NULL)
	{
		return fail(error, DD_INVALID_ARGUMENT, "Invalid default transport context");
	}
	if (!post && input->body.len != 0)
	{
		return fail(error, DD_INVALID_ARGUMENT, "GET requests cannot carry a body");
	}
	if (input->body.len > (size_t)MAXDWORD)
	{
		return fail(error, DD_LIMIT, "HTTP request body exceeds WinHTTP limit");
	}
	memset(&c, 0, sizeof c);
	c.input = input;
	c.out = out;
	c.session = native->session;
	c.post = post;
	c.limit = input->max_bytes != 0 ? input->max_bytes : (size_t)FG_DEFAULT_MAX_RESPONSE;
	c.timeout = input->timeout_ms != 0 ? input->timeout_ms : (uint32_t)FG_DEFAULT_TIMEOUT_MS;
	dd_arena_init_growable(&c.temp, native->alloc, 0);
	s = winhttp_run(&c, error);
	call_close(&c);
	return s;
}

static dd_status winhttp_get(void* ctx, const fg_request* request, fg_response* response, dd_error* error)
{
	return winhttp_request(ctx, request, response, false, error);
}

static dd_status winhttp_post(void* ctx, const fg_request* request, fg_response* response, dd_error* error)
{
	return winhttp_request(ctx, request, response, true, error);
}

dd_status fg_os_transport_open(const dd_allocator* alloc, fg_transport* out, dd_error* error)
{
	winhttp_session* native;
	if (out == NULL || alloc == NULL)
	{
		return fail(error, DD_INVALID_ARGUMENT, "Missing default transport output or allocator");
	}
	memset(out, 0, sizeof *out);
	native = (winhttp_session*)alloc->alloc(alloc->ctx, sizeof *native);
	if (native == NULL)
	{
		return fail(error, DD_NO_MEMORY, "Cannot allocate default transport");
	}
	native->alloc = alloc;
	native->session = WinHttpOpen(NULL, WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
	                              0);
	if (native->session == NULL)
	{
		DWORD code = GetLastError();
		alloc->free(alloc->ctx, native, sizeof *native);
		return os_fail(error, DD_IO, "HTTP session creation", code);
	}
	out->get = winhttp_get;
	out->post = winhttp_post;
	out->ctx = native;
	return DD_OK;
}

void fg_os_transport_close(fg_transport* transport, const dd_allocator* alloc)
{
	winhttp_session* native;
	if (transport == NULL || transport->get != winhttp_get || transport->post != winhttp_post)
	{
		return;
	}
	native = (winhttp_session*)transport->ctx;
	if (native != NULL)
	{
		if (native->session != NULL)
		{
			(void)WinHttpCloseHandle(native->session);
		}
		alloc->free(alloc->ctx, native, sizeof *native);
	}
	memset(transport, 0, sizeof *transport);
}
