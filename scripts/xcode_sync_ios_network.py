#!/usr/bin/env python3
"""Xcode 构建前同步 WwmmNetwork.xcframework 的指纹缓存脚本。

特性：
1. 直接解析 ios/LocalCloud.xcconfig 与环境变量中的 WWMM_CLOUD_* 配置，
   兼容普通 `https://...` 与 xcconfig 转义 `https:/$()/...`，防止 Xcode 把 `//` 当注释截断；
   支持剥离行尾 `//` 注释以及按 `CONFIGURATION` 匹配 `[config=...]` 条件。
2. 基于（min_ios、端点、CA 内容、同步/构建脚本、Go/SDK 版本、network/ Go 源码）计算 SHA-256 指纹：
   未变更且产物（含头文件与 module.modulemap）齐全时毫秒级跳过重编。
3. 使用 fcntl 文件锁防止并行构建竞态；绝不静默自动复制模板或向日志泄露真实地址/证书。
"""

import base64
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[1]
IOS_DIR = ROOT / "ios"
LOCAL_XCCONFIG = IOS_DIR / "LocalCloud.xcconfig"
NETWORK_DIR = ROOT / "network"
BUILD_DEPS_SCRIPT = ROOT / "scripts" / "build_ios_deps.py"
SYNC_SCRIPT = Path(__file__).resolve()
XCFW_DIR = IOS_DIR / "Frameworks" / "WwmmNetwork.xcframework"
FINGERPRINT_FILE = ROOT / "build-ios" / ".network-fingerprint.json"
LOCK_FILE = ROOT / "build-ios" / ".network-sync.lock"

ALLOWED_KEYS = {
    "WWMM_CLOUD_ENDPOINT",
    "WWMM_CLOUD_CA_FILE",
    "WWMM_CLOUD_CA_B64",
}

NETWORK_SOURCE_SUFFIXES = {".go", ".c", ".h"}
NETWORK_SOURCE_NAMES = {"go.mod", "go.sum"}


def normalize_xcconfig_url(raw: str) -> str:
    """将 Xcode xcconfig 转义的 `/$()/` 还原为 `//`。"""
    return raw.replace("/$()/", "//").strip()


def _strip_outer_quotes(value: str) -> str:
    """去除首尾成对的双引号或单引号。"""
    if len(value) >= 2 and value[0] == value[-1] and value[0] in ('"', "'"):
        return value[1:-1].strip()
    return value


def _strip_trailing_comment(value: str) -> str:
    """剥离行尾 `//` 注释，但保留 URL 中的 `://`（如 `https://`、`http://`）。"""
    in_quote: str | None = None
    i = 0
    while i < len(value):
        ch = value[i]
        if ch in ('"', "'"):
            if in_quote == ch:
                in_quote = None
            elif in_quote is None:
                in_quote = ch
        elif in_quote is None and ch == "/" and i + 1 < len(value) and value[i + 1] == "/":
            # 跳过 `scheme://` 的双斜杠，不截断 URL。
            if i >= 1 and value[i - 1] == ":":
                i += 2
                continue
            return value[:i].rstrip()
        i += 1
    return value.strip()


def _split_xcconfig_key_value(line: str) -> tuple[str, str] | None:
    """按方括号外的第一个 `=` 拆分 xcconfig 键值，避免截断 `[config=Debug]` 条件后缀。"""
    bracket_depth = 0
    for idx, ch in enumerate(line):
        if ch == "[":
            bracket_depth += 1
        elif ch == "]" and bracket_depth > 0:
            bracket_depth -= 1
        elif ch == "=" and bracket_depth == 0:
            return line[:idx], line[idx + 1:]
    return None


def parse_xcconfig_file(path: Path, configuration: str = "") -> dict[str, str]:
    """解析 xcconfig 中的 KEY = VALUE，支持行尾注释剥离与 `[config=...]` 条件过滤。"""
    result: dict[str, str] = {}
    if not path.is_file():
        return result
    target_cfg = configuration.strip().lower()
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("//") or line.startswith("#"):
            continue
        pair = _split_xcconfig_key_value(line)
        if pair is None:
            continue
        raw_key, value = pair
        raw_key = raw_key.strip()
        key = raw_key
        if "[" in raw_key and raw_key.endswith("]"):
            key, cond = raw_key.split("[", 1)
            key = key.strip()
            cond_inner = cond[:-1].strip().lower()
            if cond_inner.startswith("config="):
                expected_cfg = cond_inner.split("=", 1)[1].strip()
                # 未指定 CONFIGURATION 时忽略 [config=...] 条件行，避免后者误覆盖前者。
                if not target_cfg or expected_cfg != target_cfg:
                    continue
            else:
                # 不支持的条件修饰符（如 [sdk=...]）直接跳过，防止误覆盖默认配置。
                continue
        if key not in ALLOWED_KEYS:
            continue
        cleaned = _strip_outer_quotes(_strip_trailing_comment(value.strip()))
        if key == "WWMM_CLOUD_ENDPOINT":
            cleaned = normalize_xcconfig_url(cleaned)
        if cleaned:
            result[key] = cleaned
    return result


