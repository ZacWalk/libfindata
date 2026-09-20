/* fg.h - libfindata's core: requests through a transport the caller provides, a client that applies the policy every
   source shares, and the UTF-8 checks every header, URL and record goes through.
   SPDX-License-Identifier: MIT

   The library makes no system call. It reaches the network through an fg_transport and the clock through an fg_clock,
   tables of functions the caller fills - fg_os.h's findata_os fills both from the operating system, WinHTTP or libcurl,
   and a test from fixtures - and takes memory only from the blocks, allocators and arenas the caller passes. A failing
   call returns a dd_status and fills the dd_error it was given (which may be null); its words never carry a response
   body, a URL's query or a credential. */

#ifndef FG_H
#define FG_H

#include "dd.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	FG_DEFAULT_MAX_RESPONSE = 256 * 1024 * 1024, /* a client's response limit when its config says 0 */
	FG_DEFAULT_TIMEOUT_MS = 30000,               /* and its timeout */
	FG_MAX_USER_AGENT = 512,                     /* the longest User-Agent a client keeps */
	FG_SEC_INTERVAL_MS = 120                     /* the least time between the starts of two SEC requests */
};

/* ---- Requests and responses --------------------------------------------------------------------------------- */

typedef struct fg_header
{
	dd_string name;
	dd_string value;
} fg_header;

typedef struct fg_header_list
{
	const fg_header* p;
	size_t len;
} fg_header_list;

/* What a transport is asked to do. Every byte is the caller's, valid for the call. */
typedef struct fg_request
{
	dd_string url;
	fg_header_list headers;
	dd_string body;      /* a POST's; a GET has none */
	size_t max_bytes;    /* the most the response's headers, and its body, may each hold */
	uint32_t timeout_ms; /* the whole request's deadline */
	uint32_t pad;
} fg_request;

/* What a transport fills: the HTTP status, the raw header lines and the body, appended to the two files, which grow in
   the arena fg_response_init gave them. */
typedef struct fg_response
{
	dd_memory_file headers;
	dd_memory_file body;
	int32_t http_status; /* 0 until a status line was read */
	uint32_t pad;
} fg_response;

/* An empty response growing in arena, which must outlive it. */
void fg_response_init(fg_response* response, dd_arena* arena);

/* Appends bytes to one of response's files, refusing with DD_LIMIT what would take it past max_bytes: for transports. */
dd_status fg_response_append(dd_memory_file* file, dd_view_u8 bytes, size_t max_bytes, dd_error* error);

/* The network, as the caller provides it. get and post return the transport's own status, not the HTTP outcome: a
   response with any status line is DD_OK. A transport must not follow redirects, keep cookies, use a proxy or the
   system's credentials, or loosen certificate checks; it checks each request with fg_request_check first. ctx is
   passed to both and must outlive every client that uses the table. Either may be null when unsupported. */
typedef struct fg_transport
{
	dd_status (*get)(void* ctx, const fg_request* request, fg_response* response, dd_error* error);
	dd_status (*post)(void* ctx, const fg_request* request, fg_response* response, dd_error* error);
	void* ctx;
} fg_transport;

/* The checks every request passes, which a transport repeats before it touches the network: an https URL - plain http
   only to a loopback host - of valid UTF-8 without control bytes, credentials, spaces, backslashes, fragments or bad
   percent escapes, with a valid host and port; header names that are tokens, values of valid UTF-8 without control
   bytes, and none of the routing or framing headers (Host, Content-Length, Transfer-Encoding, Connection,
   Proxy-Authorization, Proxy-Connection). DD_INVALID_ARGUMENT, or DD_LIMIT for a header list that cannot be counted. */
dd_status fg_request_check(const fg_request* request, dd_error* error);

/* ---- The clock ---------------------------------------------------------------------------------------------- */

/* A monotonic clock in milliseconds - UINT64_MAX when it cannot be read - and a sleep, which pace the requests to SEC.
   Both are required; ctx must outlive the client. */
typedef struct fg_clock
{
	uint64_t (*now_ms)(void* ctx);
	void (*sleep_ms)(void* ctx, uint32_t ms);
	void* ctx;
} fg_clock;

/* ---- The client --------------------------------------------------------------------------------------------- */

typedef struct fg_client fg_client;

typedef struct fg_client_config
{
	const fg_transport* transport; /* required, and borrowed: it must outlive the client */
	fg_clock clock;                /* required */
	dd_string user_agent;          /* copied; at most FG_MAX_USER_AGENT bytes, not only spaces; SEC requires one */
	size_t max_response_bytes;     /* 0: FG_DEFAULT_MAX_RESPONSE */
	uint32_t timeout_ms;           /* 0: FG_DEFAULT_TIMEOUT_MS */
	uint32_t pad;
} fg_client_config;

/* The bytes a client's block needs. */
size_t fg_client_size(const fg_client_config* config);

/* A client in block - at least fg_client_size bytes, aligned to 8 - which must outlive it. DD_INVALID_ARGUMENT for a
   config without a transport with a callback, without both clock functions, or with an invalid User-Agent;
   DD_TOO_SMALL for too small a block. A client is used by one thread at a time. */
dd_status fg_client_init(dd_slice_u8 block, const fg_client_config* config, fg_client** out, dd_error* error);

/* As fg_client_init, in one block from alloc. */
dd_status fg_client_create(const fg_client_config* config, const dd_allocator* alloc, fg_client** out, dd_error* error);

/* Gives a client fg_client_create made back to alloc. Null is ignored. */
void fg_client_destroy(fg_client* client, const dd_allocator* alloc);

/* A GET of url through the client's transport, its User-Agent added unless headers name one. The response grows in
   arena, which must outlive it, and is the transport's whatever the outcome: a status outside 200 to 299 - or one that
   is no HTTP status - is DD_REFUSED with the response kept; a response past the client's limit is DD_LIMIT. The HTTP
   status is response->http_status, and fg_client_http_status's. */
dd_status fg_get(fg_client* client, dd_string url, fg_header_list headers, dd_arena* arena, fg_response* out,
                 dd_error* error);

/* As fg_get, a POST of body. */
dd_status fg_post(fg_client* client, dd_string url, fg_header_list headers, dd_string body, dd_arena* arena,
                  fg_response* out, dd_error* error);

/* As fg_get, for SEC: an https sec.gov URL on port 443, the client's User-Agent required, and at least
   FG_SEC_INTERVAL_MS between the starts of two of the client's SEC requests, slept through its clock. DD_IO when the
   clock fails or runs backwards. */
dd_status fg_sec_get(fg_client* client, dd_string url, dd_arena* arena, fg_response* out, dd_error* error);

/* The HTTP status of the last response the client's transport gave, 0 before the first: what a call that does not
   return its response, such as fg_sec_tickers, saw when it answered DD_REFUSED. */
int32_t fg_client_http_status(const fg_client* client);

/* ---- Text --------------------------------------------------------------------------------------------------- */

/* Appends value to out percent-encoded: everything but ASCII letters, digits and - _ . ~. */
dd_status fg_url_encode(dd_string value, dd_memory_file* out, dd_error* error);

/* Whether text is valid UTF-8 without NUL; with controls, without C0 and C1 control characters either. */
bool fg_utf8_valid(dd_string text, bool controls);

/* Whether text equals literal, ASCII letters compared without case. */
bool fg_ascii_iequal(dd_string text, const char* literal);

#ifdef __cplusplus
}
#endif

#endif
