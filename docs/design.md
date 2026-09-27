# libfindata design

libfindata acquires what an application analyses: SEC EDGAR's ticker map, submissions, filings and companyfacts, FRED
and ALFRED observations, and the CFTC's and FINRA's positioning files. It hands them over as JSON trees, as records
through a callback or as Markdown, each number as the provider wrote it, and stores and analyses nothing. The network,
the clock and the memory are the caller's. It follows [c.md](../../dd/docs/c.md), [memory.md](../../dd/docs/memory.md)
and [threads.md](../../dd/docs/threads.md); its tests follow [testing.md](../../dd/docs/testing.md).

## The parts

| Target | File | What it does |
| --- | --- | --- |
| `findata` | `fg_core.c` | The client: requests checked, the User-Agent added, SEC paced, responses judged |
| | `fg_data.c` | JSON trees that keep each number's text, CSV records, `.env` text |
| | `fg_sec.c` | SEC: the ticker map, submissions and their older pages, filings, a filing's document, companyfacts |
| | `fg_html.c`, `fg_xbrl.c` | A filing's HTML as Markdown, and its inline XBRL facts as a JSON array |
| | `fg_fred.c` | FRED and ALFRED observations, page by page |
| | `fg_positioning.c` | The CFTC's and FINRA's files, parsed from text in hand or fetched from a public URL |
| | `fg_source_utils.c` | Fields, dates, decimals, queries, the redacted JSON fetch and pagination, for any source |
| | `fg_base.c` | `fg_trap`, failures with words, and appending to a growing file |
| `findata_os` | `fg_os_win.c` | Windows, fenced: the WinHTTP transport, the clock and file reads |
| | `fg_os_posix.c`, `fg_os_curl.c` | Elsewhere, fenced: the clock and file reads; the libcurl transport |
| | `fg_os_env.c` | The search for a `.env` upward from a directory |
| `findata_cli` | `fg_cli.c` | The `findata` command: arguments, credentials, a client, the results written out |
| | `fg_cli_host.c` | The CLI's allocator, over `malloc` |
| | `fg_cli_main_win.c`, `fg_cli_main_posix.c` | The fenced entries: the arguments and the environment |

The files are in `src/` and the public headers in `include/`. `findata` makes no system call; `findata_os` is built
when `FG_BUILD_OS` is on, as it is by default; a consumer's build leaves `findata_cli` out unless it asks for it.
`findata_tests` is one program of seven suites over `tests/fg_test.h` and the synthetic `tests/fixtures/`.

## Data

