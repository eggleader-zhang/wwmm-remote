package portable

import (
	"archive/zip"
	"bytes"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
)

const App = "WWMM Remote.exe"

// 只写入本次新建的目录，不复用上次异常退出后可能被改动的 DLL。
func Extract(data []byte, dir string) error {
	z, err := zip.NewReader(bytes.NewReader(data), int64(len(data)))
	if err != nil {
		return err
	}
	root, err := os.OpenRoot(dir)
	if err != nil {
		return err
	}
	defer root.Close()
	const limit = 1 << 30
	remaining := uint64(limit)
	for _, f := range z.File {
		name, err := filepath.Localize(f.Name)
		if err != nil || name == "." || strings.ContainsAny(f.Name, "\\:") ||
			!f.Mode().IsRegular() || f.UncompressedSize64 > remaining {
			return errors.New("便携版包含无效文件")
		}
		remaining -= f.UncompressedSize64
		if err = root.MkdirAll(filepath.Dir(name), 0700); err != nil {
			return err
		}
		if err = extractFile(root, name, f); err != nil {
			return err
		}
	}
	for _, name := range []string{App, "wwmm-update.exe", "wwmm-network.exe", "plugins/platforms/qwindows.dll"} {
		if info, err := root.Stat(name); err != nil || !info.Mode().IsRegular() || info.Size() == 0 {
			return errors.New("便携版缺少 " + name)
		}
	}
	return nil
}

func extractFile(root *os.Root, name string, file *zip.File) error {
	in, err := file.Open()
	if err != nil {
		return err
	}
	defer in.Close()
	out, err := root.OpenFile(name, os.O_CREATE|os.O_WRONLY|os.O_EXCL, 0600)
	if err != nil {
		return err
	}
	// 读到 EOF 以检查 ZIP 的长度和 CRC。
	_, err = io.Copy(out, in)
	if closeErr := out.Close(); err == nil {
		err = closeErr
	}
	return err
}
