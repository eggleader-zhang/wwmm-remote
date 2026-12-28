"""组装安装包和 Windows 单文件便携版，生成可离线验证的发布证明。"""

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

from build_windows_vdd import msvc_environment
from release_sign import apple_identity, apple_sign, notarize, windows_sign, windows_vdd_sign

ROOT = Path(__file__).resolve().parents[1]
NAME = "WWMM Remote"
PORTABLE = "WWMM-Remote-Portable.exe"
PORTABLE_PROOF = "WWMM-Remote-Portable.update.json"
APP = NAME + ".app"
# 单架构和多架构 Mach-O 的魔数，涵盖两种字节序。
FAT_MACH = {bytes.fromhex(s) for s in ("cafebabe", "bebafeca", "cafebabf", "bfbafeca")}
MACH = FAT_MACH | {bytes.fromhex(s) for s in ("feedface", "cefaedfe", "feedfacf", "cffaedfe")}


def run(*args, cwd=None, capture=False, env=None):
    return subprocess.run(
        args, cwd=cwd, env=env, check=True, stdout=subprocess.PIPE if capture else None, text=True
    ).stdout


def helper_notices(notices, env, module="installer/update", package=".", output="update-helper"):
    directory = notices / output
    directory.mkdir()
    goroot = Path(run("go", "env", "GOROOT", capture=True).strip())
    go_license = next(p for p in (goroot / "LICENSE", goroot.parent / "LICENSE") if p.is_file())
    shutil.copyfile(go_license, directory / "Go-LICENSE")
    mods = run(
        "go",
        "list",
        "-deps",
        "-f",
        "{{if .Module}}{{.Module.Dir}}{{end}}",
        package,
        cwd=ROOT / module,
        env=env,
        capture=True,
    )
    for text in sorted(set(mods.splitlines())):
        if not text:
            continue
        path = Path(text)
        if path == ROOT / module:
            continue
        for f in path.iterdir():
            if f.is_file() and f.name.upper().startswith(("LICENSE", "NOTICE", "COPYING")):
                out = directory / (
                    hashlib.sha256(text.split("/pkg/mod/")[-1].encode()).hexdigest()[:12]
                    + "-"
                    + path.name
                    + "-"
                    + f.name
                )
                shutil.copyfile(f, out)


def macho_magic(path):
    if path.is_symlink() or not path.is_file():
        return b""
    with path.open("rb") as f:
        return f.read(4)


def mac_payload(inputs, work):
    app = work / "image" / APP
    app.parent.mkdir()
    run("ditto", "-x", "-k", next(inputs.rglob("*-macos-arm64.zip")), app.parent)
    if app.is_symlink() or not app.is_dir():
        raise FileNotFoundError(app)
    paths = []
    with tempfile.TemporaryDirectory(dir=work) as temp:
        thin = Path(temp) / "thin"
        for path in sorted(app.rglob("*")):
            magic = macho_magic(path)
            if magic not in MACH:
                continue
            if magic in FAT_MACH:
                run("lipo", path, "-thin", "arm64", "-output", thin)
                shutil.copymode(path, thin)
                thin.replace(path)
            actual = run("lipo", "-archs", path, capture=True).strip()
            if actual != "arm64":
                raise ValueError(f"Expected arm64 Mach-O in {path.relative_to(app)}, found {actual}")
            paths.append(path)
    with apple_identity() as (identity, opts, auth):
        for p in paths:
            apple_sign(p, identity, opts)
        bundles = [
            p
            for p in app.rglob("*")
            if p.is_dir() and not p.is_symlink() and p.suffix in {".framework", ".app", ".xpc", ".bundle"}
        ]
        for p in sorted(bundles, key=lambda f: len(f.parts), reverse=True) + [app]:
            apple_sign(p, identity, opts)
        run("codesign", "--verify", "--deep", "--strict", app)
        notarize(app, auth)
    os.symlink("/Applications", app.parent / "Applications")
    helper = app / "Contents/Helpers/wwmm-update"
    return run(helper, "digest", app, capture=True).strip()


def inno_tool():
    candidates = [
        shutil.which("ISCC"),
        Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Inno Setup 6/ISCC.exe",
        Path(os.getenv("ProgramFiles", "C:/Program Files")) / "Inno Setup 7/ISCC.exe",
    ]
    return next(str(p) for p in candidates if p and Path(p).is_file())