def resolve_cloud_config(env: dict[str, str], xcconfig_path: Path) -> tuple[str, str, str]:
    """合并环境变量与 LocalCloud.xcconfig 配置；环境变量显式设置 CA 时不再回退文件中另一 CA 来源。"""
    configuration = env.get("CONFIGURATION", "")
    file_cfg = parse_xcconfig_file(xcconfig_path, configuration=configuration)

    if "WWMM_CLOUD_ENDPOINT" in env:
        env_endpoint = normalize_xcconfig_url(env.get("WWMM_CLOUD_ENDPOINT", ""))
        # Xcode 解析未转义的 `https://host:port` 时会把环境变量截断为 `https:`，此时回退文件解析结果。
        if env_endpoint.lower() in ("http:", "https:"):
            endpoint = file_cfg.get("WWMM_CLOUD_ENDPOINT", "")
            if not endpoint:
                print(
                    "[WWMM] 警告：WWMM_CLOUD_ENDPOINT 似乎被 xcconfig 的 `//` 注释截断为协议前缀且无回退值；"
                    "请在配置中使用 `https:/$()/host:port` 转义。",
                    file=sys.stderr,
                    flush=True,
                )
        else:
            endpoint = env_endpoint
    else:
        endpoint = file_cfg.get("WWMM_CLOUD_ENDPOINT", "")

    env_ca_file = _strip_outer_quotes(env.get("WWMM_CLOUD_CA_FILE", "").strip())
    env_ca_b64 = _strip_outer_quotes(env.get("WWMM_CLOUD_CA_B64", "").strip())
    if env_ca_file or env_ca_b64:
        return endpoint, env_ca_file, env_ca_b64

    return endpoint, file_cfg.get("WWMM_CLOUD_CA_FILE", ""), file_cfg.get("WWMM_CLOUD_CA_B64", "")


def resolve_ca_file_path(ca_file: str, root: Path = ROOT) -> Path:
    """将 WWMM_CLOUD_CA_FILE 规范化为绝对路径（支持 ~ 与相对仓库根目录路径）。"""
    path = Path(ca_file).expanduser()
    if not path.is_absolute():
        path = root / path
    return path


def load_ca_b64(ca_file: str, ca_b64: str, root: Path = ROOT) -> tuple[str, Path | None]:
    """读取并规范化 CA 内容，供指纹计算与构建子进程校验使用。"""
    cleaned_b64 = re.sub(r"[ \t\r\n]+", "", ca_b64)
    if cleaned_b64:
        try:
            decoded = base64.b64decode(cleaned_b64, validate=True)
        except Exception as exc:
            raise FileNotFoundError(f"错误：WWMM_CLOUD_CA_B64 不是合法的 Base64 内容：{exc}") from exc
        if len(decoded) == 0 or len(decoded) > 512 * 1024:
            raise FileNotFoundError("错误：WWMM_CLOUD_CA_B64 解码后大小异常（应为 1B~512KB）。")
        return cleaned_b64, None
    if not ca_file:
        return "", None
    resolved = resolve_ca_file_path(ca_file, root)
    if not resolved.is_file():
        raise FileNotFoundError(
            f"错误：WWMM_CLOUD_CA_FILE 指定的证书文件不存在：{resolved}\n"
            f"请检查 ios/LocalCloud.xcconfig 或 Build Settings 中的路径。"
        )
    return base64.b64encode(resolved.read_bytes()).decode("ascii"), resolved


