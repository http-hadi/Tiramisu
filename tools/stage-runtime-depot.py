#!/usr/bin/env python3
"""Prepare a local Tiramisu runtime depot from Microsoft's published archive."""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
from urllib.request import urlopen


ARCHIVE_URL = (
    "https://download.microsoft.com/download/8/4/A/"
    "84A35BF1-DAFE-4AE8-82AF-AD2AE20B6B14/directx_Jun2010_redist.exe"
)
ARCHIVE_SIZE = 100275120
ARCHIVE_HASH = "053f76dcbb28802e23341b6a787e3b0791c0fa5c8d4d011b1044172dbf89c73b"
CATALOG = Path(__file__).resolve().parents[1] / "src/trt/runtime_depot_modules.inc"
MACHINES = {"x86": (0x14C, 0x10B), "x64": (0x8664, 0x20B)}


def verify_dll(path, arch, digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Unexpected checksum for {arch}/{path.name}")
    pe, = struct.unpack_from("<I", data, 0x3C)
    machine, = struct.unpack_from("<H", data, pe + 4)
    characteristics, magic = struct.unpack_from("<HH", data, pe + 22)
    if (data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0" or
            not characteristics & 0x2000 or (machine, magic) != MACHINES[arch]):
        raise ValueError(f"Invalid PE DLL or architecture for {arch}/{path.name}")


def stage(archive, work, output):
    if archive.stat().st_size != ARCHIVE_SIZE:
        raise ValueError("Unexpected Microsoft DirectX archive size")
    with archive.open("rb") as source:
        if hashlib.file_digest(source, "sha256").hexdigest() != ARCHIVE_HASH:
            raise ValueError("Unexpected Microsoft DirectX archive checksum")
    pattern = (r'TRT_DEPOT_MODULE\("([a-z0-9_]+)", "([a-zA-Z0-9_]+)",\s*'
               r'"([0-9a-f]{64})",\s*"([0-9a-f]{64})"\)')
    entries = re.findall(pattern, CATALOG.read_text(encoding="ascii"))
    if not entries:
        raise ValueError("Runtime module catalog is empty")
    for name, cabinet, x86_digest, x64_digest in entries:
        for arch, digest in (("x86", x86_digest), ("x64", x64_digest)):
            cab = f"{cabinet}_{arch}.cab".lower()
            dll = f"{name}.dll"
            dest = output / arch
            dest.mkdir(exist_ok=True)
            subprocess.run(["cabextract", "-q", "-L", "-F", cab, "-d", work, archive],
                           check=True)
            subprocess.run(["cabextract", "-q", "-L", "-F", dll, "-d", dest, work / cab],
                           check=True)
            verify_dll(dest / dll, arch, digest)
    return len(entries) * len(MACHINES)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory named runtime-depot on Xbox")
    parser.add_argument("--archive", type=Path, help="already downloaded Microsoft archive")
    args = parser.parse_args()
    target = args.output.resolve()
    if target.exists():
        parser.error(f"output already exists: {target}")
    if not shutil.which("cabextract"):
        parser.error("cabextract must be installed")
    target.parent.mkdir(parents=True, exist_ok=True)
    try:
        with tempfile.TemporaryDirectory(prefix=".tiramisu-runtime-", dir=target.parent) as temp:
            work = Path(temp)
            archive = args.archive.resolve() if args.archive else work / "directx-redist.exe"
            if not args.archive:
                with urlopen(ARCHIVE_URL, timeout=30) as response, archive.open("xb") as dest:
                    remaining = ARCHIVE_SIZE + 1
                    while remaining and (chunk := response.read(min(remaining, 1024 * 1024))):
                        dest.write(chunk)
                        remaining -= len(chunk)
            output = work / "runtime-depot"
            output.mkdir()
            count = stage(archive, work, output)
            output.rename(target)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Runtime depot preparation failed: {error}\n")
    print(f"Staged {count} verified DLLs in {target}")


if __name__ == "__main__":
    main()
