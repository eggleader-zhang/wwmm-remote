"""Build, deploy and verify one native WWMM Remote release archive."""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

from release_qt import VERSION as QT_VERSION, install_license_files, install_sdk
from build_windows_vdd import CAT, DLL, INF

ROOT = Path(__file__).resolve().parents[1]
APP = "WWMM Remote"
TARGETS = ("macos-arm64", "windows-x64")


def require_file(path):
    if not path.is_file():
        raise FileNotFoundError(path)
    return path


def windows_machine(path):
    with require_file(path).open("rb") as binary:
        if binary.read(2) != b"MZ":
            raise ValueError(f"Missing DOS header in {path}")
        binary.seek(0x3c)
        binary.seek(struct.unpack("<I", binary.read(4))[0])
        if binary.read(4) != b"PE\0\0":
            raise ValueError(f"Missing PE header in {path}")
        return struct.unpack("<H", binary.read(2))[0]


def supports_windows_arch(path):
    return windows_machine(path) == 0x8664


def package_windows(stage, archive):
    required = [f"{APP}.exe", "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll", "Qt6Network.dll",
                "plugins/platforms/qwindows.dll", "wwmm-update.exe", "wwmm-network.exe", "vcruntime140.dll", "msvcp140.dll",
                "wwmm-vdd-setup.exe", "wwmm-session-host.exe", f"vdd/{DLL}", f"vdd/{INF}", f"vdd/{CAT}"]
    for name in required:
        require_file(stage / name)
    binaries = [stage / required[0], stage / "wwmm-update.exe", stage / "wwmm-network.exe", stage / "wwmm-vdd-setup.exe", stage / "wwmm-session-host.exe", *stage.rglob("*.dll")]
    for binary in binaries:
        if not supports_windows_arch(binary):
            raise ValueError(f"{binary.name} (PE 0x{windows_machine(binary):04x}) cannot run natively on x64")
    # 仅使用模板的 QtConcurrent 代码可全部内联，以实际导入的库为准。
    imports = subprocess.check_output(["dumpbin", "/nologo", "/dependents", *binaries],
                                      text=True, errors="replace")
    for name in set(re.findall(r"^\s*((?:Qt6|msvcp140|vcruntime140|concrt140)[\w-]*\.dll)\s*$", imports, re.IGNORECASE | re.MULTILINE)):
        require_file(stage / name)
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as output:
        for path in sorted(stage.rglob("*")):
            if path.is_file():
                output.write(path, Path(APP) / path.relative_to(stage))


def package_mac(stage, archive):
    app = stage / f"{APP}.app"
    contents = app / "Contents"
    exe = require_file(contents / "MacOS" / APP)
    actual = subprocess.check_output(["lipo", "-archs", exe], text=True).strip()
    if actual != "arm64":
        raise ValueError(f"Expected arm64 executable, found {actual}")
    require_file(contents / "Frameworks/QtWidgets.framework/QtWidgets")
    require_file(contents / "Resources/WWMM.icns")
    for program in ("wwmm-update", "wwmm-network"):
        helper = require_file(contents / "Helpers" / program)
        subprocess.run(["lipo", helper, "-verify_arch", "arm64"], check=True)
        subprocess.run(["codesign", "--force", "--sign", "-", "--timestamp=none", helper], check=True)
    require_file(contents / "PlugIns/platforms/libqcocoa.dylib")
    for framework in (contents / "Frameworks").glob("*.framework"):
        subprocess.run(["lipo", framework / framework.stem, "-verify_arch", "arm64"], check=True)
    for plugin in (contents / "PlugIns").rglob("*.dylib"):
        subprocess.run(["lipo", plugin, "-verify_arch", "arm64"], check=True)
    # Resource notices are now complete. Seal the bundle after macdeployqt has signed the nested code.
    subprocess.run(["codesign", "--force", "--sign", "-", "--timestamp=none", app], check=True)
    subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)
    subprocess.run(["ditto", "-c", "-k", "--keepParent", app, archive], check=True)


