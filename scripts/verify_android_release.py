"""校验 Android 发布包的签名身份、包名、版本与架构。"""

import argparse
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[1]


def verify(apk, tools):
    pin = (ROOT / "android/release-cert.sha256").read_text().strip()
    if not re.fullmatch(r"[0-9a-f]{64}", pin):
        raise SystemExit("固定发布证书的 SHA-256 指纹格式错误")
    # 先验证 APK 全部签名，再核对实际签名人，不能只检查密钥库配置是否存在。
    details = subprocess.check_output(
        [tools / "apksigner", "verify", "--print-certs", apk], text=True
    )
    signers = re.findall(r"^Signer #\d+ certificate SHA-256 digest: ([0-9a-f]+)$", details, re.M)
    if signers != [pin]:
        raise SystemExit("APK 的签名证书与固定发布证书不一致，拒绝发布")

    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"project\(WWMMRemote VERSION (\d+\.\d+\.\d+) ", cmake).group(1)
    major, minor, patch = map(int, version.split("."))
    code = major * 10000 + minor * 100 + patch
    metadata = subprocess.check_output([tools / "aapt", "dump", "badging", apk], text=True)
    expected = f"package: name='com.wwmm.remote' versionCode='{code}' versionName='{version}'"
    if not metadata.startswith(expected) or "native-code: 'arm64-v8a'" not in metadata.splitlines():
        raise SystemExit("APK 包名、版本号或 ABI 与发布目标不一致")
    print(f"已验证 com.wwmm.remote {version} ({code}) arm64-v8a，发布证书 SHA-256 {pin}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("apk", type=Path)
    parser.add_argument("build_tools", type=Path)
    args = parser.parse_args()
    verify(args.apk, args.build_tools)