def windows_resources(rc, version, resources, filename=None):
    template = (ROOT / "platform/windows/version.rc.in").read_text()
    nums = version.split(".")
    for key, value in {
        "CMAKE_CURRENT_SOURCE_DIR": ROOT.as_posix(),
        "PROJECT_VERSION": version,
        "PROJECT_VERSION_MAJOR": nums[0],
        "PROJECT_VERSION_MINOR": nums[1],
        "PROJECT_VERSION_PATCH": nums[2],
        "WWMM_BUILD_NUMBER": os.environ["GITHUB_RUN_NUMBER"],
    }.items():
        template = template.replace("@" + key + "@", value)
    if filename:
        template = template.replace(NAME + ".exe", filename)
    rc.write_text(
        template + f'\n1 24 "{(ROOT / "installer/windows/launcher.manifest").as_posix()}"\n'
        + "".join(f'{idx} RCDATA "{path.resolve().as_posix()}"\n' for idx, path in resources),
        encoding="utf-8",
    )


def portable_zip(payload, archive):
    # 便携版只带用户态组件。服务、驱动、安装器和安装版标识均不应被提取。
    programs = {NAME + ".exe", "wwmm-update.exe", "wwmm-network.exe"}
    required = programs | {"plugins/platforms/qwindows.dll", "Qt6Core.dll", "Qt6Gui.dll",
                           "Qt6Network.dll", "Qt6Widgets.dll", "vcruntime140.dll", "msvcp140.dll"}
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
        for path in sorted(payload.rglob("*")):
            rel = path.relative_to(payload)
            if not path.is_file() or rel.parts[0].lower() == "vdd" or rel.name in {
                "wwmm-install.id", "wwmm-portable.json"
            }:
                continue
            if path.suffix.lower() == ".exe" and rel.as_posix() not in programs:
                continue
            z.write(path, rel.as_posix())
        if "LICENSE" not in z.namelist():
            z.write(ROOT / "LICENSE", "LICENSE")
        missing = required.difference(z.namelist())
        if missing:
            raise ValueError(f"便携版缺少运行文件 {sorted(missing)}")


