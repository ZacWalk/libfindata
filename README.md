# libfindata

[![CI](https://github.com/ZacWalk/libfindata/actions/workflows/ci.yml/badge.svg)](https://github.com/ZacWalk/libfindata/actions/workflows/ci.yml)

A C11 financial-data acquisition library and example CLI for Windows and Linux.
Callers choose how to store and use acquired records.

| Source | Acquisition |
|---|---|
| SEC EDGAR | Ticker/CIK map, recent and historical submissions, filing documents, HTML-to-Markdown, inline XBRL, and the distinct companyfacts API |
| FRED / ALFRED | Paginated first-release observations by default; revised/latest observations only by explicit request |
| CFTC / FINRA | Public CSV/TSV acquisition and parsing, with explicit publication-date provenance |

The library retains exact JSON number lexemes, integer timestamps/IDs, and
publication/knowledge times separately from observation, period or report
dates. Missing observations are not silently converted to zero.

## Using it

The static library `findata` (also `libfindata::findata`) has its headers in
`include/`. Its default transport is WinHTTP from the Windows SDK, and on Linux
the system's libcurl, which CMake finds (`libcurl4-openssl-dev` on Ubuntu). The
CRT is the consumer's choice. A project that adds libfindata never builds its
tests, and builds its CLI, `findata_cli`, only if it asks for that target.

```cmake
include(FetchContent)
FetchContent_Declare(libfindata
    GIT_REPOSITORY https://github.com/ZacWalk/libfindata.git
    GIT_TAG        <commit>)
FetchContent_MakeAvailable(libfindata)
target_link_libraries(app PRIVATE libfindata::findata)
```

| Header | What it gives |
|---|---|
| [fg.h](include/fg.h) | Strings, buffers, errors, the transport and the client: `fg_get`, `fg_post`, SEC's paced `fg_sec_get` |
| [fg_data.h](include/fg_data.h) | The one JSON, CSV and `.env` parser, its exact number conversions and its JSON constructors |
| [fg_sec.h](include/fg_sec.h) | SEC EDGAR: tickers, submissions, filings, documents, companyfacts, HTML-to-Markdown and inline XBRL |
| [fg_sources.h](include/fg_sources.h) | FRED/ALFRED observations and CFTC/FINRA positioning |
| [fg_source_utils.h](include/fg_source_utils.h) | Provider-neutral helpers for sources an application adds itself |

The headers document each callback and result.

```c
#include "fg.h"
#include "fg_sec.h"

fg_error error = {0};
fg_client *client = NULL;
fg_json *facts = NULL;
fg_client_options options = {0};
options.user_agent = FG_STR("Your application contact@example.org");
fg_status status = fg_client_create(NULL, &options, &client, &error);
if (status == FG_OK)
    status = fg_sec_companyfacts(client, 320193, &facts, &error);
/* Check status before consuming facts. */
fg_json_free(facts);
fg_client_free(client);
```

`fg_str` borrows UTF-8 bytes with an explicit length. Initialize owned buffers
and responses to `{0}` and release them using their matching free function.
JSON nodes own copies; callback records are borrowed until return. A client
with a NULL transport owns its default transport; an injected `fg_transport`
and its user context must outlive the client. Handles are single-threaded.

Injected `get`/`post` callbacks make fixture replay possible and let applications
adapt an existing transport without making this C library depend on it. Native
transports validate TLS, bound responses, disable redirects and never keep a
cookie jar. HTTP is allowed only for loopback testing; public acquisition
requires HTTPS.

Applications can build their own providers on the public transport and JSON
APIs. [fg_source_utils.h](include/fg_source_utils.h) exposes the
provider-neutral date/timestamp conversion, string/number validation, URL query
encoding, redacted JSON requests and bounded pagination helpers. Applications
must not include private headers from `src/` or copy the parser/transport.
[fg_sources.h](include/fg_sources.h) declares only the FRED/ALFRED and
CFTC/FINRA sources; market bar, corporate-action and price-adjustment types
belong to the applications that acquire such data.

## Building and testing

MSVC on Windows and GCC on Linux, both x64. The repository's `dd` wrappers
(`.\dd.ps1` on Windows, `./dd` on Linux) drive CMake and CTest through
`CMakePresets.json`:

```pwsh
.\dd.ps1 build          # Debug and Release (./dd build on Linux)
.\dd.ps1 test           # the suite in both
.\dd.ps1 asan           # the suite again, in Debug with AddressSanitizer (and fatal UBSan with GCC)
.\dd.ps1 run --help     # build Release and run the CLI
```

`dd.ps1` finds Visual Studio's C++ tools, and the CMake and Ninja they include;
Ubuntu needs `gcc cmake ninja-build libcurl4-openssl-dev` (CMake 3.21 or later).
Outputs stay in the build tree: `build/x64-windows/<debug|release|asan>/` holds
`findata.lib` and `findata.exe`, and `build/x64-linux/...` holds `libfindata.a`
and `findata`.

The tests reach no provider and need no credentials, `.env` file or persistent
data: synthetic fixtures answer every request through an injected transport,
and WinHTTP and libcurl themselves are tested against a listener on the
loopback address. That listener is a PowerShell 7 script, so its test is left
out where `pwsh` is not installed. [docs/testing.md](docs/testing.md) says what
each test covers.

## Example CLI

Run these as `.\dd.ps1 run <command>` (`./dd run` on Linux) or with the built
`findata`. `--help` lists all arguments, limits, output formats and credential
precedence. Unix timestamp arguments are UTC seconds.

```text
sec map --ticker AAPL --user-agent "Your application contact@example.org"
sec companyfacts --cik 320193 --user-agent "Your application contact@example.org"
sec filings --cik 320193 --since 2024-01-01 --user-agent "Your application contact@example.org"
fred observations --series JTSJOL --start 2023-01-01 --end 2023-01-31
cftc --url https://YOUR-PROVIDER/tff.csv --known-date-column published
finra --file margin.csv --known-at 1706659200
convert --file filing.htm
xbrl --file filing.htm
```

Set `SEC_USER_AGENT` and `FRED_API_KEY` in the calling process, or use the
documented explicit flags. `.env` loading is opt-in through
`--env-dir ABSOLUTE-DIRECTORY`; the library never reads credentials implicitly.
Do not put secrets in shell history or source control. Local conversion
commands need no credentials.

Records are compact JSON/JSONL, except explicit Markdown output. Streamed records
are not rolled back if a later page fails. Nonzero exits distinguish invalid
input, parse/I/O/HTTP errors, limits and missing records; errors never dump
credential-bearing request URLs or provider bodies.

### Important boundaries

- SEC requires a real configurable User-Agent and spaces request starts by at
  least 120 ms. Filing/XBRL and companyfacts are independent APIs. Companyfacts
  knowledge time is `filed`, not the accounting period end.
- ALFRED first-release mode never falls back to revised observations.
- CFTC/FINRA accept uncompressed CSV/TSV and explicit publication metadata.
  They do not scrape landing pages or decode arbitrary XLSX/historical CFTC ZIPs.
  Extract those externally before calling the pure parsers.
- Unsupported inline-XBRL transformations produce `value:null` with original
  text/format metadata; they are not guessed. Markdown nested tables flatten.

## License and data use

MIT; see [LICENSE](LICENSE) and the [third-party notices](THIRD_PARTY_NOTICES.md).
The license covers the software, not the records it retrieves. Users supply
their own authorized credentials and must follow provider terms, entitlements,
rate limits, attribution rules and redistribution restrictions. In particular,
availability through a public endpoint does not establish a right to redistribute
its data. This project is not affiliated with or endorsed by the providers.

No account data or production datasets are distributed. Tests use synthetic
fixtures. Local `data/`, build outputs and credential files are not part of the
source distribution. Do not include credentials, account responses or personal
datasets in bug reports.

## Documentation

- [docs/testing.md](docs/testing.md) - what each test covers, the sanitizer
  builds, and the limits of that evidence.
- [AGENTS.md](AGENTS.md) - conventions for contributors and coding agents.
