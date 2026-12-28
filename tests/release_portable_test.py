"""离线验证 Windows 便携版的文件边界和发布清单。"""

import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from build_windows_vdd import msvc_environment
from release_installers import PORTABLE, PORTABLE_PROOF, compile_portable, portable_zip, verify_portable_release


class PortableReleaseTest(unittest.TestCase):
    def test_windows_runner_without_developer_shell(self):
        # 安装包任务从普通 PowerShell 启动，环境副本只有大写键，尚未加载 MSVC。
        env = {"PROGRAMFILES(X86)": "Program Files (x86)", "COMSPEC": "cmd.exe"}
        with patch.dict(os.environ, env, clear=True), patch.object(
            subprocess, "check_output", side_effect=["VS 2022\n", "Path=tools\nVSCMD_ARG_TGT_ARCH=x64\n"]
        ) as run:
            result = msvc_environment()
        vswhere = Path(env["PROGRAMFILES(X86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        self.assertEqual(run.call_args_list[0].args[0][0], vswhere)
        self.assertIn("VsDevCmd.bat", run.call_args_list[1].args[0])
        self.assertEqual(result["PATH"], "tools")
        self.assertEqual(result["VSCMD_ARG_TGT_ARCH"], "x64")

    def test_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            payload = Path(tmp) / "payload"
            keep = {"WWMM Remote.exe", "wwmm-network.exe", "wwmm-update.exe", "Qt6Core.dll", "Qt6Gui.dll",
                    "Qt6Widgets.dll", "Qt6Network.dll", "vcruntime140.dll", "msvcp140.dll", "qt.conf",
                    "plugins/platforms/qwindows.dll", "third-party/Qt-LGPL-3.0-only.txt"}
            exclude = {"wwmm-install.id", "wwmm-portable.json", "wwmm-host-setup.exe", "wwmm-session-host.exe",
                       "wwmm-vdd-setup.exe", "vdd/wwmmvdd.dll", "vdd/wwmmvdd.cer"}
            for name in keep | exclude:
                path = payload / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"file")
            # 即使在 Mac 上也实际生成 Windows EXE，覆盖资源生成、链接和嵌入全过程。
            with patch.dict(os.environ, GITHUB_RUN_NUMBER="123"):
                exe = compile_portable(payload, Path(tmp), "1.2.3")
            archive = Path(tmp) / "portable.zip"
            self.assertEqual(exe.name, PORTABLE)
            binary = exe.read_bytes()
            self.assertTrue(binary.startswith(b"MZ"))
            self.assertIn(archive.read_bytes(), binary)
            self.assertIn((ROOT / "installer/windows/launcher.manifest").read_bytes(), binary)
            self.assertIn("1.2.3.123".encode("utf-16-le"), binary)
            self.assertIn(PORTABLE.encode("utf-16-le"), binary)
            with zipfile.ZipFile(archive) as z:
                self.assertEqual(set(z.namelist()), keep | {"LICENSE"})
                self.assertIsNone(z.testzip())
            (payload / "wwmm-update.exe").unlink()
            with self.assertRaisesRegex(ValueError, "wwmm-update.exe"):
                portable_zip(payload, archive)

    def test_portable_verification_pipes(self):
        # 无控制台的 Windows 更新器需要独立管道。退出成功也必须核对返回的签名清单。
        with tempfile.TemporaryDirectory() as tmp, patch.object(subprocess, "run") as run:
            work = Path(tmp)
            receipt = {"Version": "1.2.3", "Build": 123, "PortableSHA256": "a" * 64}
            raw = json.dumps(receipt).encode()
            (work / "release.json").write_bytes(raw)
            run.return_value = subprocess.CompletedProcess([], 0, raw, b"")
            verify_portable_release(work, work / "output")
            self.assertIs(run.call_args.kwargs["capture_output"], True)
            self.assertEqual(run.call_args.args[0][1], "prepare-portable")
            self.assertEqual(run.call_args.args[0][-1], receipt["PortableSHA256"])
            run.return_value = subprocess.CompletedProcess([], 0, b"{}", b"")
            with self.assertRaisesRegex(ValueError, "签名清单"):
                verify_portable_release(work, work / "output")
            run.return_value = subprocess.CompletedProcess([], 1, b"", "签名无效".encode())
            with self.assertRaisesRegex(RuntimeError, "签名无效"):
                verify_portable_release(work, work / "output")

    def test_publication(self):
        # 只模拟 Git 和 GitHub CLI，执行实际发布脚本的文件筛选、计算摘要与校对逻辑。
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            files = root / "packages"
            files.mkdir()
            names = {"WWMM-Remote-Setup.exe", PORTABLE, PORTABLE_PROOF, "WWMM-Remote.dmg", "WWMM-Remote.apk"}
            for name in names | {"windows.txt", "darwin.txt", "android.txt"}:
                (files / name).write_text(name)
            notes = root / "docs/releases/v1.2.3.md"
            notes.parent.mkdir(parents=True)
            notes.write_text("测试发布", encoding="utf-8")
            uploaded = {}

            def gh(args, **_):
                self.assertEqual(args[0], "gh")
                if args[1] == "api":
                    return json.dumps([[{"tag_name": "v1.2.3", "draft": True, "target_commitish": "test",
                                         "assets": [{"name": k, "digest": "sha256:" + v}
                                                    for k, v in uploaded.items()]}]])
                if args[1:3] == ["release", "upload"]:
                    for path in args[4:-1]:
                        uploaded[path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
                return ""

            with patch.dict(os.environ, TAG="v1.2.3", GITHUB_SHA="test", GITHUB_REPOSITORY="test/repo",
                            RUNNER_TEMP=tmp), patch.object(subprocess, "check_output", side_effect=gh), \
                    patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 1)):
                previous = Path.cwd()
                try:
                    os.chdir(root)
                    runpy.run_path(str(ROOT / "scripts/release_publish.py"))
                finally:
                    os.chdir(previous)
            self.assertEqual(set(uploaded), names | {"SHA256SUMS.txt"})
            sums = (files / "SHA256SUMS.txt").read_text()
            for name in names:
                self.assertIn(f"{uploaded[name]}  {name}\n", sums)
            body = (root / "release-notes.md").read_text(encoding="utf-8")
            self.assertIn("v1.2.3/" + PORTABLE, body)
            self.assertIn("v1.2.3/WWMM-Remote-Setup.exe", body)
            self.assertNotIn(PORTABLE_PROOF, body)


if __name__ == "__main__":
    unittest.main()
