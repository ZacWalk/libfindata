/* fg_core.c - the client: request checks, the policy every request passes, SEC's pacing, and URL encoding.
   SPDX-License-Identifier: MIT */

#include "fg_base.h"

enum
{
	MAX_HEADERS = 64 /* a request's headers, the User-Agent the client adds included */
};

struct fg_client
{
	size_t size; /* the block's */
	const fg_transport* transport;
	fg_clock clock;
	size_t max_bytes;
	uint64_t last_start;
	uint32_t timeout_ms;
	int32_t http_status;
	bool started;
	size_t user_agent_len;
	uint8_t user_agent[FG_MAX_USER_AGENT];
};

void fg_response_init(fg_response* response, dd_arena* arena)
{
	memset(response, 0, sizeof *response);
	dd_memory_file_growable(&response->headers, arena);
	dd_memory_file_growable(&response->body, arena);
}

dd_status fg_response_append(dd_memory_file* file, dd_view_u8 bytes, size_t max_bytes, dd_error* error)
{
	if (file == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid response");
	}
	if (bytes.len > max_bytes || file->len > max_bytes - bytes.len)
	{
		return fg_fail(error, DD_LIMIT, "Response exceeds configured byte limit");
	}
	return fg_put(file, bytes, error);
}

/* ---- Text --------------------------------------------------------------------------------------------------- */

bool fg_ascii_iequal(dd_string text, const char* literal)
{
	size_t len = strlen(literal);
	size_t i;
	if (text.len != len || (len != 0 && text.p == NULL))
	{
		return false;
	}
	for (i = 0; i < len; ++i)
	{
		uint8_t c = text.p[i];
		if (c >= 'A' && c <= 'Z')
		{
			c = (uint8_t)(c + ('a' - 'A'));
		}
		if (c != (uint8_t)literal[i])
		{
			return false;
		}
	}
	return true;
}

bool fg_utf8_valid(dd_string text, bool controls)
{
	size_t i = 0;
	if (text.p == NULL && text.len != 0)
	{
		return false;
	}
	while (i < text.len)
	{
		uint8_t c = text.p[i];
		uint32_t cp;
		uint32_t minimum;
		size_t n;
		size_t j;
		i += 1;
		if (c < 0x80)
		{
			cp = c;
			n = 0;
			minimum = 0;
		}
		else if (c >= 0xc2 && c <= 0xdf)
		{
			cp = c & 31u;
			n = 1;
			minimum = 0x80;
		}
		else if (c >= 0xe0 && c <= 0xef)
		{
			cp = c & 15u;
			n = 2;
			minimum = 0x800;
		}
		else if (c >= 0xf0 && c <= 0xf4)
		{
			cp = c & 7u;
			n = 3;
			minimum = 0x10000;
		}
		else
		{
			return false;
		}
		if (n > text.len - i)
		{
			return false;
		}
		for (j = 0; j < n; ++j)
		{
			c = text.p[i];
			i += 1;
			if ((c & 0xc0u) != 0x80u)
			{
				return false;
			}
			cp = (cp << 6) | (c & 63u);
		}
		if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) || cp == 0 ||
		    (controls && (cp < 32 || (cp >= 127 && cp <= 159))))
		{
			return false;
		}
	}
	return true;
}

dd_status fg_url_encode(dd_string value, dd_memory_file* out, dd_error* error)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t start;
	size_t i;
	dd_status s = DD_OK;
	if (out == NULL || (value.p == NULL && value.len != 0))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid URL encoding input");
	}
	if (value.len > (SIZE_MAX - 1) / 3)
	{
		return fg_fail(error, DD_LIMIT, "Encoded URL size overflow");
	}
	start = out->len;
	for (i = 0; i < value.len && s == DD_OK; ++i)
	{
		uint8_t c = value.p[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
		    c == '.' || c == '~')
		{
			s = fg_put_byte(out, c, error);
		}
		else
		{
			uint8_t escape[3];
			escape[0] = '%';
			escape[1] = (uint8_t)hex[c >> 4];
			escape[2] = (uint8_t)hex[c & 15u];
			s = fg_put(out, dd_view_u8_make(escape, sizeof escape), error);
		}
	}
	if (s != DD_OK)
	{
		out->len = start;
	}
	return s;
}

/* ---- Request checks ----------------------------------------------------------------------------------------- */

