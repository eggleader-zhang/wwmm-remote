// Windows 单文件入口。资源中只含普通用户可运行的客户端和依赖。
package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"time"

	"github.com/eggleader-zhang/wwmm-remote/installer/update/internal/portable"
	"golang.org/x/sys/windows"
)

// Windows 可能在子进程退出后短暂占用 EXE 和 DLL，只重试本次创建的目录。
func cleanRuntime(dir string) {
	original, err := os.Lstat(dir)
	if err != nil {
		return
	}
	for attempt := 0; attempt < 30; attempt++ {
		current, err := os.Lstat(dir)
		if err != nil || !os.SameFile(original, current) || os.RemoveAll(dir) == nil {
			return
		}
		time.Sleep(200 * time.Millisecond)
	}
}

func launch() error {
	self, err := os.Executable()
	if err != nil {
		return err
	}
	resource, err := windows.FindResource(0, windows.ResourceID(204), windows.RT_RCDATA)
	if err != nil {
		return err
	}
	data, err := windows.LoadResourceData(0, resource)
	if err != nil {
		return err
	}
	base, err := os.UserCacheDir()
	if err != nil {
		return err
	}
	base = filepath.Join(base, "WWMM Portable", "WWMM Remote")
	if err = os.MkdirAll(base, 0700); err != nil {
		return err
	}
	// 通常保持相同的程序路径，以便 Windows 复用防火墙规则。多次点击不争用现有文件。
	dir := filepath.Join(base, "runtime")
	if err = os.Mkdir(dir, 0700); errors.Is(err, os.ErrExist) {
		dir, err = os.MkdirTemp(base, "runtime-")
	}
	if err != nil {
		return err
	}
	defer cleanRuntime(dir)
	if err = portable.Extract(data, dir); err != nil {
		return err
	}
	// 绑定外层原文件及进程，更新器须等本进程完成清理才能替换它。
	file, err := os.Open(self)
	if err != nil {
		return err
	}
	h := sha256.New()
	_, err = io.Copy(h, file)
	file.Close()
	if err != nil {
		return err
	}
	marker, err := json.Marshal(struct {
		Path   string
		PID    int
		SHA256 string
	}{self, os.Getpid(), hex.EncodeToString(h.Sum(nil))})
	if err != nil {
		return err
	}
	if err = os.WriteFile(filepath.Join(dir, "wwmm-portable.json"), marker, 0600); err != nil {
		return err
	}
	cmd := exec.Command(filepath.Join(dir, portable.App), os.Args[1:]...)
	cmd.Dir = dir
	cmd.Stdout, cmd.Stderr = os.Stdout, os.Stderr
	return cmd.Run()
}

func main() {
	if err := launch(); err != nil {
		var exit *exec.ExitError
		if errors.As(err, &exit) {
			os.Exit(exit.ExitCode())
		}
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
