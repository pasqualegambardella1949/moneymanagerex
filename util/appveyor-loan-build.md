# Loan development CI profile

The `feature/loan-amortization-v2` branch uses a development-only AppVeyor
profile: Windows x64, Release, portable ZIP, no deployment. The normal
configuration retains x64 and Win32 and the full package target. The tag
guard disables fast packaging and the cache experiment for tagged builds.
The portable ZIP still receives the existing empty `mmexini.db3` marker.

## Compiler cache experiment

The upstream config deliberately sets `CLCACHE_DISABLE=1` (since the
transition to VS2022 in 2024). Do not assume clcache 4.1.0 is compatible with
the current toolchain merely because CMake finds its executable.

Dependency installation still uses the original disabled-cache policy.
Before building MMEX, the loan-only profile runs a disposable double
compilation and checks that the second invocation restores the exact object
bytes and increments the hit counter. On probe failure, it falls back to
normal compilation. If the probe succeeds, it enables the isolated, bounded
512 MiB object cache with preprocessor-based keys rather than direct mode.
It resets statistics after the probe to measure only the real MMEX build.
No linked executables, generated database files or build tree are cached.

If the full compile shows a compatibility issue (the small probe cannot
rule this out), set `MMEX_LOAN_TRY_CLCACHE: '0'` in the branch-specific
environment block. That retains the portable-only profile but uses the
original disabled-cache policy. These changes do not modify loan code.

## Measuring build time

The first successful experimental run fills the compiler cache. Editing
`.appveyor.yml` also invalidates the existing wxWidgets cache because the
original cache entries depend on that file. A cold build may therefore
be slower. Do not compare it directly with subsequent warm builds.

Compare runs using the timestamped "Building MMEX" and "Creating portable
ZIP" markers and the final `clcache -s` statistics. A warm cache only helps
when the compiler inputs are unchanged, and the archive/cache transfer costs
must be included when assessing total wall time. The speed improvement and
Windows compatibility still need to be established by real CI runs.