static bool header_token(dd_string name)
{
	static const char extra[] = "!#$%&'*+-.^_`|~";
	size_t i;
	if (name.p == NULL || name.len == 0)
	{
		return false;
	}
	for (i = 0; i < name.len; ++i)
	{
		uint8_t c = name.p[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
		{
			continue;
		}
		if (c == 0 || memchr(extra, c, sizeof extra - 1) == NULL)
		{
			return false;
		}
	}
	return true;
}

static bool hex_digit(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* Whether host is a DNS name of valid labels, or an IPv6 literal in brackets. */
static bool host_valid(dd_string host)
{
	size_t label = 0;
	size_t i;
	if (host.len == 0 || fg_at(host, 0) == '.' || fg_at(host, host.len - 1) == '.')
	{
		return false;
	}
	if (fg_at(host, 0) == '[')
	{
		return true;
	}
	if (host.len > 253)
	{
		return false;
	}
	for (i = 0; i <= host.len; ++i)
	{
		if (i == host.len || fg_at(host, i) == '.')
		{
			if (label == 0 || label > 63 || fg_at(host, i - label) == '-' || fg_at(host, i - 1) == '-')
			{
				return false;
			}
			label = 0;
		}
		else
		{
			label += 1;
		}
	}
	return true;
}

static dd_status validate_url(dd_string url, bool sec, dd_error* error)
{
	size_t prefix;
	size_t end;
	size_t host_end;
	size_t i;
	dd_string host;
	uint32_t port = 0;
	bool secure;
	if (url.len == 0 || !fg_utf8_valid(url, true))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "URL must be nonempty valid UTF-8 without controls");
	}
	if (url.len >= 8 && fg_ascii_iequal(fg_slice(url, 0, 8), "https://"))
	{
		prefix = 8;
		secure = true;
	}
	else if (url.len >= 7 && fg_ascii_iequal(fg_slice(url, 0, 7), "http://"))
	{
		prefix = 7;
		secure = false;
	}
	else
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Only HTTPS URLs are permitted");
	}
	for (i = prefix; i < url.len; ++i)
	{
		char c = fg_at(url, i);
		if (c == '\\' || c == ' ' || c == '#')
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "URL contains forbidden characters");
		}
		if (c == '%')
		{
			if (url.len - i < 3 || !hex_digit(fg_at(url, i + 1)) || !hex_digit(fg_at(url, i + 2)))
			{
				return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid URL percent escape");
			}
			i += 2;
		}
	}
	end = prefix;
	while (end < url.len && fg_at(url, end) != '/' && fg_at(url, end) != '?')
	{
		end += 1;
	}
	host_end = prefix;
	if (prefix < end && fg_at(url, prefix) == '[')
	{
		host_end += 1;
		while (host_end < end && fg_at(url, host_end) != ']')
		{
			char c = fg_at(url, host_end);
			host_end += 1;
			if (!hex_digit(c) && c != ':' && c != '.')
			{
				return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid IPv6 URL host");
			}
		}
		if (host_end == end)
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "Unclosed IPv6 URL host");
		}
		host_end += 1;
	}
	else
	{
		while (host_end < end && fg_at(url, host_end) != ':')
		{
			char c = fg_at(url, host_end);
			host_end += 1;
			if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.'))
			{
				return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid URL host");
			}
		}
	}
	host = fg_slice(url, prefix, host_end);
	if (host.len == 0 || fg_at(host, 0) == '.' || fg_at(host, host.len - 1) == '.')
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid URL host");
	}
	if (!host_valid(host))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, host.len > 253 ? "URL host is too long" : "Invalid URL host label");
	}
	if (host_end < end)
	{
		if (fg_at(url, host_end) != ':' || host_end + 1 == end)
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid URL port");
		}
		for (i = host_end + 1; i < end; ++i)
		{
			char c = fg_at(url, i);
			if (c < '0' || c > '9')
			{
				return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid URL port");
			}
			port = port * 10 + (uint32_t)(c - '0');
			if (port > 65535)
			{
				return fg_fail(error, DD_INVALID_ARGUMENT, "URL port is out of range");
			}
		}
		if (port == 0)
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "URL port is out of range");
		}
	}
	if (sec)
	{
		bool sec_host = fg_ascii_iequal(host, "sec.gov");
		if (host.len > 8)
		{
			sec_host = fg_ascii_iequal(fg_slice(host, host.len - 8, host.len), ".sec.gov");
		}
		if (!secure || !sec_host || (port != 0 && port != 443))
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "SEC requests require an HTTPS sec.gov origin on port 443");
		}
	}
	else if (!secure && !fg_ascii_iequal(host, "localhost") && !fg_ascii_iequal(host, "127.0.0.1") &&
	         !fg_ascii_iequal(host, "[::1]"))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Plain HTTP is restricted to loopback test servers");
	}
	return DD_OK;
}