def build_portable(payload, work, version):
    archive = work / "portable.zip"
    portable_zip(payload, archive)
    # 用独立工作目录编译 Go 入口，避免资源文件混入安装版更新器或本地源码。
    with tempfile.TemporaryDirectory(dir=work) as temporary:
        launcher = Path(temporary)
        module = ROOT / "installer/update"
        for name in ("go.mod", "go.sum"):
            shutil.copy2(module / name, launcher / name)
        shutil.copy2(module / "cmd/portable/main_windows.go", launcher)
        shutil.copytree(module / "internal/portable", launcher / "internal/portable",
                        ignore=shutil.ignore_patterns("*_test.go"))
        rc = launcher / "portable.rc"
        windows_resources(rc, version, [(204, archive)], PORTABLE)
        env = msvc_environment()
        # MSVC cvtres 写入的 @comp.id 绝对符号不被 Go 链接器接受，使用 LLVM 的资源转换工具。
        compiler = shutil.which("rc.exe", path=env["PATH"])
        converters = [
            shutil.which("llvm-cvtres.exe"),
            Path(os.environ["ProgramFiles"]) / "LLVM/bin/llvm-cvtres.exe",
            Path(env.get("VCINSTALLDIR", "")) / "Tools/Llvm/x64/bin/llvm-cvtres.exe",
        ]
        converter = next((p for p in converters if p and Path(p).is_file()), None)
        if not compiler or not converter:
            raise FileNotFoundError("便携版需要 Windows SDK 的 rc.exe 和 LLVM 的 llvm-cvtres.exe")
        run(compiler, "/nologo", "/fo", "portable.res", rc, cwd=launcher, env=env)
        run(converter, "/machine:x64", "/out:portable.syso", "portable.res", cwd=launcher, env=env)
        exe = work / PORTABLE
        run("go", "build", "-mod=readonly", "-trimpath", "-buildvcs=false", "-ldflags=-s -w -H=windowsgui",
            "-o", exe, ".", cwd=launcher, env=dict(os.environ, GOOS="windows", GOARCH="amd64", CGO_ENABLED="0"))
    windows_sign(exe)
    # 运行最终成品，同时验证解包、Qt 插件加载、入口识别和版本，失败即阻止发布。
    system = Path(os.environ["SystemRoot"])
    clean = dict(os.environ, PATH=os.pathsep.join([str(system / "System32"), str(system)]))
    for key in list(clean):
        if key.startswith(("QT_", "WINDOWS_CERTIFICATE_", "WINDOWS_VDD_")):
            clean.pop(key)
    info = json.loads(subprocess.check_output([exe, "--installation-info"], env=clean, timeout=90))
    if (info.get("Product") != "dev.wwmm.remote" or info.get("Version") != version or
            info.get("Build") != int(os.environ["GITHUB_RUN_NUMBER"]) or info.get("Portable") is not True or
            info.get("CPU") != "x86_64"):
        raise ValueError(f"Windows 便携版启动验证失败 {info}")
    with exe.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def win_payload(inputs, work, version):
    target = work / "x64"
    payload = target / NAME
    vdd = payload / "vdd"
    certificate = vdd / "wwmmvdd.cer"
    certificate.unlink(missing_ok=True)
    with zipfile.ZipFile(next(inputs.rglob("*-windows-x64.zip"))) as z:
        z.extractall(target)
    windows_vdd_sign(vdd)
    setup = payload / "wwmm-vdd-setup.exe"
    if certificate.is_file():
        # 在应用签名前绑定驱动证书，避免提权工具信任用户目录中被替换的证书。
        marker = b"WWMM-VDD-SHA256="
        placeholder = marker + b"0" * 64
        executable = setup.read_bytes()
        if executable.count(placeholder) != 1:
            raise ValueError("驱动安装工具中找不到唯一的证书指纹字段")
        fingerprint = hashlib.sha256(certificate.read_bytes()).hexdigest().encode("ascii")
        setup.write_bytes(executable.replace(placeholder, marker + fingerprint))
    host = payload / "wwmm-session-host.exe"
    for exe in (payload / (NAME + ".exe"), payload / "wwmm-update.exe", payload / "wwmm-network.exe", setup, host):
        windows_sign(exe)
    iscc = inno_tool()
    host_files = work / "console-host"
    host_files.mkdir()
    shutil.copy2(host, host_files)
    for library in payload.glob("*.dll"):
        shutil.copy2(library, host_files)
    shutil.copytree(payload / "third-party", host_files / "third-party")
    digest = hashlib.sha256((payload / (NAME + ".exe")).read_bytes()).hexdigest()
    (host_files / "client.sha256").write_text(digest, encoding="ascii")
    run(iscc, "/Qp", f"/DAppVersion={version}", f"/DHostFiles={host_files}", f"/DOutput={payload}",
        ROOT / "installer/windows/console.iss")
    windows_sign(payload / "wwmm-host-setup.exe")
    # 某些构建机缺少官方简体中文语言文件，使用固定版本的上游翻译。
    lang = Path(iscc).parent / "Languages/ChineseSimplified.isl"
    script = (ROOT / "installer/windows/setup.iss").read_text(encoding="utf-8-sig")
    if not lang.exists():
        lang = work / "ChineseSimplified.isl"
        run(
            "curl",
            "-fsSL",
            "--retry",
            "3",
            "-o",
            lang,
            "https://raw.githubusercontent.com/jrsoftware/issrc/dfb8c9d5c9926413190ab68923bcd9eecbe448b4/Files/Languages/ChineseSimplified.isl",
        )
        script = script.replace(r"compiler:Languages\ChineseSimplified.isl", str(lang))
    iss = work / "setup.iss"
    iss.write_text(script, encoding="utf-8-sig")
    run(
        iscc,
        "/Qp",
        f"/DAppVersion={version}",
        f"/DBuildNumber={os.environ['GITHUB_RUN_NUMBER']}",
        f"/DX64={payload}",
        f"/DOutput={work}",
        f"/DAppIcon={ROOT/'platform/icons/WWMM.ico'}",
        iss,
    )
    installer = work / "install.exe"
    windows_sign(installer)
    with installer.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def prepare(platform, inputs, work, version):
    work.mkdir(parents=True, exist_ok=True)
    sha = mac_payload(inputs, work) if platform == "darwin" else win_payload(inputs, work, version)
    receipt = {
        "Product": "dev.wwmm.remote",
        "Platform": platform,
        "Version": version,
        "Build": int(os.environ["GITHUB_RUN_NUMBER"]),
        "SHA256": sha,
    }
    if platform == "windows":
        # 复用同一份工作流证明。签名覆盖整个便携 EXE，包含启动器和全部依赖。
        receipt["PortableSHA256"] = build_portable(work / "x64" / NAME, work, version)
    (work / "release.json").write_bytes((json.dumps(receipt, sort_keys=True) + "\n").encode())


