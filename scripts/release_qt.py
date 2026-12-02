"""Install the Qt base SDK used by the release runners."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess

VERSION = "6.12.1"
ROOT = "https://download.qt.io/online/qtsdkrepository"
MAC_KIT = "mac_x64/desktop/qt6_6121/qt6_6121/qt.qt6.6121.clang_64"
WIN_KIT = "windows_x86/desktop/qt6_6121/qt6_6121_msvc2022_64/qt.qt6.6121.win64_msvc2022_64"
WIN_BASE = "6.12.1-0-202611180427qtbase-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z"
WIN_ACTIVEQT = (f"{WIN_KIT.rsplit('/', 1)[0]}/qt.qt6.6121.addons.qtactiveqt.win64_msvc2022_64/"
                + WIN_BASE.replace("qtbase-", "qtactiveqt-"))
ACTIVEQT_SHA256 = "1bf232857965d6c868b007cfe07fcbaeebc65e629f7157cbe4ecaa2fd7218c3d"
MAC_BASE = "6.12.1-0-202611180803qtbase-MacOS-MacOS_26-Clang-MacOS-MacOS_26-X86_64-ARM64.7z"

SDK = {
    "macos": (f"{MAC_KIT}/{MAC_BASE}", "e62976c77ce878b1aa04eac204a5e77eafe08cba7aae7fbf545f00b7df12978c"),
    "windows-x64": (f"{WIN_KIT}/{WIN_BASE}",
                    "7e96dac9569f350c4e328be9f4a53ed18175ebfeec3e997cdd16832582ceb71e"),
}
LICENSES = {
    "LGPL-3.0-only.txt": "da7eabb7bafdf7d3ae5e9f223aa5bdc1eece45ac569dc21b3b037520b4464768",
    "GPL-3.0-only.txt": "8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903",
}


def download(url, output, expected):
    if not output.exists() or hashlib.sha256(output.read_bytes()).hexdigest() != expected:
        subprocess.run(["curl", "--fail", "--silent", "--show-error", "--location", "--retry", "3",
                        "--connect-timeout", "20", "--max-time", "360", "--output", output, url], check=True)
        if hashlib.sha256(output.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"SHA-256 mismatch for {output.name}")


def install_sdk(target, directory):
    key = "macos" if target == "macos-arm64" else target
    path, digest = SDK[key]
    directory.mkdir(parents=True, exist_ok=True)
    archive = directory / f"qt-{VERSION}-{key}.7z"
    download(f"{ROOT}/{path}", archive, digest)
    kit = directory / f"qt-{VERSION}-{key}"
    kit.mkdir(exist_ok=True)
    if os.name == "nt":
        seven_zip = shutil.which("7z") or str(Path(os.environ["ProgramFiles"]) / "7-Zip/7z.exe")
        subprocess.run([seven_zip, "x", "-y", "-bso0", "-bsp0", f"-o{kit}", archive], check=True)
        activeqt = directory / f"qt-activeqt-{VERSION}.7z"
        download(f"{ROOT}/{WIN_ACTIVEQT}", activeqt, ACTIVEQT_SHA256)
        subprocess.run([seven_zip, "x", "-y", "-bso0", "-bsp0", f"-o{kit}", activeqt], check=True)
    else:
        subprocess.run(["/usr/bin/tar", "-xf", archive, "-C", kit], check=True)
    # Extracted SDKs can carry paths from the Qt build machine. Keep host tools relocatable.
    (kit / "bin/qt.conf").write_text("[Paths]\nPrefix=..\n", encoding="utf-8")
    return kit


def install_license_files(notices):
    for name, digest in LICENSES.items():
        download(f"https://raw.githubusercontent.com/qt/qtbase/v{VERSION}/LICENSES/{name}",
                 notices / f"Qt-{name}", digest)
    if os.name == "nt":
        license_file = notices / "Qt-ActiveQt-BSD-3-Clause.txt"
        download(f"https://raw.githubusercontent.com/qt/qtactiveqt/v{VERSION}/LICENSES/BSD-3-Clause.txt",
                 license_file, "9f0490f18656c6f2435bd14f603ef0c96434d1825615363dce43abb42ed1dcce")
        notice = license_file.read_text(encoding="utf-8").replace(
            "Copyright (c) <year> <owner>.", "Copyright (C) The Qt Company Ltd. and other contributors.")
        license_file.write_text(notice, encoding="utf-8")