dd_status fg_request_check(const fg_request* request, dd_error* error)
{
	size_t i;
	dd_status s;
	if (request == NULL || (request->body.p == NULL && request->body.len != 0) ||
	    (request->headers.p == NULL && request->headers.len != 0))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid request");
	}
	if (request->headers.len > SIZE_MAX / sizeof(fg_header))
	{
		return fg_fail(error, DD_LIMIT, "Request header count overflow");
	}
	s = validate_url(request->url, false, error);
	if (s != DD_OK)
	{
		return s;
	}
	for (i = 0; i < request->headers.len; ++i)
	{
		const fg_header* h = &request->headers.p[i];
		if (!header_token(h->name) || !fg_utf8_valid(h->value, true))
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid HTTP header");
		}
		/* Framing, routing, proxy authentication and connection management belong to the transport, not to the
		   caller's headers. */
		if (fg_ascii_iequal(h->name, "host") || fg_ascii_iequal(h->name, "content-length") ||
		    fg_ascii_iequal(h->name, "transfer-encoding") || fg_ascii_iequal(h->name, "connection") ||
		    fg_ascii_iequal(h->name, "proxy-authorization") || fg_ascii_iequal(h->name, "proxy-connection"))
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "HTTP routing or framing header is not caller configurable");
		}
	}
	return DD_OK;
}

/* ---- The client --------------------------------------------------------------------------------------------- */

size_t fg_client_size(const fg_client_config* config)
{
	(void)config;
	return (sizeof(fg_client) + 7u) & ~(size_t)7u;
}

static dd_status config_check(const fg_client_config* config, dd_error* error)
{
	size_t i;
	if (config == NULL || config->transport == NULL ||
	    (config->transport->get == NULL && config->transport->post == NULL))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "A client needs a transport with a callback");
	}
	if (config->clock.now_ms == NULL || config->clock.sleep_ms == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "A client needs a clock and a sleep");
	}
	if (!fg_utf8_valid(config->user_agent, true) || config->user_agent.len > FG_MAX_USER_AGENT)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Invalid User-Agent");
	}
	if (config->user_agent.len != 0)
	{
		for (i = 0; i < config->user_agent.len; ++i)
		{
			if (config->user_agent.p[i] != ' ')
			{
				break;
			}
		}
		if (i == config->user_agent.len)
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "User-Agent cannot consist only of whitespace");
		}
	}
	return DD_OK;
}

dd_status fg_client_init(dd_slice_u8 block, const fg_client_config* config, fg_client** out, dd_error* error)
{
	fg_client* client;
	dd_status s;
	if (out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing client output");
	}
	s = config_check(config, error);
	if (s != DD_OK)
	{
		return s;
	}
	if (block.p == NULL || block.len < fg_client_size(config) || ((uintptr_t)block.p & 7u) != 0)
	{
		return fg_fail(error, DD_TOO_SMALL, "The block is smaller than fg_client_size, or not aligned to 8");
	}
	client = (fg_client*)(void*)block.p;
	memset(client, 0, sizeof *client);
	client->size = fg_client_size(config);
	client->transport = config->transport;
	client->clock = config->clock;
	client->max_bytes = config->max_response_bytes != 0 ? config->max_response_bytes : (size_t)FG_DEFAULT_MAX_RESPONSE;
	client->timeout_ms = config->timeout_ms != 0 ? config->timeout_ms : (uint32_t)FG_DEFAULT_TIMEOUT_MS;
	client->user_agent_len = config->user_agent.len;
	if (config->user_agent.len != 0)
	{
		memcpy(client->user_agent, config->user_agent.p, config->user_agent.len);
	}
	*out = client;
	return DD_OK;
}

dd_status fg_client_create(const fg_client_config* config, const dd_allocator* alloc, fg_client** out, dd_error* error)
{
	size_t size = fg_client_size(config);
	uint8_t* p;
	dd_status s;
	if (alloc == NULL || out == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "A client needs an allocator and an output");
	}
	s = config_check(config, error);
	if (s != DD_OK)
	{
		return s;
	}
	p = (uint8_t*)dd_alloc(alloc, size);
	if (p == NULL)
	{
		return fg_fail(error, DD_NO_MEMORY, "Cannot allocate client");
	}
	s = fg_client_init(dd_slice_u8_make(p, size), config, out, error);
	if (s != DD_OK)
	{
		dd_free(alloc, p, size);
	}
	return s;
}

void fg_client_destroy(fg_client* client, const dd_allocator* alloc)
{
	if (client != NULL)
	{
		dd_free(alloc, client, client->size);
	}
}

int32_t fg_client_http_status(const fg_client* client)
{
	return client != NULL ? client->http_status : 0;
}

