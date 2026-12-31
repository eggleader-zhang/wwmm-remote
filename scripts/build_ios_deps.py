#!/usr/bin/env python3
"""构建 iOS 双切片 XCFramework（ios-arm64 + ios-arm64-simulator）：
1. WwmmCore.xcframework（mobile_core + BoringSSL + libsrtp2 + libopus）
2. WwmmNetwork.xcframework（Go network/cmd/wwmm-network-ios 进程内 c-archive）

可选 --verify 会检查 Info.plist、lipo 架构、vtool 平台标记，并用 swiftc 分别对
iphoneos 与 iphonesimulator SDK 做 import + 链接冒烟测试。
"""

import argparse
import base64
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_XCODE_DEV = Path("/Applications/Xcode.app/Contents/Developer")


def detect_developer_dir() -> str:
    """自动选择包含 iOS SDK 的 Xcode DEVELOPER_DIR。"""
    env_dir = os.environ.get("DEVELOPER_DIR", "").strip()
    if env_dir and (Path(env_dir) / "Platforms/iPhoneOS.platform").is_dir():
        return env_dir
    try:
        current = subprocess.check_output(["xcode-select", "-p"], text=True).strip()
        if current and (Path(current) / "Platforms/iPhoneOS.platform").is_dir():
            return current
    except (subprocess.SubprocessError, FileNotFoundError):
        pass
    if DEFAULT_XCODE_DEV.is_dir():
        return str(DEFAULT_XCODE_DEV)
    raise RuntimeError("未找到包含 iOS SDK 的 Xcode DEVELOPER_DIR，请安装 Xcode 或设置 DEVELOPER_DIR。")


def run(cmd, cwd=ROOT, env=None, capture=False):
    merged_env = {**os.environ, **(env or {})}
    cwd_path = Path(cwd)
    try:
        rel = cwd_path.relative_to(ROOT)
        label = "." if str(rel) == "." else str(rel)
    except ValueError:
        label = str(cwd_path)
    print(f"[运行] ({label}) {' '.join(map(str, cmd))}", flush=True)
    return subprocess.run(
        [str(c) for c in cmd],
        cwd=str(cwd),
        env=merged_env,
        check=True,
        text=True,
        capture_output=capture,
    )


def xcrun_output(dev_dir: str, *args) -> str:
    return subprocess.check_output(
        ["xcrun", *args],
        env={**os.environ, "DEVELOPER_DIR": dev_dir},
        text=True,
    ).strip()


def build_go_ldflags() -> str:
    """按与 cmake/Internet.cmake 和 android/app/build.gradle.kts 一致的规则构造 Go ldflags。"""
    endpoint = os.environ.get("WWMM_CLOUD_ENDPOINT", "").strip()
    ca_b64_input = os.environ.get("WWMM_CLOUD_CA_B64", "").strip()
    ca_file = os.environ.get("WWMM_CLOUD_CA_FILE", "").strip()
    ca_b64 = ""
    if ca_b64_input:
        ca_b64 = re.sub(r"[ \t\r\n]+", "", ca_b64_input)
    elif ca_file:
        path = Path(ca_file).expanduser()
        if not path.is_absolute():
            path = ROOT / path
        if not path.is_file():
            raise FileNotFoundError(f"WWMM_CLOUD_CA_FILE 指定的证书文件不存在：{path}")
        ca_b64 = base64.b64encode(path.read_bytes()).decode("ascii")

    if endpoint:
        if re.search(r"[\s\"'\\]", endpoint):
            raise ValueError("WWMM_CLOUD_ENDPOINT 包含非法空白、引号或反斜杠字符，已拒绝注入 Go -ldflags。")
        parsed = urlsplit(endpoint)
        if parsed.scheme.lower() not in ("http", "https") or not parsed.netloc:
            raise ValueError("WWMM_CLOUD_ENDPOINT 必须是合法的 http/https 地址。")
    if ca_b64:
        try:
            decoded = base64.b64decode(ca_b64, validate=True)
        except Exception as exc:
            raise ValueError(f"WWMM_CLOUD_CA_B64 不是合法的 Base64 内容：{exc}") from exc
        if len(decoded) == 0 or len(decoded) > 512 * 1024:
            raise ValueError("WWMM_CLOUD_CA_B64 解码后大小异常（应为 1B~512KB）。")

    flags = ["-s", "-w"]
    pkg = "github.com/eggleader-zhang/wwmm-remote/network/internal/agent"
    if endpoint:
        flags.append(f"-X {pkg}.builtInEndpoint={endpoint}")
    if ca_b64:
        flags.append(f"-X {pkg}.builtInCAB64={ca_b64}")
    return " ".join(flags)


