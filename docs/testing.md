# Testing

`dd test` builds Debug and Release and runs nine CTests in each (`.\dd.ps1` on
Windows, `./dd` on Linux); `dd test-debug` and `dd test-release` run one
configuration, and arguments after the command go to CTest, as in
`.\dd.ps1 test -R sec`. Every test is labelled `findata` and `headless` and has
a timeout. None reaches a provider or needs credentials, a persistent dataset or
an implicitly loaded environment file.

| CTest | Coverage |
|---|---|
| data | Strict UTF-8 JSON, surrogate pairs, deterministic objects, exact integers and numeric range checks, RFC 4180 multiline CSV, explicit BOM/quoted `.env` parsing and upward loading, number text under a decimal-comma locale |
| transport | GET/POST injection, validation, errors/retained HTTP bodies, size limits, buffer ownership, SEC User-Agent/pacing with a fake clock, UTF-8 file paths |
| sec | Ticker map, paginated filings, XSL document paths, companyfacts and filed knowledge time, Markdown tables/entities/filtering (cover dropped only up to a recognised end, code-point table padding, browser-compatible comment ends and `colspan`), iXBRL scaling/sign/context/continuation handling |
| sources | First-release versus latest FRED, missing values, CFTC/FINRA records and the public provider-neutral date/query/pagination helpers |
| cli_fixtures | Every source through the actual CLI runner, JSON/JSONL outputs, argument validation, credential precedence, malformed/provider/I/O errors |
| cli_help | Native CLI help and command discovery |
| cli_invalid | Native process fails on invalid commands |
| cli_unicode | Native process receives a real UTF-8 path including non-BMP characters; exercises Windows wide argv, not just injected arguments |
| transport_loopback | Real WinHTTP/libcurl GET and binary POST, retained 404, explicit cookies and no implicit jar, no redirects/auth retention, limits and timeout; listener is bound to loopback and always disposed |

Each suite prints what passed, such as `sources: 267 checks passed (offline
fixtures)` or `cli: 1884 checks passed (fixture transport only)`; CTest shows it
with `-V`, and on failure. A suite stops at its first failing `CHECK`, naming
the file, line and condition.

## Fixtures

The provider responses the suites replay are synthetic and live in
`tests/fixtures/`. So do the `.env` files, which hold only test strings and are
tracked on purpose. Their bytes are the test data: `.gitattributes` marks them
`-text`, so the CRLF inside quoted CSV fields survives every checkout. Suites
receive absolute fixture directories. `transport` and `transport_loopback`
write the same file names under their build tree's `tmp/`, so they share a CTest
resource lock.

## The loopback listener

`tests/transport-loopback.ps1` binds a listener to 127.0.0.1 on a free port and
runs `test_transport` with `FG_TEST_HTTP_BASE` naming it, so the native
transport makes real HTTP requests that never leave the machine; it checks every
request the transport sends and fails on any it does not expect. The listener is
a PowerShell 7 script: CMake registers the test only where it finds `pwsh`,
which GitHub's Windows and Ubuntu runners both have.

## Sanitizers

`dd asan` builds the `windows-asan` or `linux-asan` preset - Debug with
`FG_SANITIZE` on, in `build/x64-windows/asan` or `build/x64-linux/asan` - and
runs the same nine tests: under AddressSanitizer with MSVC, and under
AddressSanitizer and fatal UndefinedBehaviorSanitizer with GCC. The parsers walk
untrusted provider bytes with explicit length arithmetic and convert numbers
exactly, which is what these catch and a passing suite alone does not; CI runs
them on both platforms after the suite.

## Limits of the evidence

Fixtures establish deterministic request/response behavior, not continued uptime
or unchanged contracts at live providers. Authenticated FRED requests are not run
in CI. Consumers must supply their own authorized credentials.
No financial efficacy or production scoring claims follow from these tests.

CFTC/FINRA inputs are explicit CSV/TSV, not arbitrary archived spreadsheets.
Unsupported iXBRL transforms remain explicit null values with source metadata;
nested HTML tables flatten. Streaming callbacks/CLI output are not transactional.
Size and pagination caps are intentional and return errors rather than silently
truncating data.
