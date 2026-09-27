# libfindata

libfindata (`fg_`) acquires SEC EDGAR filings and companyfacts, FRED and ALFRED observations, and CFTC and FINRA
positioning data on Windows and Linux. It is C17 on dd.h; the shared rules are in [dd's docs](../dd/README.md).

## Commands

Run from the repository root: `.\dd.ps1 <command>` in PowerShell on Windows, `./dd <command>` on Linux. There is no
macOS build: `./dd` stops on any other system.

| Task | Command |
| --- | --- |
| Build Debug and Release | `.\dd.ps1 build` (`debug` or `release` for one) |
| Test, headless | `.\dd.ps1 test-debug` (`test-release`, `test` for both); arguments after it go to CTest |
| One suite | `.\dd.ps1 test-debug -R findata-sec` (also `-core`, `-data`, `-sources`, `-cli`, `-os`, `-transport`) |
| One test | `build\x64-windows\debug\findata_tests.exe "sec.document_paths" --data tests\fixtures` |
| Sanitizers | `.\dd.ps1 asan` (AddressSanitizer; with GCC, fatal UBSan too) |
| Format | `.\dd.ps1 fmt` (clang-format from the PATH, over `include`, `src` and `tests`) |
| Run the CLI | `.\dd.ps1 run --help`: builds Release, then runs `findata` with the arguments |
| Analyze | `pwsh -NoProfile -File ..\tools\analyze.ps1 -Project libfindata` (`-Tidy` for `.clang-tidy`) |
| Remove the build | `.\dd.ps1 clean` (`build\x64-windows`; on Linux `build/x64-linux`) |
| Load MSVC into the shell | `.\dd.ps1 env` (Windows only) |

- `findata_tests` takes `*` and `?` patterns; `--list` prints its `suite.case` names. The os and cli cases write files:
  run them in their CTest directories, `build\x64-windows\debug\tests\findata-os` and `findata-cli`.
- The analyzers read a Debug build's `compile_commands.json` (`.csa.psd1`): build Debug first.
- `transport_loopback` is registered with `pwsh` 7.4 or later; otherwise `transport.native_loopback` reports a skip.

## Layout

- `include/` owns the public contracts. `findata` takes a transport and clock from its caller; `findata_os` provides
  them via WinHTTP or libcurl. `findata_cli` builds the example command over both. See [design.md](docs/design.md#the-parts).
- `tests/fg_test.h` provides replay, clocks and tallied arenas. `tests/core-consumer/` links only `findata`.
- `cmake/dd-dependencies.json` pins nothing.

## Rules

- **`findata` makes no system call and has no allocator of its own**: the network is an `fg_transport` and the clock an
  `fg_clock`; link WinHTTP and libcurl only into `findata_os` ([fenced files](../dd/docs/c.md#the-operating-system-and-fenced-files)).
- **The caller's memory**: a client is one block (`fg_client_init`, `fg_client_create`); results use the caller's arena
  and scratch is temporary ([design.md](docs/design.md#data)).
- **Every SEC request goes through `fg_sec_get`** (`src/fg_core.c`): https to `sec.gov` or a subdomain on port 443, the
  client's User-Agent, and `FG_SEC_INTERVAL_MS` (120 ms) between request starts, slept through its clock.
- **Transports stay strict**: no redirect, cookie jar, proxy or system credential, and certificates always checked
  ([design.md](docs/design.md#the-transport)). Each calls `fg_request_check` first: plain http is loopback only.
- **No cache, retry or backoff**: a failed request returns its status, and the caller decides what to repeat.
- **Numbers stay exact**: JSON keeps each number's text (`fg_json_number_text`) and FRED its decimal
  (`fg_fred_observation.value_text`); a `double` is a convenience beside them, never the record.
- **Knowledge time is not period time**: FRED defaults to first release and never falls back to revised values;
  companyfacts' knowledge time is the filed date; a missing value stays missing, never zero.
- **Errors carry no response body, URL query or credential** (`include/fg.h`): FRED's fetches and the CFTC and FINRA
  fetches replace the transport's words with `fg_s_redact`, keeping the status. Only `fg_trap` writes to a stream in
  `findata`.
- **Filter filings before checking their paths**: `fg_sec_filings` skips a form or date not asked for before it checks
  a document path; SEC's subfolder paths (`xslF345X03/edgardoc.xml`) are valid, empty, `.` and `..` segments are not.
- **Fixtures stay synthetic and byte-for-byte** (`-text` in `.gitattributes`); the only test network is loopback.
- **A call that allocates gets a `dd_test_refuse_each` case** ([testing.md](../dd/docs/testing.md#allocation)).
- **Consumer's choices**: never set `CMAKE_MSVC_RUNTIME_LIBRARY`; applications store and analyse acquired data.
- **price-app links `findata` and `findata_os`**: an API change updates it in the same step
  ([workspace.md](../dd/docs/workspace.md#what-depends-on-what)).

## Boundaries

- **Always:** keep provider identity, key and pacing rules in the library and document them in [design.md](docs/design.md#politeness-and-limits).
- **Ask first:** changing a public header, the CLI's commands, output or exit codes, what a source sends a provider,
  a dependency or pin, or dd.h ([dd-h.md](../dd/docs/dd-h.md#changing-it)).
- **Never:** reach a live provider or use a real key in a test; replay synthetic fixtures through `tests/fg_test.h`.
- **Never:** call `malloc` in library code; the CLI's allocator lives in `src/fg_cli_host.c`.
- **Never:** edit vendored dd files; change dd's master and copy it out ([dd-h.md](../dd/docs/dd-h.md#changing-it)).
- **Never:** commit a credential, a `.env` with real values, or downloaded provider data; keep them in the ignored
  `.env` and `data/`.

## Before finishing

1. Build: `.\dd.ps1 build`; warnings are errors ([c.md](../dd/docs/c.md#warnings)).
2. Test what the change touches: `.\dd.ps1 test-debug -R findata-<suite>`; then `.\dd.ps1 test`.
3. Format: `.\dd.ps1 fmt`.
4. Sanitizers, which CI does not run: `.\dd.ps1 asan`, and `./dd asan` on Linux or in WSL.
5. Run the analyzer command above, then again with `-Tidy` ([build.md](../dd/docs/build.md#analysis)).
6. Build and test the consumer: `..\price-app\dd.ps1 test`
   ([workspace.md](../dd/docs/workspace.md#what-depends-on-what)).
7. Report the commands you ran, what failed, and the platforms you did not check (CI tests Release on Windows and
   Ubuntu).

## Documents

| Read | When |
| --- | --- |
| [docs/design.md](docs/design.md) | before changing how the parts fit together, a source's politeness or a transport |
| [docs/usage.md](docs/usage.md) | before changing the public API or the CLI |
| [README.md](README.md) | for what libfindata acquires and how a consumer links it |
| [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) | before adding a dependency |
| [../dd/docs/c.md](../dd/docs/c.md) | before writing C: the language, names, errors, fenced files |
| [../dd/docs/memory.md](../dd/docs/memory.md) | before allocating, or adding a result or an arena |
| [../dd/docs/threads.md](../dd/docs/threads.md) | before sharing a client or a transport between threads |
| [../dd/docs/dd-h.md](../dd/docs/dd-h.md) | before using or changing a dd.h type or status |
| [../dd/docs/build.md](../dd/docs/build.md) | for the wrappers, the checks and the analyzers |
| [../dd/docs/testing.md](../dd/docs/testing.md) | before writing a test |
| [../dd/docs/workspace.md](../dd/docs/workspace.md) | for the repositories that depend on this one |
| [../dd/docs/docs.md](../dd/docs/docs.md) | before changing these documents |