def find_static_lib(build_dir: Path, name: str) -> Path:
    """在 CMake 构建目录中递归定位指定静态库（如 libssl.a）。"""
    matches = sorted(build_dir.rglob(name))
    if not matches:
        raise RuntimeError(f"在 {build_dir} 中未找到静态库 {name}")
    return matches[0]


def write_module_headers(headers_dir: Path, header_src: Path, module_name: str, extra_links=()):
    """把头文件与 module.modulemap 放入 Headers/<ModuleName>/ 子目录，
    避免多个静态库 XCFramework 在 Xcode ProcessXCFramework 时发生 module.modulemap 冲突。
    """
    if headers_dir.exists():
        shutil.rmtree(headers_dir)
    sub_dir = headers_dir / module_name
    sub_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(header_src, sub_dir / header_src.name)
    links = "".join(f'    link "{lib}"\n' for lib in extra_links)
    modulemap = (
        f"module {module_name} {{\n"
        f'    header "{header_src.name}"\n'
        f"{links}"
        f"    export *\n"
        f"}}\n"
    )
    (sub_dir / "module.modulemap").write_text(modulemap, encoding="utf-8")


def build_core_slice(dev_dir: str, build_root: Path, sdk_name: str, min_ios: str, out_lib: Path):
    """使用 CMake 为单个 iOS SDK（iphoneos/iphonesimulator）编译 mobile_core 并合并静态库。"""
    slice_dir = build_root / f"mobile-core-{sdk_name}"
    sdk_path = xcrun_output(dev_dir, "--sdk", sdk_name, "--show-sdk-path")
    cmake_env = {"DEVELOPER_DIR": dev_dir}
    cmake_cmd = [
        "cmake",
        "-S", ROOT / "mobile_core",
        "-B", slice_dir,
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_SYSTEM_NAME=iOS",
        f"-DCMAKE_OSX_SYSROOT={sdk_path}",
        "-DCMAKE_OSX_ARCHITECTURES=arm64",
        "-DCMAKE_SYSTEM_PROCESSOR=arm64",
        f"-DCMAKE_OSX_DEPLOYMENT_TARGET={min_ios}",
        "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
        "-DWWMM_MOBILE_CORE_BUILD_TESTS=OFF",
    ]
    run(cmake_cmd, env=cmake_env)
    run(["cmake", "--build", slice_dir, "--parallel", "--target", "wwmm_mobile_core"], env=cmake_env)

    libs = [
        find_static_lib(slice_dir, "libwwmm_mobile_core.a"),
        find_static_lib(slice_dir, "libssl.a"),
        find_static_lib(slice_dir, "libcrypto.a"),
        find_static_lib(slice_dir, "libsrtp2.a"),
        find_static_lib(slice_dir, "libopus.a"),
    ]
    out_lib.parent.mkdir(parents=True, exist_ok=True)
    run(["xcrun", "libtool", "-static", "-o", out_lib, *libs], env=cmake_env)