def sha256_file(path: Path) -> str:
    """计算单个文件的 SHA-256 十六进制摘要。"""
    digest = hashlib.sha256()
    with path.open("rb") as fp:
        for chunk in iter(lambda: fp.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def iter_network_source_files(network_dir: Path) -> list[Path]:
    """收集影响 WwmmNetwork.xcframework 的全部 Go/C/H 与 go.mod/go.sum 文件。"""
    files: list[Path] = []
    if not network_dir.is_dir():
        return files
    for path in network_dir.rglob("*"):
        if not path.is_file():
            continue
        if path.suffix in NETWORK_SOURCE_SUFFIXES or path.name in NETWORK_SOURCE_NAMES:
            files.append(path)
    return sorted(files, key=lambda p: p.relative_to(network_dir).as_posix())


def _probe_toolchain_version(cmd: list[str]) -> str:
    try:
        return subprocess.check_output(cmd, text=True, stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.SubprocessError):
        return ""


def compute_fingerprint(
    min_ios: str,
    endpoint: str,
    ca_b64: str,
    build_script: Path = BUILD_DEPS_SCRIPT,
    sync_script: Path = SYNC_SCRIPT,
    network_dir: Path = NETWORK_DIR,
    go_version: str | None = None,
    sdk_version: str | None = None,
) -> str:
    """计算用于判断 WwmmNetwork.xcframework 是否需要重编的 SHA-256 指纹。"""
    digest = hashlib.sha256()
    digest.update(f"min_ios={min_ios}\n".encode("utf-8"))
    digest.update(f"endpoint={endpoint}\n".encode("utf-8"))
    digest.update(f"ca_b64={ca_b64}\n".encode("utf-8"))
    gv = _probe_toolchain_version(["go", "version"]) if go_version is None else go_version
    if sdk_version is None:
        sdk_ios = _probe_toolchain_version(["xcrun", "--sdk", "iphoneos", "--show-sdk-version"])
        sdk_sim = _probe_toolchain_version(["xcrun", "--sdk", "iphonesimulator", "--show-sdk-version"])
    else:
        sdk_ios = sdk_version
        sdk_sim = sdk_version
    digest.update(f"go_version={gv}\n".encode("utf-8"))
    digest.update(f"sdk_ios={sdk_ios}\n".encode("utf-8"))
    digest.update(f"sdk_sim={sdk_sim}\n".encode("utf-8"))
    if build_script.is_file():
        digest.update(f"build_script={sha256_file(build_script)}\n".encode("utf-8"))
    if sync_script.is_file():
        digest.update(f"sync_script={sha256_file(sync_script)}\n".encode("utf-8"))
    for src in iter_network_source_files(network_dir):
        rel = src.relative_to(network_dir).as_posix()
        digest.update(f"{rel}:{sha256_file(src)}\n".encode("utf-8"))
    return digest.hexdigest()


def xcframework_outputs_exist(xcfw_dir: Path = XCFW_DIR) -> bool:
    """校验 WwmmNetwork.xcframework 关键切片、头文件与 module.modulemap 是否完整存在。"""
    required = [xcfw_dir / "Info.plist"]
    for slice_id in ("ios-arm64", "ios-arm64-simulator"):
        slice_dir = xcfw_dir / slice_id
        required.extend([
            slice_dir / "libWwmmNetwork.a",
            slice_dir / "Headers" / "WwmmNetwork" / "wwmm_network_bridge.h",
            slice_dir / "Headers" / "WwmmNetwork" / "module.modulemap",
        ])
    return all(p.is_file() and p.stat().st_size > 0 for p in required)


def build_clean_env(env: dict[str, str], endpoint: str, ca_file_path: Path | None, ca_b64: str) -> dict[str, str]:
    """构造洁净的子进程环境变量，避免 Xcode 注入的 SDKROOT/CC/ARCHS 污染 Go 交叉编译。"""
    home = env.get("HOME", "")
    prefix_paths = [
        "/opt/homebrew/bin",
        "/usr/local/bin",
        "/usr/local/go/bin",
    ]
    if home:
        prefix_paths.append(str(Path(home) / "go" / "bin"))
    current_path = env.get("PATH", "/usr/bin:/bin:/usr/sbin:/sbin")
    clean: dict[str, str] = {
        "PATH": ":".join([*prefix_paths, current_path]),
    }
    for key in (
        "HOME", "USER", "TMPDIR", "DEVELOPER_DIR",
        "GOPATH", "GOMODCACHE", "GOCACHE", "GOPROXY",
        "GOPRIVATE", "GONOSUMDB", "GONOPROXY",
        "HTTP_PROXY", "HTTPS_PROXY", "NO_PROXY",
        "http_proxy", "https_proxy", "no_proxy",
        "SSL_CERT_FILE",
    ):
        val = env.get(key)
        if val:
            clean[key] = val
    if endpoint:
        clean["WWMM_CLOUD_ENDPOINT"] = endpoint
    if ca_b64:
        clean["WWMM_CLOUD_CA_B64"] = ca_b64
    elif ca_file_path is not None:
        clean["WWMM_CLOUD_CA_FILE"] = str(ca_file_path)
    return clean


def write_fingerprint_cache(cache_path: Path, fingerprint: str, min_ios: str, endpoint_configured: bool, has_ca: bool):
    """原子写入指纹缓存（绝不保存服务器地址或证书明文）。"""
    cache_path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "fingerprint": fingerprint,
        "min_ios": min_ios,
        "endpoint_configured": endpoint_configured,
        "has_custom_ca": has_ca,
    }
    fd, tmp_name = tempfile.mkstemp(prefix=".network-fp-", suffix=".tmp", dir=str(cache_path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fp:
            json.dump(payload, fp, indent=2, ensure_ascii=False)
            fp.write("\n")
        os.replace(tmp_name, cache_path)
    finally:
        if os.path.exists(tmp_name):
            os.unlink(tmp_name)


def main() -> int:
    if os.environ.get("WWMM_SKIP_NETWORK_SYNC", "").strip() == "1":
        print("[WWMM] 已设置 WWMM_SKIP_NETWORK_SYNC=1，跳过 WwmmNetwork.xcframework 同步。", flush=True)
        return 0

    if not LOCAL_XCCONFIG.exists():
        print("[WWMM] 未检测到 ios/LocalCloud.xcconfig，将按环境变量或纯局域网模式构建。", flush=True)

    core_xcfw = IOS_DIR / "Frameworks" / "WwmmCore.xcframework"
    if not (core_xcfw / "Info.plist").is_file():
        print(
            "[WWMM] 警告：未找到 ios/Frameworks/WwmmCore.xcframework，请先运行 python3 scripts/build_ios_deps.py --only core",
            file=sys.stderr,
            flush=True,
        )

    LOCK_FILE.parent.mkdir(parents=True, exist_ok=True)
    with LOCK_FILE.open("a+", encoding="utf-8") as lock_fp:
        # 防止 Xcode 并行构建目标同时写入 XCFW_DIR 与指纹缓存产生竞态。
        fcntl.flock(lock_fp.fileno(), fcntl.LOCK_EX)

        min_ios = os.environ.get("IPHONEOS_DEPLOYMENT_TARGET", "").strip() or "26.0"
        endpoint, ca_file, raw_ca_b64 = resolve_cloud_config(dict(os.environ), LOCAL_XCCONFIG)

        try:
            ca_b64, ca_file_path = load_ca_b64(ca_file, raw_ca_b64, ROOT)
        except FileNotFoundError as exc:
            print(str(exc), file=sys.stderr, flush=True)
            return 1

        fingerprint = compute_fingerprint(min_ios=min_ios, endpoint=endpoint, ca_b64=ca_b64)

        if xcframework_outputs_exist(XCFW_DIR) and FINGERPRINT_FILE.is_file():
            try:
                cached = json.loads(FINGERPRINT_FILE.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError):
                cached = {}
            if cached.get("fingerprint") == fingerprint:
                print("[WWMM] WwmmNetwork.xcframework 已是最新（配置与 Go 源码未变更），跳过重编。", flush=True)
                return 0

        mode_desc = "已配置账号服务" if endpoint else "未配置账号服务（仅局域网模式）"
        ca_desc = "含自定义根 CA" if ca_b64 else "系统默认证书池"
        print(f"[WWMM] 检测到配置或源码变化，正在重编 WwmmNetwork.xcframework（{mode_desc}，{ca_desc}，min-ios {min_ios}）…", flush=True)

        started = time.monotonic()
        sub_env = build_clean_env(dict(os.environ), endpoint=endpoint, ca_file_path=ca_file_path, ca_b64=ca_b64)
        cmd = [sys.executable, str(BUILD_DEPS_SCRIPT), "--only", "network", "--min-ios", min_ios]
        try:
            subprocess.run(cmd, cwd=str(ROOT), env=sub_env, check=True)
        except subprocess.CalledProcessError as exc:
            print(f"[WWMM] 错误：构建 WwmmNetwork.xcframework 失败（退出码 {exc.returncode}）。", file=sys.stderr, flush=True)
            return exc.returncode or 1

        write_fingerprint_cache(
            cache_path=FINGERPRINT_FILE,
            fingerprint=fingerprint,
            min_ios=min_ios,
            endpoint_configured=bool(endpoint),
            has_ca=bool(ca_b64),
        )
        elapsed = time.monotonic() - started
        print(f"[WWMM] WwmmNetwork.xcframework 同步完成（耗时 {elapsed:.1f}s）。", flush=True)
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
