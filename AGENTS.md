# libfindata — agent instructions

[README.md](README.md): what libfindata acquires, how to build and use it.
[docs/testing.md](docs/testing.md): what each test covers and the limits of
that evidence. The headers in `include/` own the exact contracts: ownership,
lifetimes, limits and what each call refuses.

## Non-negotiables

- **Plain C11.** The library, CLI and tests are C11, with no C++ and no other
  library in the public API. Public names use `fg_`, a prefix that predates the
  rename and stays. equity-app and price-app link `findata`: keep its headers,
  functions and the `findata`/`findata_cli` targets as they are, and add rather
  than change.
- **Never set the CRT.** `CMAKE_MSVC_RUNTIME_LIBRARY` is the consumer's choice.
- **Transports come from the platform.** WinHTTP from the Windows SDK, and the
  system's libcurl through `find_package`; `cmake/dd-dependencies.json` pins
  nothing. Do not add a second acquisition path to CMake.
- **Every source goes through an injectable `fg_transport`.** Default
  transports disable redirects and cookie storage and never disable TLS
  certificate verification; plain HTTP is for the loopback test alone.
- **Tests never reach a provider.** Every network path is reachable offline
  through the synthetic fixtures in `tests/fixtures/` or the loopback listener;
  tests need no live provider, API key, `.env` or persistent data.
- **No implicit credentials or storage.** The library never writes stdout; the
  CLI owns formatting. Error messages never carry URLs holding keys, or provider
  bodies. Native Windows argv is converted from UTF-16 to UTF-8.
- **Failures say so.** `fg_status` plus `fg_error`; never swallow a parser, HTTP
  or limit error or return successful empty or zero data. Missing fields are
  explicit.
- **One parser, exact numbers.** JSON, CSV and `.env` go through `fg_data.c`;
  keep exact decimal lexemes and integer timestamps and IDs rather than routing
  them through `double`.
- **Knowledge time is not period time.** Keep release and knowledge times apart
  from observation, period and report dates. FRED defaults to first-release
  ALFRED, with no revised fallback.
- **SEC requests use `fg_sec_get`**: a configured real User-Agent and 120 ms
  between request starts. Filter excluded filings before download-path
  restrictions; SEC's XSL document subpaths are legitimate, traversal is not.
- **Acquisition only.** Models, scoring, prompts, LLM integrations, orders,
  WebSocket streaming, databases and report models belong to applications.
  Never commit credentials, account responses or production datasets.

## Layout

| Path | Holds |
|---|---|
| `include/fg.h`, `src/fg_core.c`, `src/fg_transport.c` | Strings, buffers, errors, the client and its pacing; the WinHTTP and libcurl transports |
| `include/fg_data.h`, `src/fg_data.c` | The JSON, CSV and `.env` parser, exact number conversions, `.env` upward loading |
| `include/fg_sec.h`, `src/fg_sec.c`, `src/fg_html.c`, `src/fg_xbrl.c`, `src/fg_sec_internal.h` | SEC EDGAR acquisition, HTML-to-Markdown and inline XBRL |
| `include/fg_sources.h`, `src/fg_fred.c`, `src/fg_positioning.c` | FRED/ALFRED and CFTC/FINRA |
| `include/fg_source_utils.h`, `src/fg_sources_internal.c`, `src/fg_sources_internal.h` | Provider-neutral helpers for application-owned sources; the internal headers are not application API |
| `src/main.c`, `src/fg_cli.c` | The CLI's entry point and its runner, which `test_cli` drives with an injected transport |
| `tests/` | `test.h`'s `CHECK`/`OK` and fixture transport, one C program per suite, the loopback listener (`transport-loopback.ps1`) and the Unicode argv check (`cli-unicode.cmake`) |
| `tests/fixtures/` | Synthetic provider responses and `.env` files, kept byte for byte (`-text`) |
| `cmake/` | The dependency loader every repository here shares, and its empty pin manifest |

## Verifying a change

Build and test as [README.md](README.md#building-and-testing) shows, and read
each suite's count, not just the exit code. Done means `.\dd.ps1 test` and
`.\dd.ps1 asan` pass on Windows, and `./dd test` and `./dd asan` on Linux or
WSL, with no warning at MSVC's `/W4` or GCC's `-Wall -Wextra -Wpedantic`. Prove
that a new negative-path check fails before the fix; green happy-path fixtures
alone are not evidence.

With a Debug build present, both analyses report 0 diagnostics, run from the
workspace folder above this one:

```pwsh
pwsh -NoProfile -File tools\analyze.ps1 -Project libfindata -ClangTidy <clang-tidy.exe>        # Clang Static Analyzer
pwsh -NoProfile -File tools\analyze.ps1 -Project libfindata -ClangTidy <clang-tidy.exe> -Tidy  # .clang-tidy's checks
```

Visual Studio installs clang-tidy in `VC\Tools\Llvm\x64\bin`. The analyzer reads
one translation unit at a time, so it cannot see that `fg_fail` answers the
failure it records, never `FG_OK`; where that leads it down a success that
cannot happen, the line carries a `NOLINTNEXTLINE` saying so. Any other finding
is fixed, or excused the same way with its reason.

## Style

Tabs, Allman braces, 120 columns, `/* */` comments, and comments only where code
needs explaining. `.\dd.ps1 fmt` applies `.clang-format` to `include`, `src` and
`tests`; it needs clang-format on the PATH, and Visual Studio ships one in
`VC\Tools\Llvm\x64\bin`. Scratch files go under `tmp/`.