def build_core_xcframework(dev_dir: str, build_root: Path, output_dir: Path, min_ios: str):
    print("\n=== 构建 WwmmCore.xcframework ===", flush=True)
    device_lib = build_root / "WwmmCore-iphoneos" / "libWwmmCore.a"
    sim_lib = build_root / "WwmmCore-iphonesimulator" / "libWwmmCore.a"
    build_core_slice(dev_dir, build_root, "iphoneos", min_ios, device_lib)
    build_core_slice(dev_dir, build_root, "iphonesimulator", min_ios, sim_lib)

    header_src = ROOT / "mobile_core" / "include" / "wwmm_mobile_core.h"
    device_headers = build_root / "WwmmCore-iphoneos" / "Headers"
    sim_headers = build_root / "WwmmCore-iphonesimulator" / "Headers"
    write_module_headers(device_headers, header_src, "WwmmCore", extra_links=("c++",))
    write_module_headers(sim_headers, header_src, "WwmmCore", extra_links=("c++",))

    xcfw = output_dir / "WwmmCore.xcframework"
    output_dir.mkdir(parents=True, exist_ok=True)
    tmp_xcfw = output_dir / f".WwmmCore.xcframework.tmp-{os.getpid()}"
    if tmp_xcfw.exists():
        shutil.rmtree(tmp_xcfw)
    try:
        run(
            [
                "xcodebuild", "-create-xcframework",
                "-library", device_lib, "-headers", device_headers,
                "-library", sim_lib, "-headers", sim_headers,
                "-output", tmp_xcfw,
            ],
            env={"DEVELOPER_DIR": dev_dir},
        )
        if xcfw.exists():
            backup = output_dir / f".{xcfw.name}.bak-{os.getpid()}"
            if backup.exists():
                shutil.rmtree(backup)
            os.rename(xcfw, backup)
            try:
                os.rename(tmp_xcfw, xcfw)
            except OSError:
                os.rename(backup, xcfw)
                raise
            shutil.rmtree(backup, ignore_errors=True)
        else:
            os.rename(tmp_xcfw, xcfw)
    finally:
        if tmp_xcfw.exists():
            shutil.rmtree(tmp_xcfw)


def ensure_simulator_platform_tag(dev_dir: str, archive_path: Path, min_ios: str, sdk_version: str):
    """检查 Go c-archive 模拟器切片内的 Mach-O 对象；若被标为 IOS 则用 vtool 修正为 IOSSIMULATOR。"""
    env = {"DEVELOPER_DIR": dev_dir}
    members = subprocess.check_output(["xcrun", "ar", "t", str(archive_path)], env=env, text=True).splitlines()
    if any("/" in m or "\\" in m or ".." in m or m.startswith("-") for m in members):
        raise RuntimeError(f"{archive_path} 包含非法路径或前缀的归档成员，拒绝不安全解包。")
    obj_members = [m for m in members if m.endswith(".o")]
    if len(obj_members) != len(set(obj_members)):
        raise RuntimeError(f"{archive_path} 包含重名 .o 成员，拒绝不安全解包覆盖。")
    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        run(["xcrun", "ar", "x", archive_path], cwd=tmp_dir, env=env)
        objs = sorted(p for p in tmp_dir.iterdir() if p.suffix == ".o")
        if not objs:
            raise RuntimeError(f"{archive_path} 中未解出任何 .o 目标文件")
        modified = 0
        for obj in objs:
            info = subprocess.check_output(
                ["xcrun", "vtool", "-show-build", str(obj)],
                env=env,
                text=True,
                stderr=subprocess.STDOUT,
            )
            if "platform IOSSIMULATOR" in info:
                continue
            if "platform IOS" in info:
                run(
                    [
                        "xcrun", "vtool",
                        "-set-build-version", "iossim", min_ios, sdk_version,
                        "-replace", "-output", obj, obj,
                    ],
                    env=env,
                )
                modified += 1
        if modified > 0:
            print(f"[修正] 已将 {archive_path.name} 中 {modified} 个对象文件的平台标记改为 IOSSIMULATOR", flush=True)
            repacked = archive_path.parent / f".{archive_path.name}.tmp-{os.getpid()}"
            try:
                run(["xcrun", "libtool", "-static", "-o", repacked, *objs], env=env)
                os.replace(repacked, archive_path)
            finally:
                if repacked.exists():
                    repacked.unlink()

    # 二次校验确保所有对象均标记为 IOSSIMULATOR。
    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        run(["xcrun", "ar", "x", archive_path], cwd=tmp_dir, env=env)
        for obj in sorted(p for p in tmp_dir.iterdir() if p.suffix == ".o"):
            info = subprocess.check_output(
                ["xcrun", "vtool", "-show-build", str(obj)],
                env=env,
                text=True,
                stderr=subprocess.STDOUT,
            )
            if "platform IOSSIMULATOR" not in info:
                raise RuntimeError(f"对象文件 {obj.name} 平台标记不是 IOSSIMULATOR：\n{info}")


