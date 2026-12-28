"""用固定版本的微软 WDK 和 SDK NuGet 包构建 Windows x64 虚拟显示器驱动。"""

import argparse
from datetime import date
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from urllib.error import URLError
from urllib.request import urlopen
import zipfile


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "platform/windows/vdd"
KIT_VERSION = "10.0.26100.6584"
KIT_BUILD = "10.0.26100.0"
WDK = "Microsoft.Windows.WDK.x64"
SDK = "Microsoft.Windows.SDK.CPP"
SDK_X64 = "Microsoft.Windows.SDK.CPP.x64"
DLL = "WWMMVirtualDisplay.dll"
INF = "WWMMVirtualDisplay.inf"
CAT = "wwmmvdd.cat"


def default_cache():
    return Path(os.getenv("RUNNER_TEMP", ROOT / ".deps")) / "wwmm-vdd-nuget"


def nuget_package(cache, package):
    name = package.lower()
    cache.mkdir(parents=True, exist_ok=True)
    filename = f"{name}.{KIT_VERSION}"
    archive = cache / f"{filename}.nupkg"
    extracted = cache / filename
    marker = extracted / ".complete"
    if marker.is_file():
        return extracted
    with tempfile.TemporaryDirectory(prefix="restore-", dir=cache) as temp:
        directory = Path(temp)
        if not archive.is_file():
            url = f"https://api.nuget.org/v3-flatcontainer/{name}/{KIT_VERSION}/{archive.name}"
            print(f"下载 {package} {KIT_VERSION}", flush=True)
            download = directory / archive.name
            for attempt in range(3):
                try:
                    with urlopen(url, timeout=90) as response, download.open("wb") as output:
                        shutil.copyfileobj(response, output)
                    break
                except (URLError, TimeoutError):
                    if attempt == 2:
                        raise
                    time.sleep(2 ** attempt)
            download.replace(archive)
        unpacked = directory / "package"
        with zipfile.ZipFile(archive) as package_zip:
            package_zip.extractall(unpacked)
        (unpacked / marker.name).touch()
        try:
            unpacked.rename(extracted)
        except OSError:
            if not marker.is_file():
                raise
    return extracted


def kit_file(root, filename, *parts):
    name = filename.casefold()
    required_parts = {part.casefold() for part in parts}
    matches = [
        path for path in root.rglob("*")
        if path.name.casefold() == name and path.is_file()
        and required_parts.issubset(part.casefold() for part in path.parent.relative_to(root).parts)
    ]
    if not matches:
        raise FileNotFoundError(f"在 {root} 中找不到 {filename}（{'/'.join(parts)}）")
    return min(matches, key=lambda p: (len(p.parts), str(p).lower()))


def kit_tool(filename, *roots):
    for architecture in ("x64", "x86"):
        for root in roots:
            try:
                return kit_file(root, filename, architecture)
            except FileNotFoundError:
                continue
    raise FileNotFoundError(f"在 WDK/SDK 中找不到 {filename}")


def catalog_tool(cache):
    return kit_tool("inf2cat.exe", nuget_package(cache, WDK))


def generate_catalog(tool, directory):
    catalog = directory / CAT
    catalog.unlink(missing_ok=True)
    subprocess.run([tool, f"/driver:{directory}", "/os:10_X64", "/uselocaltime"], check=True)
    if not catalog.is_file() or not catalog.stat().st_size:
        raise FileNotFoundError(catalog)


