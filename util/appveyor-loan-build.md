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

The first experimental run (30267e5) reached the hosted job time limit:
the log shows ~35 minutes rebuilding wxWidgets and curl, then application
compilation until 59:46, without a new compiler error. The clcache probe
succeeded, but neither a package nor final cache statistics were produced.

Cold dependency builds are now explicitly staged. If the loan job detects
missing dependency headers/libraries after cache restoration, it installs
the dependencies, verifies their files, and exits successfully with
`appveyor exit` so AppVeyor still runs finalization and saves the cache.
The log says `DEPENDENCY CACHE WARMUP COMPLETE`. This job intentionally
has no MMEX artifact: rebuild the **same commit** to compile and package
using the restored dependency caches. A job with warm dependencies
continues directly to MMEX and the compiler-cache probe.

The dependency caches now use stable keys generated during init, based
on their versions, architecture, toolset/SDK, configuration and build
options. Increment the key revision if library build flags change outside
the represented options. Ordinary commits or unrelated edits to the CI
configuration no longer intentionally invalidate these dependency caches.
The compiler cache remains separate. Only a completed real MMEX build
establishes its application hit rate; do not treat a successful warmup as
a compiled application or compare the cold and warm durations directly.

Compare runs using the timestamped "Building MMEX" and "Creating portable
ZIP" markers and the final `clcache -s` statistics. A warm cache only helps
when the compiler inputs are unchanged, and the archive/cache transfer costs
must be included when assessing total wall time. The speed improvement and
Windows compatibility still need to be established by real CI runs.