/* Waits until FG_SEC_INTERVAL_MS have passed since the client's last SEC request started, and records this one. */
static dd_status sec_pace(fg_client* client, dd_error* error)
{
	uint64_t now = client->clock.now_ms(client->clock.ctx);
	if (now == UINT64_MAX || (client->started && now < client->last_start))
	{
		return fg_fail(error, DD_IO, "SEC monotonic clock failed or moved backwards");
	}
	while (client->started && now - client->last_start < FG_SEC_INTERVAL_MS)
	{
		uint64_t previous = now;
		uint32_t delay = (uint32_t)(FG_SEC_INTERVAL_MS - (now - client->last_start));
		client->clock.sleep_ms(client->clock.ctx, delay);
		now = client->clock.now_ms(client->clock.ctx);
		if (now == UINT64_MAX || now <= previous)
		{
			return fg_fail(error, DD_IO, "SEC sleep clock did not advance monotonically");
		}
	}
	client->last_start = now;
	client->started = true;
	return DD_OK;
}

static dd_status client_request(fg_client* client, dd_string url, fg_header_list headers, dd_string body, bool post,
                                bool sec, dd_arena* arena, fg_response* out, dd_error* error)
{
	fg_header combined[MAX_HEADERS];
	fg_request request;
	dd_error transport_error;
	dd_status s;
	size_t i;
	bool has_agent = false;
	if (client == NULL || out == NULL || arena == NULL)
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Missing client, arena or response output");
	}
	fg_response_init(out, arena);
	memset(&request, 0, sizeof request);
	request.url = url;
	request.headers = headers;
	request.body = body;
	request.max_bytes = client->max_bytes;
	request.timeout_ms = client->timeout_ms;
	s = fg_request_check(&request, error);
	if (s != DD_OK)
	{
		return s;
	}
	if ((post && client->transport->post == NULL) || (!post && client->transport->get == NULL))
	{
		return fg_fail(error, DD_INVALID_ARGUMENT, "Transport does not implement requested method");
	}
	if (sec)
	{
		s = validate_url(url, true, error);
		if (s != DD_OK)
		{
			return s;
		}
		if (client->user_agent_len == 0)
		{
			return fg_fail(error, DD_INVALID_ARGUMENT, "SEC requests require a configured identifying User-Agent");
		}
	}
	for (i = 0; i < headers.len; ++i)
	{
		if (fg_ascii_iequal(headers.p[i].name, "user-agent"))
		{
			has_agent = true;
		}
	}
	if (!has_agent && client->user_agent_len != 0)
	{
		if (headers.len >= MAX_HEADERS)
		{
			return fg_fail(error, DD_LIMIT, "Too many request headers");
		}
		if (headers.len != 0)
		{
			memcpy(combined, headers.p, headers.len * sizeof(fg_header));
		}
		combined[headers.len].name = dd_string_cstr("User-Agent");
		combined[headers.len].value = dd_string_make(client->user_agent, client->user_agent_len);
		request.headers.p = combined;
		request.headers.len = headers.len + 1;
	}
	if (sec)
	{
		s = sec_pace(client, error);
		if (s != DD_OK)
		{
			return s;
		}
	}
	transport_error.status = DD_OK;
	transport_error.text[0] = '\0';
	s = post ? client->transport->post(client->transport->ctx, &request, out, &transport_error)
	         : client->transport->get(client->transport->ctx, &request, out, &transport_error);
	client->http_status = out->http_status;
	if (out->body.len > client->max_bytes || out->headers.len > client->max_bytes)
	{
		if (out->body.len > client->max_bytes)
		{
			out->body.len = 0;
		}
		if (out->headers.len > client->max_bytes)
		{
			out->headers.len = 0;
		}
		return fg_fail(error, DD_LIMIT, "Response exceeds configured byte limit");
	}
	if (s != DD_OK)
	{
		if (transport_error.status != s || transport_error.text[0] == '\0')
		{
			return fg_fail(error, s, "Transport callback failed");
		}
		if (error != NULL)
		{
			*error = transport_error;
		}
		return s;
	}
	if (out->http_status < 100 || out->http_status > 599)
	{
		return fg_fail(error, DD_REFUSED, "Transport returned an invalid HTTP status");
	}
	if (out->http_status < 200 || out->http_status >= 300)
	{
		return fg_fail(error, DD_REFUSED, "HTTP response is not successful");
	}
	return DD_OK;
}

dd_status fg_get(fg_client* client, dd_string url, fg_header_list headers, dd_arena* arena, fg_response* out,
                 dd_error* error)
{
	return client_request(client, url, headers, dd_string_make(NULL, 0), false, false, arena, out, error);
}

dd_status fg_post(fg_client* client, dd_string url, fg_header_list headers, dd_string body, dd_arena* arena,
                  fg_response* out, dd_error* error)
{
	return client_request(client, url, headers, body, true, false, arena, out, error);
}

dd_status fg_sec_get(fg_client* client, dd_string url, dd_arena* arena, fg_response* out, dd_error* error)
{
	fg_header_list none;
	none.p = NULL;
	none.len = 0;
	return client_request(client, url, none, dd_string_make(NULL, 0), false, true, arena, out, error);
}
