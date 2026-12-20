# libfindata

[![CI](https://github.com/ZacWalk/libfindata/actions/workflows/ci.yml/badge.svg)](https://github.com/ZacWalk/libfindata/actions/workflows/ci.yml)

A C17 financial-data acquisition library and example CLI for Windows and Linux.
Callers choose how to store and use acquired records.

| Source | Acquisition |
|---|---|
| SEC EDGAR | Ticker/CIK map, recent and historical submissions, filing documents, HTML-to-Markdown, inline XBRL, and the distinct companyfacts API |
| FRED / ALFRED | Paginated first-release observations by default; revised/latest observations only by explicit request |
| CFTC / FINRA | Public CSV/TSV acquisition and parsing, with explicit publication-date provenance |

The library preserves exact JSON number text and integer timestamps and IDs.
It keeps knowledge time separate from the observation or reporting period
and does not turn missing observations into zero.

![The findata CLI emits three FINRA JSONL records from a bundled fixture, including a missing balance and an unknown publication time](docs/screenshot.png)

*FINRA example using bundled synthetic data. No network or credentials required.*

## Using it

`libfindata::findata` is the static core. It makes no system calls and uses
caller-provided memory, transport and clock. The optional
`libfindata::findata_os` adds WinHTTP on Windows or libcurl on Linux, plus
the system clock and file helpers.

```cmake
include(FetchContent)
FetchContent_Declare(libfindata
    GIT_REPOSITORY https://github.com/ZacWalk/libfindata.git
    GIT_TAG        <commit>)
FetchContent_MakeAvailable(libfindata)
target_link_libraries(app PRIVATE libfindata::findata libfindata::findata_os)
```

With your own transport and clock, set `FG_BUILD_OS` to `OFF` before
`FetchContent_MakeAvailable` and link only `libfindata::findata`. This skips
libcurl discovery, the native helpers and the example CLI. The
[usage guide](docs/usage.md) has a C example and links to the public headers.

## Building and testing

Use the Visual Studio C++ build tools on Windows x64, or
`gcc g++ cmake ninja-build libcurl4-openssl-dev` on Ubuntu x64. CMake 3.21
or newer is required. The library and CLI are C17; the test build also checks
that public headers compile as C++.

```pwsh
.\dd.ps1 build        # Debug and Release
.\dd.ps1 test         # offline suites in both configurations
.\dd.ps1 asan         # run the sanitizer build
.\dd.ps1 run --help   # build Release and show CLI help
```

On Linux use `./dd` with the same commands. Outputs are under
`build/x64-windows/` or `build/x64-linux/`. Tests use synthetic fixtures and,
when PowerShell 7.4 or later is available, a loopback HTTP server. See
[the design](docs/design.md#tests-stay-offline) for what they cover and cannot prove.

## Example CLI

From the repository root, run the FINRA example in the screenshot:

```pwsh
.\dd.ps1 run finra --file tests\fixtures\sources\finra.csv --known-date-column Published
```

On Linux use `./dd run` and `tests/fixtures/sources/finra.csv`. The CLI emits
JSON or JSONL except for Markdown conversion. Live SEC requests require a
real `SEC_USER_AGENT`; FRED requires `FRED_API_KEY`. The
[usage guide](docs/usage.md#cli-examples) covers the other commands, credentials
and how to prepare a FINRA workbook export.

## License and data use

MIT; see [LICENSE](LICENSE) and the [third-party notices](THIRD_PARTY_NOTICES.md).
The license covers the software, not provider data. Follow each provider's
terms, rate limits, attribution and redistribution rules. This project is not
affiliated with or endorsed by the providers. Do not include credentials or
private data in bug reports.
