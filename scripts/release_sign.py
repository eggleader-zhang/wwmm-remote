"""Sign assembled installers using the platform identity configured for the release."""

import base64
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import secrets
import shlex
import shutil
import subprocess
import sys
import tempfile


for _stream in (sys.stdout, sys.stderr):
    if _stream is not None and hasattr(_stream, "reconfigure"):
        _stream.reconfigure(encoding="utf-8", errors="replace")


def run(*args, capture=False, env=None):
    result = subprocess.run(args, stdout=subprocess.PIPE if capture else None, text=True, env=env)
    if result.returncode:
        raise RuntimeError(f"{Path(args[0]).name} failed with exit code {result.returncode}")
    return result.stdout


def secret_file(directory, name, value):
    target = directory / name
    target.touch(mode=0o600, exist_ok=False)
    target.write_bytes(base64.b64decode(value, validate=True))
    return target


@contextmanager
def apple_identity():
    certificate = os.getenv("MACOS_CERTIFICATE_P12")
    notary = [
        os.getenv(v) for v in ("APPLE_NOTARY_KEY_P8", "APPLE_NOTARY_KEY_ID", "APPLE_NOTARY_ISSUER_ID")
    ]
    if any(notary) and not (all(notary) and certificate):
        raise ValueError("Incomplete Apple notarization configuration")
    if not certificate:
        yield "-", [], []
        return
    with tempfile.TemporaryDirectory() as work:
        directory = Path(work)
        keychain = directory / "release.keychain-db"
        password = secrets.token_urlsafe(32)
        previous = shlex.split(run("security", "list-keychains", "-d", "user", capture=True))
        run("security", "create-keychain", "-p", password, keychain)
        try:
            run("security", "set-keychain-settings", "-lut", "3600", keychain)
            run("security", "unlock-keychain", "-p", password, keychain)
            run("security", "list-keychains", "-d", "user", "-s", keychain, *previous)
            run(
                "security",
                "import",
                secret_file(directory, "identity.p12", certificate),
                "-k",
                keychain,
                "-P",
                os.getenv("MACOS_CERTIFICATE_PASSWORD", ""),
                "-T",
                "/usr/bin/codesign",
            )
            run(
                "security",
                "set-key-partition-list",
                "-S",
                "apple-tool:,apple:,codesign:",
                "-s",
                "-k",
                password,
                keychain,
            )
            ids = run("security", "find-identity", "-v", "-p", "codesigning", keychain, capture=True)
            match = re.search(r'([0-9A-Fa-f]{40}) "Developer ID Application:', ids)
            if not match:
                raise RuntimeError("Developer ID Application identity missing")
            auth = (
                [
                    "--key",
                    secret_file(directory, "notary.p8", notary[0]),
                    "--key-id",
                    notary[1],
                    "--issuer",
                    notary[2],
                ]
                if all(notary)
                else []
            )
            yield match.group(1), ["--keychain", keychain], auth
        finally:
            run("security", "list-keychains", "-d", "user", "-s", *previous)
            run("security", "delete-keychain", keychain)


def apple_sign(path, identity, options, executable=True):
    flags = ["--timestamp=none"] if identity == "-" else ["--timestamp"]
    if identity != "-" and executable:
        flags += ["--options", "runtime"]
    run("codesign", "--force", "--sign", identity, *options, *flags, path)


def notarize(path, auth):
    if not auth:
        return
    with tempfile.TemporaryDirectory() as work:
        upload = path
        if path.suffix == ".app":
            upload = Path(work) / "application.zip"
            run("ditto", "-c", "-k", "--keepParent", path, upload)
        result = run(
            "xcrun",
            "notarytool",
            "submit",
            upload,
            *auth,
            "--wait",
            "--output-format",
            "json",
            capture=True,
        )
        if json.loads(result)["status"] != "Accepted":
            raise RuntimeError("Apple notarization did not succeed")
    run("xcrun", "stapler", "staple", path)
    run("xcrun", "stapler", "validate", path)


def windows_signtool():
    if tool := shutil.which("signtool"):
        return tool
    kits = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/bin"
    tool = max(kits.glob("10.*/x64/signtool.exe"), default=None,
               key=lambda p: tuple(map(int, p.parent.parent.name.split("."))))
    if tool:
        return tool
    from build_windows_vdd import SDK, SDK_X64, default_cache, kit_tool, nuget_package

    return kit_tool("signtool.exe", *(nuget_package(default_cache(), name) for name in (SDK, SDK_X64)))


def windows_sign(path):
    certificate = os.getenv("WINDOWS_CERTIFICATE_PFX")
    if not certificate:
        return "Windows 应用和安装包未使用 Authenticode 发布者证书签名。"
    tool = windows_signtool()
    with tempfile.TemporaryDirectory() as work:
        pfx = secret_file(Path(work), "identity.pfx", certificate)
        password = os.getenv("WINDOWS_CERTIFICATE_PASSWORD")
        run(
            tool,
            "sign",
            "/f",
            pfx,
            *(["/p", password] if password else []),
            "/fd",
            "SHA256",
            "/tr",
            "http://timestamp.digicert.com",
            "/td",
            "SHA256",
            path,
        )
        run(tool, "verify", "/pa", "/all", path)
    return "Windows 应用和安装包已使用 Authenticode 签名并加盖时间戳。"