def finish(platform, work, output, version, bundle):
    output.mkdir(parents=True, exist_ok=True)
    if platform == "darwin":
        image = work / "image"
        shutil.copyfile(work / "release.json", image / ".release.json")
        shutil.copyfile(bundle, image / ".release.sigstore.json")
        dmg = output / "WWMM-Remote.dmg"
        run(
            "hdiutil",
            "create",
            "-quiet",
            "-ov",
            "-format",
            "UDZO",
            "-volname",
            NAME,
            "-srcfolder",
            image,
            dmg,
        )
        with apple_identity() as (identity, opts, auth):
            apple_sign(dmg, identity, opts, False)
            notarize(dmg, auth)
            status = (
                "macOS 本地签名（ad hoc），未经 Apple 公证。"
                if identity == "-"
                else (
                    "Developer ID 签名，已通过 Apple 公证。"
                    if auth
                    else "Developer ID 签名，未经 Apple 公证。"
                )
            )
    else:
        rc = work / "wrapper.rc"
        windows_resources(rc, version, [(201, work / "install.exe"), (202, work / "release.json"), (203, bundle)])
        run("rc", "/nologo", "/fo", "wrapper.res", rc, cwd=work)
        exe = output / "WWMM-Remote-Setup.exe"
        run(
            "cl",
            "/nologo",
            "/utf-8",
            "/O1",
            "/std:c++17",
            "/MT",
            "/EHsc",
            "/DUNICODE",
            "/D_UNICODE",
            ROOT / "installer/windows/bootstrap.cpp",
            "wrapper.res",
            "user32.lib",
            "ole32.lib",
            "/link",
            "/subsystem:windows",
            "/manifest:no",
            "/out:" + str(exe),
            cwd=work,
        )
        status = windows_sign(exe)
        shutil.copy2(work / PORTABLE, output / PORTABLE)
        # 签名不能嵌回已经计算摘要的 EXE，只有应用内更新会额外获取此小文件。
        proof = {"Manifest": base64.b64encode((work / "release.json").read_bytes()).decode("ascii"),
                 "Bundle": base64.b64encode(bundle.read_bytes()).decode("ascii")}
        (output / PORTABLE_PROOF).write_text(json.dumps(proof), encoding="utf-8")
        # 用真实更新器在上传前验证最终证明与整包，仅读取发布文件，不执行更新。
        digest = json.loads((work / "release.json").read_bytes())["PortableSHA256"]
        verifier = work / "x64" / NAME / "wwmm-update.exe"
        run(verifier, "prepare-portable", output / PORTABLE, output, "0", work / PORTABLE, digest)
    (output / (platform + ".txt")).write_text(status + "\n", encoding="utf-8")


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):
        if stream is not None and hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")

    p = argparse.ArgumentParser()
    p.add_argument("action", choices=("prepare", "finish"))
    p.add_argument("platform", choices=("darwin", "windows"))
    p.add_argument("version")
    p.add_argument("--inputs", type=Path, default=Path("packages"))
    p.add_argument("--work", type=Path, default=Path("build-installer"))
    p.add_argument("--output", type=Path, default=Path("dist/installers"))
    p.add_argument("--bundle", type=Path)
    a = p.parse_args()
    if a.action == "prepare":
        prepare(a.platform, a.inputs.resolve(), a.work.resolve(), a.version)
    else:
        finish(a.platform, a.work.resolve(), a.output.resolve(), a.version, a.bundle.resolve())