- **A client is one block** ([memory.md](../../dd/docs/memory.md#instances-one-block)): `fg_client_init` places it in
  the caller's memory, `fg_client_create` takes it from an allocator. It copies the User-Agent and the clock table and
  borrows the transport; the transport and each table's `ctx` must outlive it. It holds the limits, when its last SEC
  request started, and the last HTTP status (`fg_client_http_status`).
- **A request is the caller's for the call** (`fg_request`), and **a response grows in the caller's arena**
  (`fg_response_init`): its header lines and its body are two memory files there. A status outside 200 to 299 is
  `DD_REFUSED` with the response kept for the caller to read. A response past the client's limit is `DD_LIMIT`, and the
  client empties a file a transport let grow past it.
- **A result lives in the caller's arena** ([memory.md](../../dd/docs/memory.md#results)): a JSON tree until that arena
  is restored or freed, and an `fg_sec_companyfact`'s views as long as their tree. A record given to a callback -
  `fg_sec_filing`, `fg_fred_observation`, `fg_cftc_record`, `fg_finra_record` - is borrowed until the callback returns.
- **Scratch is the call's** ([memory.md](../../dd/docs/memory.md#arenas-scratch)): responses, pages, the set of
  accessions seen and a TSV converted to CSV live there, and go back before the call returns. FRED gives each page back
  after it, and `fg_sec_filings` each older page unless its seen set grew into the memory after the page.
  `fg_sec_tickers`, `fg_sec_submissions`, `fg_sec_companyfacts`, `fg_xbrl_extract` and `fg_os_env_load_upward` refuse
  one arena as both; `fg_s_fetch` accepts it and keeps the response beside the tree; `fg_html_to_markdown`'s `out`
  must not grow in scratch.
- **Numbers keep their text**: a JSON number keeps its lexeme (`fg_json_number_text`), and `fg_json_write` writes it
  back as read, keys sorted; a `double` is a conversion beside it. Nesting stops at `FG_JSON_MAX_DEPTH` (128,
  `DD_LIMIT`), so the parse and the write keep a fixed array as their stack. No parser recurses: `fg_html.c` skips a
  script or style by a scan of its own, and a provider's document cannot deepen the C stack.
- **On failure** ([memory.md](../../dd/docs/memory.md#failure)): records already given stay given; an SEC call leaves
  `*out` untouched. `fg_sec_filing_fetch` discards a failed response from the caller's arena but keeps the HTTP status
  on the client. `fg_os_read_file` restores its arena; `fg_html_to_markdown` keeps `out` at its previous length.

## Threads

Everything runs on the caller's thread: libfindata creates no thread and keeps no mutable global
([threads.md](../../dd/docs/threads.md#the-rules)) but libcurl's: `fg_os_curl.c` sets libcurl's global state up once,
under a lock, for the first transport that opens, and never tears it down. A client and a native transport are each
used by one thread at a time, so fetches that overlap need a client and a transport each.

With a libcurl build that lacks thread-safe global initialization, open the first transport successfully before
starting other process threads. The transport's lock does not synchronize those threads.

## The sources

| Source | Calls | Reaches | Needs |
| --- | --- | --- | --- |
| SEC EDGAR | `fg_sec_*` (`include/fg_sec.h`) | `www.sec.gov`, `data.sec.gov` | an identifying User-Agent |
| FRED, ALFRED | `fg_fred_observations` | `api.stlouisfed.org` | an API key |
| CFTC, FINRA | `fg_cftc_fetch`, `fg_finra_fetch` | the public https URL the caller gives | nothing |
| An application's own | `fg_s_*` (`include/fg_source_utils.h`) over `fg_get` | its own | its own |

`fg_sec_ticker_cik`, `fg_sec_companyfacts_extract`, `fg_html_to_markdown`, `fg_xbrl_extract`, `fg_cftc_parse` and
`fg_finra_parse` work on what the caller already holds and reach no network. A record's knowledge time - when it was
known - is kept apart from its period: FRED's is the first release's `realtime_start`, set only in first-release mode;
companyfacts' is always the filed date; a positioning row's comes from a known-date column or `known_at`, or is unset.
No lag is guessed and no missing value becomes zero.

## Politeness and limits

What a provider asks of a client is kept in the library, so an application cannot leave it out.

- **SEC**: every request goes through `fg_sec_get`, which takes https to `sec.gov` or a subdomain on port 443 alone,
  and refuses a client without a User-Agent: SEC requires one that identifies the caller. The client's User-Agent is
  the only header a source sends SEC. The starts of a client's SEC requests are at least `FG_SEC_INTERVAL_MS` (120 ms)
  apart, slept through its clock. A start is recorded before the transport runs, so a failed request counts too; a
  clock that cannot be read, runs backwards or stands still across a sleep is `DD_IO`, so a broken clock cannot hold
  the loop. The pacing is per client: an application with several clients keeps their combined rate itself.
  `fg_sec_filings` follows an older submissions page unless its `filingTo` is before `since`, and each page once; a null
  `filingTo` is absent, so that page is followed.
- **FRED**: the key travels in the query (`api_key`), so `fg_s_fetch` replaces a failed fetch's words, keeping its
  status. Each page asks for JSON and holds at most 100000 observations; at most 5000 pages are followed (`DD_LIMIT`).
  First release (`FG_FRED_FIRST_RELEASE`, the default) asks for every vintage's first value and never falls back to a
  revised one; each page must confirm what was asked, or the call fails (`DD_MALFORMED`).
- **CFTC and FINRA**: the URL must be public https - a host, and no credentials, backslash, space or escape in its
  authority - and the request carries no header but the User-Agent. The body must be uncompressed CSV or TSV; one that
  starts as HTML or a ZIP archive is `DD_MALFORMED`. The CFTC's columns are named as in its own files or as in its
  public reporting service, whose dates may end in a midnight time. A failed fetch's words are replaced, since they may
  hold the URL.
- **Every source**: no cache, retry or backoff. A status outside 200 to 299, a provider's rate limit among them, is
  `DD_REFUSED` with the status in `fg_client_http_status`, and the caller decides when to ask again. A client's
  response limit is 256 MiB a file and its deadline 30 seconds a request, unless its config sets them.

## The transport

`fg_transport` is two functions and a context that the caller fills: `findata_os` from the system, a test from
fixtures. Its contract is in `include/fg.h`: check each request with `fg_request_check` before the network (https,
and plain http only to a loopback host), follow no redirect, keep no cookie, use no proxy or system credential, never
loosen a certificate check, and return `DD_OK` for any response with a status line, leaving the status to the client.
The native transports keep it like this:

| | WinHTTP (`src/fg_os_win.c`) | libcurl (`src/fg_os_curl.c`) |
| --- | --- | --- |
| Session | one WinHTTP session, with no proxy or User-Agent of its own | one easy handle, reset after each request |
| Redirects | disabled per request | not followed, and none allowed |
| Cookies, credentials | WinHTTP's cookies and authentication disabled | no cookie engine; `.netrc` ignored; no proxy |
| Certificates | no `SECURITY_FLAG_IGNORE_*` is ever set | the peer and the host name verified |
| Encodings | gzip and deflate decoded | any encoding libcurl decodes |
| Deadline | WinHTTP's timeouts set to the time left before each step | libcurl's whole-request and connect timeouts |
| Failure | `DD_TIMEOUT`, else `DD_IO` with the OS error | `DD_TIMEOUT`, `DD_NO_MEMORY`, else `DD_IO` with curl's code |

Both refuse a GET with a body, build each request's URL and header lines in an arena over the session's allocator
that is freed when the request returns, and ignore a close of a table they did not open. A response's `Set-Cookie`
lines come back as they are, so a source that needs a cookie scopes a `Cookie` header itself.

## The CLI

`findata_cli` builds the `findata` command; [usage.md](usage.md#cli-examples) shows its commands. `fg_cli_run`
(`src/fg_cli.h`) takes all it touches from an `fg_cli_env`: the transport (null for the system's), the clock, the
allocator, a lookup of the environment, and the output and error streams. The fenced entries fill it from `wmain` or
`main`; the cli suite fills it with the replay transport, a test clock and a lookup of its own. A run works in two
growing arenas over that allocator.

- **Credentials**: a flag, else the process's environment (`SEC_USER_AGENT`, `FRED_API_KEY`), else a `.env` found
  upward from `--env-dir`; no `.env` is read without that flag.
- **Local modes** - `convert`, `xbrl`, and `cftc` or `finra` with `--file` - open no client and refuse the network
  options; a local file may hold 256 MiB.
- **Output**: each record is a line of compact JSON, written and flushed as it comes, so a later failure does not take
  back earlier ones.
- **Failure** prints only `libfindata: <status>` and a pointer to `--help`, and exits with the `dd_status`: a transport,
  even an injected one, may echo a credential, so its words, the URLs, the bodies and the arguments are never printed.

## Tests stay offline

The suites - core, data, sec, sources, cli, os and transport - never reach a provider
([testing.md](../../dd/docs/testing.md#what-a-test-may-touch)).

- **Replay**: `fg_test_replay_transport` (`tests/fg_test.h`) answers from `fg_test_fixture`s in order, each pinning the
  exact URL and, where set, a header the request must carry; a request out of turn, to another URL or without that
  header fails before a response is written. The fixtures in `tests/fixtures/` are synthetic, kept byte for byte
  (`.gitattributes`), and found through `--data`, which CTest points at that folder.
- **Clocks**: `fg_test_clock_table` moves only when a test or a sleep moves it, and can stand still, step back or creep
  across a sleep; it records each sleep, so pacing is tested without waiting.
- **The native transports**: `os.native_validation` opens the real transport and gives it only requests it must refuse
  before the network. `transport.native_loopback` runs against `tests/transport-loopback.ps1`, a PowerShell 7.4
  listener on 127.0.0.1 at a port the system picks, where the script checks what arrives: the client's User-Agent, an
  `Authorization` header only where a request gives one, a binary POST returned intact, no cookie kept from a
  `Set-Cookie` and an explicit one sent as given, a redirect not followed, the response limit and the deadline.
  Without `--loopback` it reports a skip.
- **The build**: `findata-core-consumer` builds `findata` alone, with `FG_BUILD_OS` off, and fails if `findata_os`,
  `findata_cli` or a C++ compiler is configured; `alloc-sites` allows `malloc` in `src/fg_cli_host.c` alone;
  `findata-headers` compiles each public header by itself, as C and as C++.

Fixtures prove the parsers and the client against what the fixtures say; only a live run shows that a provider still
answers that way.

## Why

- **The caller provides the network, the clock and the memory**, so the library makes no system call
  ([c.md](../../dd/docs/c.md#the-operating-system-and-fenced-files)) and a test can replay a provider and move time.
- **No cache, retry or backoff**: what to keep and when to ask again are the application's decisions, made with what
  it stores; the library returns each status for it to decide.
- **Exact text**: a value reaches the application as the provider wrote it, never rounded through a `double` first.
- **Knowledge time apart from the period**: a backtest must see only what was known at the time, so FRED defaults to
  first release and no publication lag is guessed.
- **Redaction**: FRED's key rides in the query and a transport's words may repeat the URL, so a source replaces them
  and keeps the status.
- **A strict transport**: with redirects off, no secret a caller adds can reach another origin; with no cookie jar,
  only a `Cookie` header a source scopes is sent.

## Where this lives

| Part | File | Symbols |
| --- | --- | --- |
| The client, SEC's pacing | `src/fg_core.c` | `client_request`, `sec_pace`, `validate_url`, `fg_request_check` |
| JSON, CSV, `.env` | `src/fg_data.c` | `fg_json_parse`, `fg_json_write`, `fg_csv_parse`, `fg_env_parse` |
| SEC | `src/fg_sec.c` | `fetch_json`, `arenas_check`, `fg_sec_filings`, `older_file`, `filing_page` |
| Markdown, inline XBRL | `src/fg_html.c`, `src/fg_xbrl.c` | `fg_html_to_markdown`, `fg_xbrl_extract` |
| FRED | `src/fg_fred.c` | `base_url`, `fg_fred_observations` |
| CFTC, FINRA | `src/fg_positioning.c` | `public_url`, `positioning_fetch`, `positioning_parse` |
| Redacted fetches | `src/fg_source_utils.c` | `fg_s_fetch`, `fg_s_redact`, `fg_s_next` |
| Optional fields, grouped numbers | `src/fg_source_utils.c` | `fg_s_string`, `grouped_digits`, `fg_s_grouped_count`, `fg_s_grouped_decimal` |
| WinHTTP | `src/fg_os_win.c` | `fg_os_transport_open`, `winhttp_request`, `open_request`, `deadline` |
| libcurl | `src/fg_os_curl.c` | `fg_os_transport_open`, `curl_request`, `request_options`, `curl_fail` |
| The clock, file reads | `src/fg_os_win.c`, `src/fg_os_posix.c` | `fg_os_clock`, `fg_os_read_file` |
| A `.env` upward | `src/fg_os_env.c` | `fg_os_env_load_upward` |
| The CLI | `src/fg_cli.c`, `src/fg_cli_host.c` | `fg_cli_run`, `open_client`, `credential`, `fg_cli_allocator` |
| Replay, test clocks | `tests/fg_test.h`, `tests/fg_test.c` | `fg_test_replay_transport`, `fg_test_clock_table` |
| Transport tests | `tests/os_tests.c`, `tests/transport-loopback.ps1` | `os_native_validation`, `loopback_run` |
| Targets, tests registered | `CMakeLists.txt` | `findata`, `findata_os`, `findata_cli`, `findata_tests` |
| The core alone | `tests/core-consumer/CMakeLists.txt` | `consumer` |