def build_network_slice(dev_dir: str, sdk_name: str, min_ios: str, ldflags: str, out_lib: Path):
    """使用 Go c-archive 构建单个 iOS 切片。"""
    sdk_path = xcrun_output(dev_dir, "--sdk", sdk_name, "--show-sdk-path")
    sdk_version = xcrun_output(dev_dir, "--sdk", sdk_name, "--show-sdk-version")
    clang = xcrun_output(dev_dir, "--sdk", sdk_name, "--find", "clang")
    if sdk_name == "iphoneos":
        cc = f"{clang} -isysroot {sdk_path} -arch arm64 -miphoneos-version-min={min_ios}"
    else:
        cc = f"{clang} -isysroot {sdk_path} -target arm64-apple-ios{min_ios}-simulator"

    out_lib.parent.mkdir(parents=True, exist_ok=True)
    env = {
        "DEVELOPER_DIR": dev_dir,
        "GOOS": "ios",
        "GOARCH": "arm64",
        "CGO_ENABLED": "1",
        "CC": cc,
        "CGO_CFLAGS": "-O2",
        "CGO_LDFLAGS": "-O2",
    }
    run(
        [
            "go", "build",
            "-mod=readonly",
            "-trimpath",
            "-buildmode=c-archive",
            f"-ldflags={ldflags}",
            "-o", out_lib,
            "./cmd/wwmm-network-ios",
        ],
        cwd=ROOT / "network",
        env=env,
    )
    # 丢弃 Go 生成的带宏头文件，统一对外暴露干净的 wwmm_network_bridge.h。
    generated_header = out_lib.with_suffix(".h")
    if generated_header.exists():
        generated_header.unlink()

    if sdk_name == "iphonesimulator":
        ensure_simulator_platform_tag(dev_dir, out_lib, min_ios, sdk_version)


def build_network_xcframework(dev_dir: str, build_root: Path, output_dir: Path, min_ios: str):
    print("\n=== 构建 WwmmNetwork.xcframework ===", flush=True)
    ldflags = build_go_ldflags()
    device_lib = build_root / "WwmmNetwork-iphoneos" / "libWwmmNetwork.a"
    sim_lib = build_root / "WwmmNetwork-iphonesimulator" / "libWwmmNetwork.a"
    build_network_slice(dev_dir, "iphoneos", min_ios, ldflags, device_lib)
    build_network_slice(dev_dir, "iphonesimulator", min_ios, ldflags, sim_lib)

    header_src = ROOT / "network" / "cmd" / "wwmm-network-ios" / "wwmm_network_bridge.h"
    device_headers = build_root / "WwmmNetwork-iphoneos" / "Headers"
    sim_headers = build_root / "WwmmNetwork-iphonesimulator" / "Headers"
    write_module_headers(device_headers, header_src, "WwmmNetwork")
    write_module_headers(sim_headers, header_src, "WwmmNetwork")

    xcfw = output_dir / "WwmmNetwork.xcframework"
    output_dir.mkdir(parents=True, exist_ok=True)
    tmp_xcfw = output_dir / f".WwmmNetwork.xcframework.tmp-{os.getpid()}"
    if tmp_xcfw.exists():
        shutil.rmtree(tmp_xcfw)
    try:
        run(
            [
                "xcodebuild", "-create-xcframework",
                "-library", device_lib, "-headers", device_headers,
                "-library", sim_lib, "-headers", sim_headers,
                "-output", tmp_xcfw,
            ],
            env={"DEVELOPER_DIR": dev_dir},
        )
        if xcfw.exists():
            backup = output_dir / f".{xcfw.name}.bak-{os.getpid()}"
            if backup.exists():
                shutil.rmtree(backup)
            os.rename(xcfw, backup)
            try:
                os.rename(tmp_xcfw, xcfw)
            except OSError:
                os.rename(backup, xcfw)
                raise
            shutil.rmtree(backup, ignore_errors=True)
        else:
            os.rename(tmp_xcfw, xcfw)
    finally:
        if tmp_xcfw.exists():
            shutil.rmtree(tmp_xcfw)


