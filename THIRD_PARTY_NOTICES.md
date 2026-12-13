# Third-party notices

## Project code

libfindata is distributed under the [MIT license](LICENSE), copyright 2026
Zac Walker. It vendors no third-party code.

## External dependencies

External packages are not relicensed under libfindata's MIT license. CMake
finds libcurl through system packages on Linux. Windows uses SDK WinHTTP and
requires no external package restore. Package sources are not vendored here.

| Dependency | Licensing |
|---|---|
| [libcurl](https://curl.se/docs/copyright.html) | curl's permissive copyright and permission notice; used by the Linux transport |

Dependencies can have additional transitive dependencies depending on the
platform and selected package features. When distributing binaries, include
the license texts and notices required by every bundled dependency, not just
this summary. System packages provide their own copyright files.
Windows system libraries remain subject to the
applicable Microsoft terms.

## Provider data

The software license does not grant rights to provider data, account access,
provider trademarks, or redistribution of retrieved records. Users must comply
with each provider's terms, access entitlements, attribution requirements and
rate limits. The tracked test fixtures are synthetic, not a licensed market
dataset.
