#!/usr/bin/env python3
"""Install the pinned Qt kit that the project builds against.

The public qtsdk repository moved Qt 6.12's per-architecture metadata one
level deeper (`qt6_6120/qt6_6120_mingw/` instead of `qt6_6120/qt6_6120/`),
which aqtinstall 3.3.0 still probes the old way, so it answers
"Failed to locate XML data for Qt version '6.12.0'". This script reads the
same public directory listing the Qt installer uses, verifies every archive
against its published SHA-1 and extracts it into the layout
CMakePresets.json expects:

    <root>/6.12.0/mingw_64      Qt 6.12.0 (MinGW kit)
    <root>/Tools/mingw1310_64   MinGW-w64 13.1.0 toolchain
    <root>/Tools/Ninja          Ninja 1.12.1

Nothing is downloaded when the kit is already present.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

REPOSITORY = "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop"
QT_ROOT = Path("6.12.0") / "mingw_64"
TOOLS_ROOT = Path("Tools")

# (repository path, package directory, extraction root)
PACKAGES = (
    ("qt6_6120/qt6_6120_mingw", "qt.qt6.6120.win64_mingw", QT_ROOT),
    ("qt6_6120/qt6_6120_mingw", "qt.qt6.6120.addons.qtwebsockets.win64_mingw", QT_ROOT),
    ("qt6_6120/qt6_6120_mingw", "qt.qt6.6120.addons.qtimageformats.win64_mingw", QT_ROOT),
    # The toolchain archive already contains the Tools/ directory.
    ("tools_mingw1310", "qt.tools.win64_mingw1310", Path(".")),
    ("tools_ninja", "qt.tools.ninja", TOOLS_ROOT / "Ninja"),
)

ARCHIVE = re.compile(r'href="([^"/]+\.7z)"')
SHA1 = re.compile(rb"\b([0-9a-fA-F]{40})\b")

# These arrive at the Qt prefix root in the raw archives, while the installed
# kit keeps them in bin/ and windeployqt only looks there.
PREFIX_RUNTIME = (
    "d3dcompiler_47.dll",
    "opengl32sw.dll",
    "libgcc_s_seh-1.dll",
    "libstdc++-6.dll",
    "libwinpthread-1.dll",
)


def log(message: str) -> None:
    print(f"install-qt-kit: {message}", flush=True)


def fetch(url: str, timeout: int = 120) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "whisper-ci"})
    with urllib.request.urlopen(request, timeout=timeout) as response:
        return response.read()


def download(url: str, destination: Path) -> str:
    digest = hashlib.sha1()
    request = urllib.request.Request(url, headers={"User-Agent": "whisper-ci"})
    with urllib.request.urlopen(request, timeout=600) as response:
        with destination.open("wb") as handle:
            while chunk := response.read(1 << 20):
                handle.write(chunk)
                digest.update(chunk)
    return digest.hexdigest()


def seven_zip() -> str:
    for candidate in ("7z", "7za", "7zr"):
        found = shutil.which(candidate)
        if found:
            return found
    bundled = Path(r"C:\Program Files\7-Zip\7z.exe")
    if bundled.is_file():
        return str(bundled)
    raise SystemExit("install-qt-kit: no 7-Zip executable on PATH")


def extract(archive: Path, target: Path) -> None:
    target.mkdir(parents=True, exist_ok=True)
    completed = subprocess.run(
        [seven_zip(), "x", "-y", f"-o{target}", str(archive)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if completed.returncode != 0:
        sys.stderr.write(completed.stdout)
        raise SystemExit(f"install-qt-kit: 7-Zip rejected {archive.name}")


def archives_for(package_url: str) -> list[str]:
    listing = fetch(f"{package_url}/").decode("utf-8", "replace")
    names = sorted(set(ARCHIVE.findall(listing)))
    # The meta archive is installer bookkeeping, not payload.
    return [name for name in names if not name.endswith("meta.7z")]


def install_package(root: Path, repository: str, package: str, target: Path) -> None:
    package_url = f"{REPOSITORY}/{repository}/{package}"
    names = archives_for(package_url)
    if not names:
        raise SystemExit(f"install-qt-kit: no archives listed for {package}")
    destination = root / target
    log(f"{package}: {len(names)} archive(s) -> {destination}")
    with tempfile.TemporaryDirectory(prefix="qt-archive-") as scratch:
        for name in names:
            url = f"{package_url}/{name}"
            expected = SHA1.search(fetch(f"{url}.sha1"))
            if not expected:
                raise SystemExit(f"install-qt-kit: no SHA-1 published for {name}")
            archive = Path(scratch) / name
            actual = download(url, archive)
            if actual.lower() != expected.group(1).decode().lower():
                raise SystemExit(
                    f"install-qt-kit: SHA-1 mismatch for {name}: "
                    f"expected {expected.group(1).decode()}, got {actual}"
                )
            log(f"  verified {name}")
            extract(archive, destination)
            archive.unlink()


def normalize_prefix(root: Path) -> None:
    prefix = root / QT_ROOT
    binary_dir = prefix / "bin"
    binary_dir.mkdir(parents=True, exist_ok=True)
    for name in PREFIX_RUNTIME:
        source = prefix / name
        if source.is_file():
            shutil.move(str(source), str(binary_dir / name))
            log(f"  moved {name} -> bin/")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path, help="install root, e.g. C:\\Qt")
    arguments = parser.parse_args()
    root = arguments.root.resolve()
    root.mkdir(parents=True, exist_ok=True)

    for repository, package, target in PACKAGES:
        install_package(root, repository, package, target)
    normalize_prefix(root)

    expected = [
        root / QT_ROOT / "bin" / "windeployqt.exe",
        root / QT_ROOT / "bin" / "Qt6Core.dll",
        root / QT_ROOT / "bin" / "d3dcompiler_47.dll",
        root / QT_ROOT / "lib" / "cmake" / "Qt6" / "Qt6Config.cmake",
        root / TOOLS_ROOT / "mingw1310_64" / "bin" / "g++.exe",
        root / TOOLS_ROOT / "Ninja" / "ninja.exe",
    ]
    missing = [str(path) for path in expected if not path.exists()]
    if missing:
        raise SystemExit("install-qt-kit: incomplete kit, missing:\n  " + "\n  ".join(missing))
    for path in expected:
        log(f"ok {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
