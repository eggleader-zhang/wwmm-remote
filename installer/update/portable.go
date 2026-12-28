package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"github.com/sigstore/sigstore-go/pkg/bundle"
)

const portableName = "WWMM-Remote-Portable.exe"
const portableProof = "WWMM-Remote-Portable.update.json"

// 便携版验证完整 EXE。独立证明保留清单原始字节，不对 JSON 重新序列化。
func readProof(stage string, portable bool) ([]byte, *bundle.Bundle, error) {
	if !portable {
		raw, err := os.ReadFile(filepath.Join(stage, "release.json"))
		if err != nil {
			return nil, nil, err
		}
		signed, err := bundle.LoadJSONFromPath(filepath.Join(stage, "release.sigstore.json"))
		return raw, signed, err
	}
	f, err := os.Open(filepath.Join(stage, portableProof))
	if err != nil {
		return nil, nil, err
	}
	defer f.Close()
	const limit = 2 << 20
	data, err := io.ReadAll(io.LimitReader(f, limit+1))
	var proof struct{ Manifest, Bundle []byte }
	if err != nil || len(data) > limit || json.Unmarshal(data, &proof) != nil || len(proof.Manifest) == 0 {
		return nil, nil, errors.New("便携版更新证明无效")
	}
	var signed bundle.Bundle
	if err := signed.UnmarshalJSON(proof.Bundle); err != nil {
		return nil, nil, fmt.Errorf("无法读取便携版发布签名: %w", err)
	}
	return proof.Manifest, &signed, nil
}

func checkLauncher(target, expected string) error {
	info, err := os.Lstat(target)
	if err != nil || !info.Mode().IsRegular() || !filepath.IsAbs(target) || !strings.EqualFold(filepath.Ext(target), ".exe") {
		return errors.New("请从原来的便携版 EXE 启动更新")
	}
	if info.Mode().Perm()&0222 == 0 {
		return errors.New("便携版原文件为只读，请移到可写位置后重新打开")
	}
	if sum, err := fileDigest(target); err != nil || sum != expected {
		return errors.New("便携版原文件已更改，已停止更新")
	}
	return nil
}

func checkTarget(target, launcherHash string) error {
	if launcherHash == "" {
		return checkDestination(target)
	}
	if err := checkLauncher(target, launcherHash); err != nil {
		return err
	}
	probe, err := os.MkdirTemp(filepath.Dir(target), ".wwmm-check-")
	if err != nil {
		return errors.New("便携版所在目录不可写，请将 EXE 移到可写目录后重新打开")
	}
	return os.Remove(probe)
}

func startPortable(target string) error {
	cmd := exec.Command(target)
	cmd.Dir = filepath.Dir(target)
	return cmd.Start()
}

// Windows 退出进程后可能短暂保留其映像锁。只对拒绝访问和共享冲突做有界重试，
// 每次替换前重新确认目标仍是预期文件，避免误写用户随后放入的新文件。
func swapLauncher(src, target, expected string) error {
	deadline := time.Now().Add(10 * time.Second)
	for {
		if err := checkLauncher(target, expected); err != nil {
			return err
		}
		err := os.Rename(src, target)
		if err == nil || time.Now().After(deadline) ||
			(!errors.Is(err, os.ErrPermission) && !errors.Is(err, syscall.Errno(32))) {
			return err
		}
		time.Sleep(200 * time.Millisecond)
	}
}

// 只替换启动时绑定的单个文件。下载缓存可以与 U 盘等目标位置位于不同卷。
func replacePortable(stage, target, oldHash, newHash string, verifyAndStart func(string) error) error {
	if err := checkLauncher(target, oldHash); err != nil {
		return err
	}
	dir, err := os.MkdirTemp(filepath.Dir(target), ".wwmm-portable-")
	if err != nil {
		return err
	}
	clean := true
	defer func() {
		if clean {
			os.RemoveAll(dir)
		}
	}()
	next, backup := filepath.Join(dir, "new.exe"), filepath.Join(dir, "previous.exe")
	if err = copyFile(filepath.Join(stage, portableName), next); err != nil {
		return err
	}
	if err = checkLauncher(next, newHash); err != nil {
		return errors.New("便携版复制后校验失败")
	}
	if err = copyFile(target, backup); err != nil {
		return err
	}
	if err = checkLauncher(backup, oldHash); err != nil {
		return err
	}
	// 同卷替换，原文件始终占据原路径。文件被占用或只读时不删除旧版。
	if err = swapLauncher(next, target, oldHash); err != nil {
		return err
	}
	if err = verifyAndStart(target); err != nil {
		if rollback := swapLauncher(backup, target, newHash); rollback != nil {
			clean = false
			return fmt.Errorf("恢复失败，旧版保存在 %s: %w", backup, rollback)
		}
		return err
	}
	return nil
}
