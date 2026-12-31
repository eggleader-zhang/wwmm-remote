"""单元测试：验证 scripts/xcode_sync_ios_network.py 的配置解析、优先级与缓存完整性校验。"""

import base64
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock


SCRIPT_PATH = Path(__file__).resolve().parents[1] / "scripts" / "xcode_sync_ios_network.py"
SPEC = importlib.util.spec_from_file_location("xcode_sync_ios_network", SCRIPT_PATH)
assert SPEC and SPEC.loader
SYNC = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(SYNC)

BUILD_SCRIPT_PATH = Path(__file__).resolve().parents[1] / "scripts" / "build_ios_deps.py"
BUILD_SPEC = importlib.util.spec_from_file_location("build_ios_deps", BUILD_SCRIPT_PATH)
assert BUILD_SPEC and BUILD_SPEC.loader
BUILD_DEPS = importlib.util.module_from_spec(BUILD_SPEC)
BUILD_SPEC.loader.exec_module(BUILD_DEPS)


class XcodeSyncIosNetworkTest(unittest.TestCase):
    def test_parse_xcconfig_strips_trailing_comment_and_respects_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "LocalCloud.xcconfig"
            cfg.write_text(
                "\n".join([
                    "// comment",
                    "WWMM_CLOUD_ENDPOINT[config=Debug] = https://debug.example.com:8443 // dev server",
                    "WWMM_CLOUD_ENDPOINT[config=Release] = https:/$()/release.example.com:443 // prod",
                    "WWMM_CLOUD_CA_FILE = ~/certs/ca.crt // local ca",
                ]),
                encoding="utf-8",
            )
            debug_cfg = SYNC.parse_xcconfig_file(cfg, configuration="Debug")
            self.assertEqual(debug_cfg["WWMM_CLOUD_ENDPOINT"], "https://debug.example.com:8443")
            self.assertEqual(debug_cfg["WWMM_CLOUD_CA_FILE"], "~/certs/ca.crt")

            release_cfg = SYNC.parse_xcconfig_file(cfg, configuration="Release")
            self.assertEqual(release_cfg["WWMM_CLOUD_ENDPOINT"], "https://release.example.com:443")

    def test_env_ca_file_overrides_file_ca_b64(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "LocalCloud.xcconfig"
            cfg.write_text(
                "WWMM_CLOUD_ENDPOINT = https://example.com:443\nWWMM_CLOUD_CA_B64 = FILE_CA_B64\n",
                encoding="utf-8",
            )
            endpoint, ca_file, ca_b64 = SYNC.resolve_cloud_config(
                {"WWMM_CLOUD_CA_FILE": "/tmp/env-ca.crt"},
                cfg,
            )
            self.assertEqual(endpoint, "https://example.com:443")
            self.assertEqual(ca_file, "/tmp/env-ca.crt")
            self.assertEqual(ca_b64, "")

    def test_xcframework_outputs_exist_checks_headers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "WwmmNetwork.xcframework"
            (root / "Info.plist").parent.mkdir(parents=True, exist_ok=True)
            (root / "Info.plist").write_text("ok", encoding="utf-8")
            for slice_id in ("ios-arm64", "ios-arm64-simulator"):
                sdir = root / slice_id
                hdir = sdir / "Headers" / "WwmmNetwork"
                hdir.mkdir(parents=True, exist_ok=True)
                (sdir / "libWwmmNetwork.a").write_bytes(b"a")
                (hdir / "wwmm_network_bridge.h").write_text("// header\n", encoding="utf-8")
                (hdir / "module.modulemap").write_text("module WwmmNetwork {}\n", encoding="utf-8")
            self.assertTrue(SYNC.xcframework_outputs_exist(root))
            (root / "ios-arm64" / "Headers" / "WwmmNetwork" / "module.modulemap").unlink()
            self.assertFalse(SYNC.xcframework_outputs_exist(root))

    def test_load_ca_b64_rejects_invalid_base64_and_empty(self):
        with self.assertRaises(FileNotFoundError):
            SYNC.load_ca_b64("", "not!valid!base64@@@")
        valid = base64.b64encode(b"dummy-ca-pem").decode("ascii")
        loaded, resolved = SYNC.load_ca_b64("", f"  {valid}\n")
        self.assertEqual(loaded, valid)
        self.assertIsNone(resolved)

    def test_build_go_ldflags_validation(self):
        valid_b64 = base64.b64encode(b"test-ca").decode("ascii")
        with mock.patch.dict(os.environ, {
            "WWMM_CLOUD_ENDPOINT": "https://example.com:8443",
            "WWMM_CLOUD_CA_B64": valid_b64,
        }, clear=False):
            flags = BUILD_DEPS.build_go_ldflags()
            self.assertIn("builtInEndpoint=https://example.com:8443", flags)
            self.assertIn(f"builtInCAB64={valid_b64}", flags)

        with mock.patch.dict(os.environ, {
            "WWMM_CLOUD_ENDPOINT": "https://example.com:8443 -X evil=1",
            "WWMM_CLOUD_CA_B64": "",
            "WWMM_CLOUD_CA_FILE": "",
        }, clear=False):
            with self.assertRaises(ValueError):
                BUILD_DEPS.build_go_ldflags()

        with mock.patch.dict(os.environ, {
            "WWMM_CLOUD_ENDPOINT": 'https://example.com:8443"bad',
            "WWMM_CLOUD_CA_B64": "",
            "WWMM_CLOUD_CA_FILE": "",
        }, clear=False):
            with self.assertRaises(ValueError):
                BUILD_DEPS.build_go_ldflags()

        with mock.patch.dict(os.environ, {
            "WWMM_CLOUD_ENDPOINT": "ftp://example.com:21",
            "WWMM_CLOUD_CA_B64": "",
            "WWMM_CLOUD_CA_FILE": "",
        }, clear=False):
            with self.assertRaises(ValueError):
                BUILD_DEPS.build_go_ldflags()

        with mock.patch.dict(os.environ, {
            "WWMM_CLOUD_ENDPOINT": "https://example.com:8443",
            "WWMM_CLOUD_CA_B64": "%%%bad%%%",
            "WWMM_CLOUD_CA_FILE": "",
        }, clear=False):
            with self.assertRaises(ValueError):
                BUILD_DEPS.build_go_ldflags()

    def test_unsupported_xcconfig_condition_ignored(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "LocalCloud.xcconfig"
            cfg.write_text(
                "\n".join([
                    "WWMM_CLOUD_ENDPOINT = https://default.example.com:443",
                    "WWMM_CLOUD_ENDPOINT[sdk=iphonesimulator*] = https://sim-only.example.com:443",
                ]),
                encoding="utf-8",
            )
            parsed = SYNC.parse_xcconfig_file(cfg, configuration="Debug")
            self.assertEqual(parsed["WWMM_CLOUD_ENDPOINT"], "https://default.example.com:443")


if __name__ == "__main__":
    unittest.main()