def msvc_environment():
    environment = os.environ.copy()
    if (environment.get("VSCMD_ARG_TGT_ARCH", "").lower() == "x64" and
            shutil.which("cl.exe") and shutil.which("link.exe")):
        return environment
    # Windows 的 os.environ 将键转成大写，复制成普通字典后查找会区分大小写。
    vswhere = Path(environment["PROGRAMFILES(X86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    location = subprocess.check_output(
        [vswhere, "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
         "-property", "installationPath", "-utf8"], encoding="utf-8",
    ).strip()
    if not location:
        raise RuntimeError("找不到包含 MSVC x64 工具的 Visual Studio")
    developer_command = Path(location) / "Common7/Tools/VsDevCmd.bat"
    cmd = environment.get("COMSPEC", "cmd.exe")
    command = f'"{cmd}" /d /s /u /c "call "{developer_command}" -no_logo -host_arch=x64 -arch=x64 >nul && set"'
    output = subprocess.check_output(command, executable=cmd, encoding="utf-16-le")
    for line in output.splitlines():
        if "=" in line and not line.startswith("="):
            key, value = line.split("=", 1)
            environment[key.upper()] = value
    if environment.get("VSCMD_ARG_TGT_ARCH", "").lower() != "x64":
        raise RuntimeError("VsDevCmd 未配置 MSVC x64 环境")
    return environment


def driver_version(version):
    if not re.fullmatch(r"[0-9]+(?:\.[0-9]+){2,3}", version):
        raise ValueError("驱动版本须为三段或四段数字")
    fields = [int(field) for field in version.split(".")]
    if any(field > 65535 for field in fields):
        raise ValueError("驱动版本的每一段须在 0 到 65535 之间")
    return ".".join(map(str, fields + [0] * (4 - len(fields))))


def stamp_inf(directory, version):
    text = (SOURCE / INF).read_text(encoding="ascii")
    driver_ver = f"DriverVer={date.today():%m/%d/%Y},{version}"
    stamped, matches = re.subn(r"^DriverVer=.*$", driver_ver, text, flags=re.MULTILINE)
    if matches != 1:
        raise ValueError("驱动 INF 须包含一行 DriverVer")
    (directory / INF).write_text(stamped, encoding="ascii", newline="\r\n")


def build(output, version, cache):
    wdk = nuget_package(cache, WDK)
    sdk = nuget_package(cache, SDK)
    sdk_x64 = nuget_package(cache, SDK_X64)
    wdf_include = kit_file(wdk, "wdf.h", "include", "wdf", "umdf", "2.27").parent
    idd_include = kit_file(wdk, "iddcx.h", "include", "iddcx", "1.4").parent
    wdk_include = idd_include.parent.parent.parent
    wdf_stub = kit_file(wdk, "wdfdriverstubum.lib", "lib", "umdf", "x64", "2.27")
    idd_stub = kit_file(wdk, "iddcxstub.lib", "lib", "x64", "1.4")
    sdk_include = kit_file(sdk, "windows.h", "include", "um", KIT_BUILD).parent.parent
    sdk_lib = kit_file(sdk_x64, "d3d11.lib", "um", "x64").parent
    ucrt_lib = kit_file(sdk_x64, "libucrt.lib", "ucrt", "x64").parent
    inf2cat = kit_tool("inf2cat.exe", wdk, sdk, sdk_x64)
    signtool = kit_tool("signtool.exe", sdk, sdk_x64, wdk)
    environment = msvc_environment()
    cl = shutil.which("cl.exe", path=environment["PATH"])
    link = shutil.which("link.exe", path=environment["PATH"])
    if not cl or not link:
        raise FileNotFoundError("找不到 cl.exe 或 link.exe")

    includes = [
        wdf_include, idd_include,
        *(path for path in (wdk_include / "um", wdk_include / "shared") if path.is_dir()),
        *(sdk_include / name for name in ("um", "shared", "ucrt", "winrt")),
    ]
    lib_paths = [sdk_lib, ucrt_lib]
    wdk_lib = idd_stub.parent.parent.parent
    if wdk_lib.is_dir():
        lib_paths.append(wdk_lib)
    defines = [
        "UMDF_VERSION_MAJOR=2", "UMDF_VERSION_MINOR=27", "IDDCX_VERSION_MAJOR=1", "IDDCX_VERSION_MINOR=4",
        "IDDCX_MINIMUM_VERSION_REQUIRED=4",
        "UMDF_USING_NTSTATUS", "_AMD64_", "_WIN64", "_WIN32_WINNT=0x0A00", "WINVER=0x0A00",
        "UNICODE", "_UNICODE", "NOMINMAX", "WIN32_LEAN_AND_MEAN",
    ]
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="vdd-", dir=output.parent) as temp:
        work = Path(temp)
        package = work / "package"
        package.mkdir()
        subprocess.run(
            [cl, "/nologo", "/c", "/std:c++20", "/utf-8", "/O2", "/MT", "/EHsc", "/guard:cf",
             *("/D" + define for define in defines), *(f"/I{path}" for path in includes),
             "/Fodriver.obj", SOURCE / "driver.cpp"],
            cwd=work, env=environment, check=True,
        )
        # 常规 DLL 入口初始化 CRT，WUDFHost 通过导出的 FxDriverEntryUm 进入 WDF。
        subprocess.run(
            [link, "/nologo", "/dll", "/subsystem:windows", "/machine:x64", "/export:FxDriverEntryUm",
             "/dynamicbase", "/nxcompat",
             "/guard:cf", "/incremental:no", "/manifest:no", f"/out:{package / DLL}",
             f"/implib:{work / 'driver.lib'}",
             *(f"/libpath:{path}" for path in dict.fromkeys(lib_paths)),
             "driver.obj", wdf_stub, idd_stub, "d3d11.lib", "dxgi.lib", "avrt.lib",
             "kernel32.lib", "ntdll.lib", "onecoreuap.lib", "advapi32.lib", "ole32.lib", "setupapi.lib"],
            cwd=work, env=environment, check=True,
        )
        stamp_inf(package, version)
        generate_catalog(inf2cat, package)
        output.mkdir(parents=True, exist_ok=True)
        for filename in (DLL, INF, CAT):
            artifact = package / filename
            if not artifact.is_file() or not artifact.stat().st_size:
                raise FileNotFoundError(artifact)
            artifact.replace(output / filename)
    print(f"驱动包已生成于 {output}，SignTool 位于 {signtool}", flush=True)


def main():
    for stream in (sys.stdout, sys.stderr):
        if stream is not None and hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True, help="输出 INF、DLL 和 CAT 的目录")
    parser.add_argument("--version", required=True, help="写入 DriverVer 的版本，例如 2.0.0")
    parser.add_argument("--cache-dir", type=Path, default=default_cache(), help="NuGet 下载和解压缓存")
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("请在 Windows x64 构建机上运行")
    try:
        version = driver_version(args.version)
    except ValueError as error:
        parser.error(str(error))
    build(args.output_dir.resolve(), version, args.cache_dir.resolve())


if __name__ == "__main__":
    main()
