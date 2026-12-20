/* fg_test.h - what libfindata's suites share: a transport that replays fixtures, a clock the tests move, arenas over a
   test's tally, and small checks of text.
   SPDX-License-Identifier: MIT */

#ifndef FG_TEST_H
#define FG_TEST_H

#include "dd_test.h"

#include "fg.h"
#include "fg_data.h"

/* One response the replay gives, to the request it expects next. */
typedef struct fg_test_fixture
{
	const char* url; /* the exact URL expected */
	dd_string body;
	int32_t status;
	const char* headers;         /* raw header lines, or null */
	const char* required_header; /* a header the request must carry with required_value, or null */
	const char* required_value;
} fg_test_fixture;

/* Replays items in order: a request out of turn, to another URL or without the required header fails before any
   response is written. */
typedef struct fg_test_replay
{
	const fg_test_fixture* items;
	size_t count;
	size_t next;
} fg_test_replay;

dd_status fg_test_replay_get(void* ctx, const fg_request* request, fg_response* response, dd_error* error);

/* A transport over a replay, which must outlive it. */
fg_transport fg_test_replay_transport(fg_test_replay* replay);

typedef enum fg_test_clock_mode
{
	FG_TEST_CLOCK_SLEEPS = 0, /* a sleep moves the clock on by its length */
	FG_TEST_CLOCK_STUCK = 1,  /* a sleep does not move it */
	FG_TEST_CLOCK_BACK = 2,   /* a sleep moves it back a millisecond */
	FG_TEST_CLOCK_CREEPS = 3  /* a sleep moves it on a millisecond */
} fg_test_clock_mode;

/* A clock that moves only when a test or a sleep moves it; it records the sleeps asked for. */
typedef struct fg_test_clock
{
	uint64_t now;
	uint32_t sleeps[32];
	size_t sleep_count;
	fg_test_clock_mode mode;
} fg_test_clock;

fg_clock fg_test_clock_table(fg_test_clock* clock);

/* A clock that never moves, for clients that make no SEC request. */
fg_clock fg_test_still_clock(void);

/* A growable arena over the test's tally; dd_arena_free gives it back. */
void fg_test_arena(dd_test* t, dd_arena* arena);

/* A client from the test's tally over transport and a still clock, with user_agent (null for none). */
dd_status fg_test_client(dd_test* t, const fg_transport* transport, const char* user_agent, fg_client** out);

/* A fixture's bytes as text; empty, with the test failed, when it cannot be read. */
dd_string fg_test_text(dd_test* t, const char* name);

/* Whether text contains needle, and whether it is exactly literal. */
bool fg_test_contains(dd_string text, const char* needle);
bool fg_test_is(dd_string text, const char* literal);

/* A string that is not one: a null pointer with a length, which every call must refuse. */
dd_string fg_test_bad_string(size_t len);

/* The body and the headers of a response as text. */
dd_string fg_test_body(const fg_response* response);
dd_string fg_test_headers(const fg_response* response);

/* Appends literal to out. */
dd_status fg_test_put(dd_memory_file* out, const char* literal);

/* The suites, each defined in its own file. */
extern const dd_test_suite fg_core_suite;
extern const dd_test_suite fg_data_suite;
extern const dd_test_suite fg_sec_suite;
extern const dd_test_suite fg_sources_suite;
extern const dd_test_suite fg_cli_suite;
extern const dd_test_suite fg_os_suite;
extern const dd_test_suite fg_transport_suite;

/* The base URL of tests/transport-loopback.ps1's server, from --loopback; null when none was given. */
extern const char* fg_test_loopback;

#endif