def verify_xcframeworks(dev_dir: str, output_dir: Path, min_ios: str):
    print("\n=== 验证 iOS XCFramework 切片与 Swift 链接 ===", flush=True)
    env = {"DEVELOPER_DIR": dev_dir}
    expected_ids = {"ios-arm64", "ios-arm64-simulator"}
    for name in ("WwmmCore", "WwmmNetwork"):
        xcfw = output_dir / f"{name}.xcframework"
        info_path = xcfw / "Info.plist"
        if not info_path.is_file():
            raise RuntimeError(f"缺少 {info_path}")
        with info_path.open("rb") as fp:
            plist = plistlib.load(fp)
        ids = {item["LibraryIdentifier"] for item in plist.get("AvailableLibraries", [])}
        if not expected_ids.issubset(ids):
            raise RuntimeError(f"{xcfw.name} 切片不完整：{ids}")
        for lib_id in sorted(expected_ids):
            lib_file = xcfw / lib_id / f"lib{name}.a"
            lipo_out = subprocess.check_output(
                ["xcrun", "lipo", "-info", str(lib_file)], env=env, text=True
            ).strip()
            print(f"[lipo] {name}/{lib_id}: {lipo_out}", flush=True)
            if "arm64" not in lipo_out:
                raise RuntimeError(f"{lib_file} 不包含 arm64 架构：{lipo_out}")

    # 用 swiftc 分别针对真机与模拟器 SDK 做 import + 完整链接冒烟验证。
    smoke_swift = """
import Foundation
import WwmmCore
import WwmmNetwork

public func wwmmSmokeEntry() -> Int64 {
    var seed = [UInt8](repeating: 0, count: 32)
    let ok = wwmm_ed25519_generate_seed(&seed)
    guard ok else { return -1 }
    let handle = wwmm_net_create(nil, nil, nil)
    wwmm_net_destroy(handle)
    return handle
}

@main
struct SmokeMain {
    static func main() {
        _ = wwmmSmokeEntry()
    }
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        swift_file = tmp_dir / "smoke.swift"
        swift_file.write_text(smoke_swift, encoding="utf-8")
        for sdk_name, target, slice_id in (
            ("iphonesimulator", f"arm64-apple-ios{min_ios}-simulator", "ios-arm64-simulator"),
            ("iphoneos", f"arm64-apple-ios{min_ios}", "ios-arm64"),
        ):
            sdk_path = xcrun_output(dev_dir, "--sdk", sdk_name, "--show-sdk-path")
            out_bin = tmp_dir / f"smoke-{sdk_name}"
            core_slice = output_dir / "WwmmCore.xcframework" / slice_id
            net_slice = output_dir / "WwmmNetwork.xcframework" / slice_id
            cmd = [
                "xcrun", "--sdk", sdk_name, "swiftc",
                "-parse-as-library",
                "-target", target,
                "-sdk", sdk_path,
                "-I", core_slice / "Headers" / "WwmmCore",
                "-I", net_slice / "Headers" / "WwmmNetwork",
                "-L", core_slice,
                "-L", net_slice,
                "-lWwmmCore",
                "-lWwmmNetwork",
                "-lc++",
                "-lresolv",
                "-framework", "Security",
                "-framework", "CoreFoundation",
                "-framework", "SystemConfiguration",
                "-o", out_bin,
                swift_file,
            ]
            run(cmd, env=env)
            print(f"[冒烟通过] swiftc {sdk_name} ({target}) 成功导入并链接 WwmmCore + WwmmNetwork", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--only", choices=("core", "network", "all"), default="all")
    parser.add_argument("--min-ios", default="26.0")
    parser.add_argument("--output-dir", default="ios/Frameworks")
    parser.add_argument("--build-dir", default="build-ios")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()

    dev_dir = detect_developer_dir()
    print(f"使用 DEVELOPER_DIR: {dev_dir}", flush=True)

    output_dir = Path(args.output_dir)
    if not output_dir.is_absolute():
        output_dir = ROOT / output_dir
    build_root = Path(args.build_dir)
    if not build_root.is_absolute():
        build_root = ROOT / build_root

    if args.only in ("core", "all"):
        build_core_xcframework(dev_dir, build_root, output_dir, args.min_ios)
    if args.only in ("network", "all"):
        build_network_xcframework(dev_dir, build_root, output_dir, args.min_ios)
    if args.verify:
        verify_xcframeworks(dev_dir, output_dir, args.min_ios)

    print("\n构建完成。", flush=True)


if __name__ == "__main__":
    main()
