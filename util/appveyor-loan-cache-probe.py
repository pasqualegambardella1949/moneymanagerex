# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify that the existing clcache installation works with this MSVC.

Run two identical compilations of a disposable source file. The second must
restore the exact object bytes from cache and increment the cache hit counter.
This only verifies elementary compatibility; the actual project's hit rate
and correctness still need to be checked on the Windows CI job.
"""

import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def hits(tool):
    result = subprocess.run(
        [tool, "-s"], check=True, text=True, stdout=subprocess.PIPE, timeout=30
    )
    match = re.search(r"^\s*cache hits\s*:\s*([\d,]+)\s*$", result.stdout, re.M)
    if not match:
        raise RuntimeError("Cannot read clcache statistics")
    return int(match.group(1).replace(",", ""))


def probe(tool):
    # Keep both the source and object on the build drive and use the exact
    # same command line again after removing the first result.
    with tempfile.TemporaryDirectory(prefix="mmex-cache-probe-", dir=Path.cwd()) as temp:
        folder = Path(temp)
        source = folder / "probe.cpp"
        obj = folder / "probe.obj"
        source.write_text("int mmex_cache_probe() { return 42; }\n", encoding="ascii")
        command = [tool, "/nologo", "/c", "/O2", "/Fo" + str(obj), str(source)]
        subprocess.run(command, cwd=folder, check=True, timeout=120)
        original = hashlib.sha256(obj.read_bytes()).digest()
        obj.unlink()
        before = hits(tool)
        subprocess.run(command, cwd=folder, check=True, timeout=120)
        if hashlib.sha256(obj.read_bytes()).digest() != original or hits(tool) <= before:
            raise RuntimeError("Second compilation did not restore the cached object")
        print("PASS: compiler cache restored the identical probe object")


def main():
    try:
        tool = shutil.which("clcache")
        if not tool:
            raise RuntimeError("clcache executable not found")
        probe(tool)
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
        print(f"Cache probe failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
