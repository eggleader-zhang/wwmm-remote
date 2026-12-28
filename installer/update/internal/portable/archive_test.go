package portable

import (
	"archive/zip"
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func archive(t *testing.T, names ...string) []byte {
	t.Helper()
	var buf bytes.Buffer
	z := zip.NewWriter(&buf)
	for _, n := range names {
		f, err := z.Create(n)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := f.Write([]byte("data")); err != nil {
			t.Fatal(err)
		}
	}
	if err := z.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func TestExtractRuntime(t *testing.T) {
	files := []string{App, "wwmm-update.exe", "wwmm-network.exe", "plugins/platforms/qwindows.dll", "语言/中文.txt"}
	dir := t.TempDir()
	zipData := archive(t, files...)
	if err := Extract(zipData, dir); err != nil {
		t.Fatal(err)
	}
	for _, name := range files {
		b, err := os.ReadFile(filepath.Join(dir, name))
		if err != nil || string(b) != "data" {
			t.Fatalf("提取失败 %s: %v", name, err)
		}
	}
	if Extract(zipData, dir) == nil || Extract(archive(t, files[:3]...), t.TempDir()) == nil {
		t.Fatal("不得覆盖已有组件或接受缺少平台插件的包")
	}
	for _, bad := range []string{"../outside", "/absolute", "C:/absolute", "child/../outside", "file:stream", "a\\b"} {
		if Extract(archive(t, append(files, bad)...), t.TempDir()) == nil {
			t.Errorf("接受了无效路径 %q", bad)
		}
	}
}
