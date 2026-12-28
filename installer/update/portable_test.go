package main

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

func putFile(t *testing.T, path, data string) string {
	t.Helper()
	if err := os.WriteFile(path, []byte(data), 0600); err != nil {
		t.Fatal(err)
	}
	sum, err := fileDigest(path)
	if err != nil {
		t.Fatal(err)
	}
	return sum
}

func TestSeparateWindowsPayloads(t *testing.T) {
	stage := t.TempDir()
	r := release{Product: "dev.wwmm.remote", Version: "3.5.0", Build: 50, Platform: runtime.GOOS}
	r.SHA256 = putFile(t, filepath.Join(stage, payloadName), "安装包")
	r.PortableSHA256 = putFile(t, filepath.Join(stage, portableName), "便携版")
	for _, portable := range []bool{true, false} {
		if err := checkPayload(stage, 49, r, portable); err != nil {
			t.Fatal(err)
		}
		if checkPayload(stage, 50, r, portable) == nil || checkPayload(stage, 51, r, portable) == nil {
			t.Fatal("接受了相同或更早的构建")
		}
	}
	bad := r
	bad.PortableSHA256 = r.SHA256
	if checkPayload(stage, 49, bad, true) == nil {
		t.Fatal("用安装版的摘要接受了便携版")
	}
	putFile(t, filepath.Join(stage, portableName), "被篡改")
	if checkPayload(stage, 49, r, true) == nil || checkPayload(stage, 49, r, false) != nil {
		t.Fatal("便携版内容变更不能影响安装版校验")
	}
	for _, proof := range []string{"{}", "invalid", strings.Repeat(" ", (2<<20)+1)} {
		putFile(t, filepath.Join(stage, portableProof), proof)
		if _, _, err := readProof(stage, true); err == nil {
			t.Fatal("未拒绝无效证明")
		}
	}
}

func TestPortableReplacement(t *testing.T) {
	for _, mode := range []string{"success", "rollback", "changed-source", "changed-target", "readonly"} {
		t.Run(mode, func(t *testing.T) {
			stage, dir := t.TempDir(), t.TempDir()
			target := filepath.Join(dir, "我的 远程协助 (1).EXE")
			next := filepath.Join(stage, portableName)
			oldHash := putFile(t, target, "原入口")
			newHash := putFile(t, next, "新入口")
			other := filepath.Join(dir, "WWMM-Remote-Setup.exe")
			putFile(t, other, "不要修改")
			expected := "原入口"
			switch mode {
			case "success":
				expected = "新入口"
			case "changed-source":
				putFile(t, next, "其他下载")
			case "changed-target":
				expected = "用户更换的文件"
				putFile(t, target, expected)
			case "readonly":
				if err := os.Chmod(target, 0400); err != nil {
					t.Fatal(err)
				}
				defer os.Chmod(target, 0600)
			}
			called := false
			err := replacePortable(stage, target, oldHash, newHash, func(exe string) error {
				called = true
				if exe != target || checkLauncher(exe, newHash) != nil {
					t.Fatal("启动位置或内容错误")
				}
				if mode == "rollback" {
					return errors.New("模拟启动失败")
				}
				return nil
			})
			if (err == nil) != (mode == "success") || called != (mode == "success" || mode == "rollback") {
				t.Fatalf("替换结果错误 %v, 启动=%v", err, called)
			}
			for path, want := range map[string]string{target: expected, other: "不要修改"} {
				if data, err := os.ReadFile(path); err != nil || string(data) != want {
					t.Fatalf("文件内容错误 %s: %v", path, err)
				}
			}
			if entries, err := os.ReadDir(dir); err != nil || len(entries) != 2 {
				t.Fatal("遗留更新临时文件")
			}
		})
	}
}

// 本地 Windows 验收时可指定真实单文件包，验证中文路径下启动和错误版本回滚。
func TestWindowsPortableStartup(t *testing.T) {
	exe := os.Getenv("WWMM_TEST_PORTABLE")
	if runtime.GOOS != "windows" || exe == "" {
		t.Skip("需要指定 Windows 单文件包")
	}
	base := t.TempDir()
	t.Setenv("LOCALAPPDATA", base)
	dir, stage := t.TempDir(), t.TempDir()
	target := filepath.Join(dir, "远程 协助.exe")
	oldHash := putFile(t, target, "原版占位")
	if err := copyFile(exe, filepath.Join(stage, portableName)); err != nil {
		t.Fatal(err)
	}
	newHash, err := fileDigest(exe)
	if err != nil {
		t.Fatal(err)
	}
	var r release
	if err := json.Unmarshal([]byte(os.Getenv("WWMM_TEST_RELEASE")), &r); err != nil {
		t.Fatal(err)
	}
	swap := func(want release) error {
		return replacePortable(stage, target, oldHash, newHash, func(path string) error {
			return checkStartup(path, want, true)
		})
	}
	wrong := r
	wrong.Build++
	if err := swap(wrong); err == nil || checkLauncher(target, oldHash) != nil {
		t.Fatalf("版本不符时未回滚 %v", err)
	}
	if err := swap(r); err != nil || checkLauncher(target, newHash) != nil {
		t.Fatalf("便携版启动失败 %v", err)
	}
	runtimeDir := filepath.Join(base, "WWMM Portable", "WWMM Remote")
	if entries, err := os.ReadDir(runtimeDir); err != nil || len(entries) > 0 {
		t.Errorf("退出后未清理运行目录 %v %v", entries, err)
	}
	// Windows 可能在探测进程退出后延迟释放映像。
	for deadline := time.Now().Add(10 * time.Second); time.Now().Before(deadline); {
		if err := os.Remove(target); err == nil {
			break
		}
		time.Sleep(200 * time.Millisecond)
	}
}