def powershell(script, environment):
    exe = shutil.which("pwsh") or shutil.which("powershell.exe") or "powershell.exe"
    windows_powershell = Path(exe).stem.lower() != "pwsh"
    if windows_powershell:
        # 让 Windows PowerShell 使用自己的默认模块路径。
        environment = {**os.environ, **(environment or {})}
    if environment is not None:
        environment = {
            key: value for key, value in environment.items()
            if value is not None and (not windows_powershell or key.lower() != "psmodulepath")
        }
    command = base64.b64encode(script.encode("utf-16-le")).decode("ascii")
    run(exe, "-NoProfile", "-NonInteractive", "-EncodedCommand", command, env=environment)


def windows_vdd_sign(vdd_dir):
    certificate = os.getenv("WINDOWS_VDD_PFX")
    password = os.getenv("WINDOWS_VDD_PASSWORD")
    strict = any(os.getenv(name, "").lower() in {"1", "true", "yes"}
                 for name in ("CI", "GITHUB_ACTIONS", "WINDOWS_VDD_SIGN_REQUIRED"))
    if not certificate:
        if password or strict:
            raise ValueError("Windows 驱动签名需要 WINDOWS_VDD_PFX 和 WINDOWS_VDD_PASSWORD")
        status = "警告：未设置 WINDOWS_VDD_PFX，本地测试包中的 Windows 虚拟显示器驱动未签名。"
        print(status, flush=True)
        return status
    if not password:
        raise ValueError("已设置 WINDOWS_VDD_PFX，缺少 WINDOWS_VDD_PASSWORD")

    from build_windows_vdd import CAT, DLL, INF, ROOT, catalog_tool, default_cache, generate_catalog

    directory = Path(vdd_dir).resolve()
    for name in (DLL, INF, CAT):
        if not (directory / name).is_file():
            raise FileNotFoundError(directory / name)
    temp = Path(os.getenv("RUNNER_TEMP", tempfile.gettempdir())).resolve()
    if temp.is_relative_to(ROOT):
        raise ValueError("Windows 驱动签名的临时目录须位于仓库之外")
    tool = windows_signtool()
    inf2cat = catalog_tool(default_cache())
    servers = ("http://timestamp.digicert.com", "http://timestamp.sectigo.com",
               "http://timestamp.globalsign.com/tsa/r6advanced1")

    with tempfile.TemporaryDirectory(prefix="wwmm-vdd-sign-", dir=temp) as work:
        pfx = Path(work) / "identity.pfx"
        public = Path(work) / "wwmmvdd.cer"
        environment = dict(os.environ, WWMM_VDD_SIGN_PFX_PATH=str(pfx), WWMM_VDD_SIGN_CER_PATH=str(public),
                           WWMM_VDD_SIGN_DLL_PATH=str(directory / DLL), WWMM_VDD_SIGN_CAT_PATH=str(directory / CAT))
        # 用 None 标记需要剔除的凭据，避免回退合并环境时重新引入。
        environment["WINDOWS_VDD_PFX"] = None
        try:
            secret_file(Path(work), pfx.name, certificate)
            powershell(
                """
                $ErrorActionPreference = 'Stop'
                $identity = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new(
                    $env:WWMM_VDD_SIGN_PFX_PATH, $env:WINDOWS_VDD_PASSWORD,
                    [System.Security.Cryptography.X509Certificates.X509KeyStorageFlags]::EphemeralKeySet)
                try {
                    if (!$identity.HasPrivateKey) { throw '驱动签名证书缺少私钥' }
                    [IO.File]::WriteAllBytes($env:WWMM_VDD_SIGN_CER_PATH,
                        $identity.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert))
                    $public = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new(
                        $env:WWMM_VDD_SIGN_CER_PATH)
                    try {
                        if ($public.HasPrivateKey -or $public.Thumbprint -ne $identity.Thumbprint) {
                            throw '驱动公钥证书导出校验失败'
                        }
                    } finally { $public.Dispose() }
                } finally { $identity.Dispose() }
                """,
                environment,
            )
            for name in (DLL, CAT):
                if name == CAT:
                    # 使用已签名的 DLL 重新生成目录，确保目录哈希对应实际安装文件。
                    generate_catalog(inf2cat, directory)
                for server in servers:
                    try:
                        run(tool, "sign", "/f", pfx, "/p", password, "/fd", "SHA256",
                            "/tr", server, "/td", "SHA256", directory / name)
                        break
                    except RuntimeError:
                        print(f"{name} 使用 {server} 签名失败，尝试其他时间戳服务。", flush=True)
                else:
                    raise RuntimeError(f"无法为 {name} 完成带时间戳的驱动签名")
        finally:
            pfx.unlink(missing_ok=True)
            environment["WINDOWS_VDD_PASSWORD"] = None

        powershell(
            """
            $ErrorActionPreference = 'Stop'
            $public = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new(
                $env:WWMM_VDD_SIGN_CER_PATH)
            try {
                if ($public.HasPrivateKey) { throw '导出文件包含私钥' }
                foreach ($path in @($env:WWMM_VDD_SIGN_DLL_PATH, $env:WWMM_VDD_SIGN_CAT_PATH)) {
                    $signature = Get-AuthenticodeSignature -LiteralPath $path
                    if (!$signature.SignerCertificate -or $signature.SignerCertificate.Thumbprint -ne $public.Thumbprint) {
                        throw "驱动文件签名指纹与 wwmmvdd.cer 不符（$path）"
                    }
                    if ($signature.Status -in @('HashMismatch', 'NotSigned', 'NotSupportedFileFormat', 'Incompatible')) {
                        throw "驱动文件的 Authenticode 签名无效（$path）"
                    }
                }
            } finally { $public.Dispose() }
            """,
            environment,
        )
        shutil.copyfile(public, directory / public.name)
    status = "Windows 虚拟显示器驱动和目录已签名并加盖时间戳，已导出公钥证书。"
    print(status, flush=True)
    return status
