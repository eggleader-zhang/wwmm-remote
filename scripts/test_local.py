"""在本机检查桌面端、网络进程、更新器和 Android，任一步失败即停止。"""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def run(directory, *args, **env):
    print(f"\n[{directory}] {' '.join(args)}", flush=True)
    subprocess.run(args, cwd=ROOT / directory, env={**os.environ, **env}, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", default="build-windows" if os.name == "nt" else "build",
                        help="按 README 预先配置好的 CMake 构建目录")
    build = parser.parse_args().build_dir
    run(".", "cmake", "--build", build)
    run(".", "ctest", "--test-dir", build, "--output-on-failure", "--no-tests=error")

    run("network", "go", "mod", "verify")
    run("network", "go", "vet", "./...")
    # 全量测试已覆盖当前系统的原生 UDP 接口与直连用例。
    run("network", "go", "test", "-race", "-timeout", "3m", "./...")
    with tempfile.TemporaryDirectory() as tmp:
        run("network", "go", "build", "-mod=readonly", "-trimpath",
            "-o", str(Path(tmp) / "wwmm-network"), "./cmd/wwmm-network", CGO_ENABLED="0")
        # 即使在 Mac 上也编译 Windows 专用入口，避免遗漏平台条件编译错误。
        run("installer/update", "go", "build", "-mod=readonly", "-trimpath", "-o", tmp,
            ".", "./cmd/portable", GOOS="windows", GOARCH="amd64", CGO_ENABLED="0")
    run("installer/update", "go", "test", "-mod=readonly", "./...")
    run(".", sys.executable, "tests/release_portable_test.py")

    gradle = ["cmd.exe", "/c", "gradlew.bat"] if os.name == "nt" else ["sh", "gradlew"]
    run("android", *gradle, ":app:assembleDebug", ":app:testDebugUnitTest", "--no-daemon")


if __name__ == "__main__":
    main()