def main():
    for stream in (sys.stdout, sys.stderr):
        if stream is not None and hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=TARGETS)
    parser.add_argument("--qt", type=Path, help="Use an installed Qt 6.12.1 base SDK")
    parser.add_argument("--ci", action="store_true", help="运行完整测试并验证临时安装目录，不生成发行包")
    args = parser.parse_args()
    windows = args.target == "windows-x64"
    if (os.name == "nt") != windows:
        parser.error("Run the packager on the target operating system")
    build = ROOT / f"build-release-{args.target}"
    build.mkdir(exist_ok=True)
    qt = args.qt.resolve() if args.qt else install_sdk(args.target, Path(os.getenv("RUNNER_TEMP", build)))
    require_file(qt / "lib/cmake/Qt6/Qt6Config.cmake")
    os.environ["PATH"] = str(qt / "bin") + os.pathsep + os.environ["PATH"]
    configure = ["cmake", "-S", ROOT, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 "-DBUILD_TESTING=ON", f"-DCMAKE_PREFIX_PATH={qt}"]
    if "GITHUB_RUN_NUMBER" in os.environ:
        configure.append(f"-DWWMM_BUILD_NUMBER={int(os.environ['GITHUB_RUN_NUMBER'])}")
    if windows:
        configure.extend(["-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl", "-DCMAKE_INSTALL_BINDIR=.",
                          f"-DQT_HOST_PATH={qt}"])
    else:
        configure.append("-DCMAKE_OSX_ARCHITECTURES=arm64")
    subprocess.run(configure, check=True)
    targets = ["wwmm_remote", "wwmm_desktop_tests", "wwmm_internet_tests"]
    if args.ci:
        targets.extend(["wwmm_tests", "wwmm_pair_tests"])
    if windows:
        targets.extend(["wwmm_vdd_setup", "wwmm_session_host"])
    subprocess.run(["cmake", "--build", build, "--target", *targets, "--parallel",
                    str(min(os.cpu_count() or 2, 8))], check=True)
    selection = [] if args.ci else ["-R", "^wwmm_(ci_smoke|internet)$"]
    for log in build.glob("wwmm_*.qt-test.txt"):
        log.unlink()
    try:
        subprocess.run(["ctest", "--test-dir", build, *selection,
                        "--no-tests=error", "--output-on-failure"], check=True)
    finally:
        # Qt 的 Windows GUI 进程可能没有控制台。保留精确断言及源位置，不依赖调试器输出。
        for log in sorted(build.glob("wwmm_*.qt-test.txt")):
            lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
            for i, line in enumerate(lines):
                if line.startswith(("FAIL!", "QFATAL", "XPASS")):
                    print("\n".join(lines[i:i + 5]), flush=True)
                elif line.startswith(("Totals:", "SKIP ")):
                    print(f"{log.stem} {line}", flush=True)
    if args.ci:
        with tempfile.TemporaryDirectory(dir=build) as temp:
            stage = Path(temp) / "stage"
            subprocess.run(["cmake", "--install", build, "--prefix", stage], check=True)
            if windows:
                for binary in (stage / f"{APP}.exe", stage / "wwmm-network.exe"):
                    if not supports_windows_arch(binary):
                        raise ValueError(binary)
            else:
                contents = stage / f"{APP}.app/Contents"
                for binary in (contents / "MacOS" / APP, contents / "Helpers/wwmm-network"):
                    subprocess.run(["lipo", require_file(binary), "-verify_arch", "arm64"], check=True)
            if list(stage.rglob("wwmm-network-test*")):
                raise ValueError("测试程序不得进入安装目录")
        return
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    version = re.search(r"^CMAKE_PROJECT_VERSION:STATIC=([\d.]+)$", cache, re.MULTILINE).group(1)
    output = ROOT / "dist" / version
    output.mkdir(parents=True, exist_ok=True)
    archive = output / f"WWMM-Remote-{version}-{args.target}.zip"
    with tempfile.TemporaryDirectory(dir=build) as temp:
        stage = Path(temp) / "stage"
        subprocess.run(["cmake", "--install", build, "--prefix", stage], check=True)
        notices = (stage if windows else stage / f"{APP}.app/Contents/Resources") / "third-party"
        for name in ["BoringSSL-LICENSE", "WebRTC-LICENSE", "WebRTC-PATENTS", "Abseil-LICENSE",
                     "libSRTP-LICENSE", "Opus-LICENSE", f"qtbase-{QT_VERSION}.spdx"]:
            require_file(notices / name)
        install_license_files(notices)
        helper = (stage / "wwmm-update.exe" if windows else stage / f"{APP}.app/Contents/Helpers/wwmm-update")
        helper.parent.mkdir(exist_ok=True)
        goenv = dict(os.environ, CGO_ENABLED="0", GOOS="windows" if windows else "darwin",
                     GOARCH="amd64" if windows else "arm64")
        linker_flags = "-s -w -H=windowsgui" if windows else "-s -w"
        subprocess.run(["go", "build", "-mod=readonly", "-trimpath", "-ldflags=" + linker_flags,
                        "-o", helper, "."], cwd=ROOT / "installer/update", env=goenv, check=True)
        from release_installers import helper_notices
        helper_notices(notices, goenv)
        helper_notices(notices, goenv, "network", "./cmd/wwmm-network", "network-helper")
        if windows:
            subprocess.run([sys.executable, ROOT / "scripts/build_windows_vdd.py",
                            "--output-dir", stage / "vdd", "--version", version], check=True)
            redist = Path(os.environ["VCToolsRedistDir"]) / "x64"
            crt = next(redist.glob("Microsoft.VC*.CRT"))
            for dll in crt.glob("*.dll"):
                shutil.copy2(dll, stage / dll.name)
            for setup in stage.glob("vc_redist.*.exe"):
                setup.unlink()
            (stage / "wwmm-install.id").write_bytes(b"dev.wwmm.remote\n")
        packed = Path(temp) / archive.name
        if windows:
            package_windows(stage, packed)
        else:
            package_mac(stage, packed)
        with zipfile.ZipFile(packed) as result:
            if result.testzip() is not None:
                raise ValueError(f"Archive verification failed: {archive.name}")
        packed.replace(archive)
    print(f"{archive.name}: {archive.stat().st_size} bytes", flush=True)


if __name__ == "__main__":
    main()
