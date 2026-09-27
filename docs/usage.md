# Using libfindata

## C library

See the [README](../README.md#using-it) for CMake integration. The consumer
chooses the CRT. Adding libfindata as a dependency does not build its tests.
With `FG_BUILD_OS` on, the example CLI is available as the `findata_cli` target
but is not built by default in consumer projects.

| Public header | Purpose |
|---|---|
| [fg.h](../include/fg.h) | Requests, responses, transport, clock and client |
| [fg_data.h](../include/fg_data.h) | JSON, CSV and `.env` parsing, exact number conversions and JSON construction |
| [fg_sec.h](../include/fg_sec.h) | SEC EDGAR acquisition, HTML-to-Markdown and inline XBRL |
| [fg_sources.h](../include/fg_sources.h) | FRED/ALFRED, CFTC and FINRA |
| [fg_source_utils.h](../include/fg_source_utils.h) | Helpers for sources an application writes over the client |
| [fg_os.h](../include/fg_os.h) | Native transport and clock, file reading and `.env` discovery |
| [dd.h](../include/dd.h) | Shared status, error, string and memory types |

This example fetches SEC companyfacts into the caller's arena. The caller
supplies an allocator and a real contact-bearing User-Agent, and can pass
`NULL` for `error` if it only needs the status. The caller frees or restores
`arena` once it is done with `facts`.

```c
#include "fg_os.h"
#include "fg_sec.h"

dd_status load_companyfacts(const dd_allocator* alloc, dd_string user_agent,
                            uint64_t cik, dd_arena* arena, fg_json** facts,
                            dd_error* error)
{
    fg_transport transport = {0};
    fg_client_config config = {0};
    fg_client* client = NULL;
    dd_arena scratch;
    dd_status status = fg_os_transport_open(alloc, &transport, error);
    dd_arena_init_growable(&scratch, alloc, 0);
    if (status == DD_OK)
    {
        config.transport = &transport;
        config.clock = fg_os_clock();
        config.user_agent = user_agent;
        status = fg_client_create(&config, alloc, &client, error);
    }
    if (status == DD_OK)
    {
        status = fg_sec_companyfacts(client, cik, arena, &scratch, facts, error);
    }
    fg_client_destroy(client, alloc);
    fg_os_transport_close(&transport, alloc);
    dd_arena_free(&scratch);
    return status;
}
```

`dd_string` borrows UTF-8 bytes with an explicit length. JSON trees copy what
they keep into their arena, and callback records are borrowed until the
callback returns. Use a client from one thread at a time, and keep its
transport and clock alive until it is destroyed.

The native transports validate TLS, limit response size, do not follow
redirects and do not keep a cookie jar. Plain HTTP is allowed only on
loopback. An HTTP response outside 2xx returns `DD_REFUSED`; read its status
from `fg_response.http_status` or `fg_client_http_status`. Allocation refusal
returns `DD_NO_MEMORY`, or `DD_LIMIT` when a fixed arena runs out of room.

## CLI examples

Pass these arguments to `.\dd.ps1 run` on Windows, `./dd run` on Linux, or the
built `findata` executable. Use `--help` for syntax, options and limits.

```text
sec map --ticker AAPL
sec companyfacts --cik 320193
sec filings --cik 320193 --since 2024-01-01
fred observations --series JTSJOL --start 2023-01-01 --end 2023-01-31
cftc --url https://YOUR-PROVIDER/tff.csv --known-date-column published
cftc --url "https://publicreporting.cftc.gov/resource/gpe5-46if.csv?$where=cftc_contract_market_code=%2713874A%27"
finra --file margin.csv --known-at 1706659200
convert --file filing.htm
xbrl --file filing.htm
```

Set `SEC_USER_AGENT` and `FRED_API_KEY` in the calling process. The CLI also
accepts explicit flags, which take precedence over the environment. Avoid
putting secrets in command history or source control. `.env` loading is
opt-in through `--env-dir ABSOLUTE-DIRECTORY` and has the lowest precedence.
Local commands do not require credentials.

Unix timestamps are UTC seconds. The CLI exits with the failing `dd_status`
and does not print request URLs containing credentials or provider bodies.
Records already written to stdout are not rolled back if a later page fails;
always check the exit status before using the output.

## Provider boundaries

What each source sends a provider, and the limits it keeps, are in
[the design](design.md#politeness-and-limits).

- SEC requires a real User-Agent and spaces request starts by at least
  120 ms per client. If you run multiple clients, coordinate their combined
  rate. Companyfacts knowledge time comes from `filed`, not the period end.
  A `null` in an optional SEC field reads as absent, as an omitted one does.
  Inline XBRL has no inferred filing date. Unsupported transforms produce
  `value: null` with the original text and format. A `sign="-"` negates a
  value once, so text that already carries its minus stays negative. In
  Markdown, tables nested in cells flatten.
- ALFRED first-release mode never falls back to revised observations. Every
  page must confirm the requested vintage and continue in strictly ascending
  observation date order. Use `--latest` only when you want revised data.
- CFTC and FINRA accept uncompressed CSV/TSV and explicit publication metadata.
  Grouped numbers take thousands separators in threes, with no leading zero
  except a lone `0`; a malformed number fails the file. They do not scrape
  landing pages or read Excel workbooks or historical CFTC ZIP archives.
- A CFTC file is read by the column names of the CFTC's own files or of its public reporting service
  (`publicreporting.cftc.gov`), whichever its first row uses. The service returns 1000 rows unless the query sets
  `$limit`, and needs no key.

### Preparing FINRA data

Download the workbook from
[FINRA Margin Statistics](https://www.finra.org/rules-guidance/key-topics/margin-accounts/margin-statistics).
Export the month (`YYYY-MM`) and debit balances (USD millions) to UTF-8 CSV
with headers `month,debit_balances`. Do not substitute the free-credit
columns, and leave missing balances blank.

If publication dates are known, put them in a separate `YYYY-MM-DD` column
and pass its header to `--known-date-column`. Otherwise use `--known-at`
for the snapshot's acquisition time in Unix seconds, or leave knowledge
time unknown.

## Where this lives

| Part | File | Symbols |
| --- | --- | --- |
| The public API | `include/` | the headers in the table above |
| The CLI and its help | `src/fg_cli.c` | `fg_cli_run`, `help`, `commands` |
| The transport and clock on Windows | `src/fg_os_win.c` | `fg_os_transport_open`, `fg_os_clock` |
| The transport elsewhere, through libcurl | `src/fg_os_curl.c` | `fg_os_transport_open` |
| The clock elsewhere | `src/fg_os_posix.c` | `fg_os_clock` |
| FINRA's columns | `src/fg_positioning.c` | `fg_finra_parse` |
| A FINRA file the tests read | `tests/fixtures/sources/finra.csv` | its header names the columns |
