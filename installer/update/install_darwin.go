package main

import (
	"bytes"
	"crypto/sha1"
	"crypto/x509"
	"encoding/hex"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"time"

	"golang.org/x/sys/unix"
)

const payloadName = appName + ".app"

func unpack(src, stage string) error {
	image := filepath.Join(stage, "source.dmg")
	if e := copyFile(src, image); e != nil {
		return e
	}
	defer os.Remove(image)
	mount := filepath.Join(stage, "volume")
	if e := os.Mkdir(mount, 0700); e != nil {
		return e
	}
	defer os.Remove(mount)
	if out, e := exec.Command("/usr/bin/hdiutil", "attach", "-readonly", "-nobrowse", "-noautoopen", "-mountpoint", mount, image).CombinedOutput(); e != nil {
		return fmt.Errorf("无法打开磁盘映像: %s %w", out, e)
	}
	defer func() {
		if exec.Command("/usr/bin/hdiutil", "detach", mount).Run() != nil {
			exec.Command("/usr/bin/hdiutil", "detach", "-force", mount).Run()
		}
	}()
	// Only regular metadata and a real application directory are accepted at the mount root.
	for _, n := range []string{"release.json", "release.sigstore.json"} {
		p := filepath.Join(mount, "."+n)
		i, e := os.Lstat(p)
		if e != nil || !i.Mode().IsRegular() || i.Size() > 1<<20 {
			return errors.New("磁盘映像缺少发布签名")
		}
		if e = copyFile(p, filepath.Join(stage, n)); e != nil {
			return e
		}
	}
	app := filepath.Join(mount, payloadName)
	i, e := os.Lstat(app)
	if e != nil || !i.IsDir() {
		return errors.New("缺少应用程序")
	}
	return exec.Command("/usr/bin/ditto", app, filepath.Join(stage, payloadName)).Run()
}
func checkDestination(target string) error {
	if !filepath.IsAbs(target) || !strings.HasSuffix(target, ".app") {
		return errors.New("请从已安装的应用程序启动更新")
	}
	st, err := os.Lstat(target)
	if err != nil || !st.IsDir() {
		return errors.New("无效的应用程序目录")
	}
	id, err := exec.Command("/usr/bin/plutil", "-extract", "CFBundleIdentifier", "raw", "-o", "-", filepath.Join(target, "Contents/Info.plist")).Output()
	if err != nil || strings.TrimSpace(string(id)) != "dev.wwmm.remote" {
		return errors.New("目标应用不是 WWMM Remote")
	}
	dir, e := os.MkdirTemp(filepath.Dir(target), ".wwmm-check-")
	if e != nil {
		return errors.New("此位置不可写。请从磁盘映像将应用拖入可写的「应用程序」目录")
	}
	return os.Remove(dir)
}
func waitExit(pid int, timeout time.Duration) error {
	end := time.Now().Add(timeout)
	for time.Now().Before(end) {
		if errors.Is(unix.Kill(pid, 0), unix.ESRCH) {
			return nil
		}
		time.Sleep(100 * time.Millisecond)
	}
	return errors.New("等待应用退出超时")
}
func reopen(target string) error { return exec.Command("/usr/bin/open", "-n", target).Run() }
func install(stage, target string, r release, restart bool) error {
	parent, e := os.MkdirTemp(filepath.Dir(target), ".wwmm-install-")
	if e != nil {
		return e
	}
	next := filepath.Join(parent, payloadName)
	clean := true
	defer func() {
		if clean {
			os.RemoveAll(parent)
		}
	}()
	if e = exec.Command("/usr/bin/ditto", filepath.Join(stage, payloadName), next).Run(); e != nil {
		return e
	}
	h, e := digest(next)
	if e != nil || h != r.SHA256 {
		return errors.New("应用复制校验失败")
	}
	if e = exec.Command("/usr/bin/codesign", "--verify", "--deep", "--strict", next).Run(); e != nil {
		return errors.New("应用代码签名无效")
	}
	if e = preserveLocalSigning(next, target); e != nil {
		return e
	}
	bin := func(app string) string { return filepath.Join(app, "Contents/MacOS", appName) }
	if e = smoke(bin(next), r); e != nil {
		return e
	}
	if e = unix.RenamexNp(next, target, unix.RENAME_SWAP); e != nil {
		return e
	}
	if e = smoke(bin(target), r); e == nil && restart {
		e = reopen(target)
	}
	if e != nil {
		if rollback := unix.RenamexNp(next, target, unix.RENAME_SWAP); rollback != nil {
			clean = false
			return fmt.Errorf("恢复失败，旧版保存在 %s: %w", next, rollback)
		}
		return e
	}
	return nil
}

func preserveLocalSigning(next, target string) error {
	out, err := exec.Command("/usr/bin/codesign", "-dvvv", next).CombinedOutput()
	if err != nil || !isAdhocCodesignOutput(string(out)) {
		return nil
	}
	out, err = exec.Command("/usr/bin/codesign", "-dvvv", target).CombinedOutput()
	if err != nil || isAdhocCodesignOutput(string(out)) {
		return nil
	}

	dir, err := os.MkdirTemp("", "wwmm-cert-")
	if err != nil {
		return nil
	}
	defer os.RemoveAll(dir)
	prefix := filepath.Join(dir, "cert")
	if err := exec.Command("/usr/bin/codesign", "-d", "--extract-certificates="+prefix, target).Run(); err != nil {
		return nil
	}
	der, err := os.ReadFile(prefix + "0")
	if err != nil {
		return nil
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil || !isPersonalLocalCert(cert) {
		return nil
	}

	// 钥匙串使用叶证书 DER 的 SHA-1 指纹标识签名身份。
	fingerprint := sha1.Sum(der)
	sha1Hex := strings.ToUpper(hex.EncodeToString(fingerprint[:]))
	out, err = exec.Command("/usr/bin/security", "find-identity", "-v", "-p", "codesigning").Output()
	if err != nil || !findMatchingIdentity(string(out), sha1Hex) {
		return nil
	}

	exec.Command("/usr/bin/xattr", "-dr", "com.apple.quarantine", next).Run()
	items, err := collectBundleSignTargets(next)
	if err != nil {
		return fmt.Errorf("无法收集 %q 的签名目标（%w）", next, err)
	}
	for _, item := range items {
		if out, err := exec.Command("/usr/bin/codesign", "--force", "--sign", sha1Hex, "--timestamp=none", item).CombinedOutput(); err != nil {
			return fmt.Errorf("使用本机证书签名 %q 失败（%w）\n%s", item, err, strings.TrimSpace(string(out)))
		}
	}
	if out, err := exec.Command("/usr/bin/codesign", "--verify", "--deep", "--strict", next).CombinedOutput(); err != nil {
		return fmt.Errorf("重新签名后 %q 的签名校验失败（%w）\n%s", next, err, strings.TrimSpace(string(out)))
	}
	return nil
}

var adhocCodesignFlags = regexp.MustCompile(`(?:^|[ \t])flags=0x[0-9a-fA-F]+\((?:[^)]*,[ \t]*)?adhoc(?:[ \t]*,[^)]*)?\)`)

func isAdhocCodesignOutput(out string) bool {
	adhoc := false
	for _, line := range strings.Split(out, "\n") {
		line = strings.TrimSpace(line)
		if strings.HasPrefix(line, "Authority=") || strings.HasPrefix(line, "Signature size=") {
			return false
		}
		if line == "Signature=adhoc" {
			adhoc = true
		}
		if (strings.HasPrefix(line, "CodeDirectory ") || strings.HasPrefix(line, "flags=")) && adhocCodesignFlags.MatchString(line) {
			adhoc = true
		}
	}
	return adhoc
}

func isPersonalLocalCert(cert *x509.Certificate) bool {
	if cert == nil {
		return false
	}
	for _, org := range cert.Issuer.Organization {
		if strings.Contains(strings.ToLower(org), "apple inc.") {
			return false
		}
	}
	issuer := strings.ToLower(cert.Issuer.CommonName)
	subject := strings.ToLower(cert.Subject.CommonName)
	if strings.Contains(issuer, "apple") || strings.Contains(issuer, "developer id") ||
		strings.HasPrefix(subject, "developer id ") || strings.HasPrefix(subject, "apple ") {
		return false
	}
	// 个人自签叶证书可以没有 CA 权限，因此直接用其公钥验证证书签名。
	return bytes.Equal(cert.RawIssuer, cert.RawSubject) &&
		cert.CheckSignature(cert.SignatureAlgorithm, cert.RawTBSCertificate, cert.Signature) == nil
}

var codeSigningIdentity = regexp.MustCompile(`(?m)^[ \t]*[0-9]+\)[ \t]+([0-9A-Fa-f]{40})[ \t]+"[^\r\n]+"[ \t]*\r?$`)

func findMatchingIdentity(out, sha1Hex string) bool {
	for _, match := range codeSigningIdentity.FindAllStringSubmatch(out, -1) {
		if strings.EqualFold(match[1], sha1Hex) {
			return true
		}
	}
	return false
}

func collectBundleSignTargets(appPath string) ([]string, error) {
	contents := filepath.Join(appPath, "Contents")
	var targets []string
	for _, name := range []string{"wwmm-update", "wwmm-network"} {
		helper := filepath.Join(contents, "Helpers", name)
		if info, err := os.Lstat(helper); err == nil {
			if !info.Mode().IsRegular() {
				return nil, fmt.Errorf("辅助进程文件类型无效：%s", name)
			}
			targets = append(targets, helper)
		} else if !errors.Is(err, fs.ErrNotExist) {
			return nil, err
		}
	}

	plugins := filepath.Join(contents, "PlugIns")
	start := len(targets)
	if err := filepath.WalkDir(plugins, func(path string, entry fs.DirEntry, err error) error {
		if err != nil {
			if path == plugins && errors.Is(err, fs.ErrNotExist) {
				return nil
			}
			return err
		}
		if entry.Type().IsRegular() && strings.HasSuffix(entry.Name(), ".dylib") {
			targets = append(targets, path)
		}
		return nil
	}); err != nil {
		return nil, err
	}
	sort.Strings(targets[start:])

	frameworks := filepath.Join(contents, "Frameworks")
	start = len(targets)
	if err := filepath.WalkDir(frameworks, func(path string, entry fs.DirEntry, err error) error {
		if err != nil {
			if path == frameworks && errors.Is(err, fs.ErrNotExist) {
				return nil
			}
			return err
		}
		if entry.IsDir() && strings.HasSuffix(entry.Name(), ".framework") {
			targets = append(targets, path)
			return fs.SkipDir
		}
		if !entry.IsDir() && strings.HasSuffix(entry.Name(), ".dylib") && filepath.Dir(path) == frameworks {
			targets = append(targets, path)
		}
		return nil
	}); err != nil {
		return nil, err
	}
	sort.Strings(targets[start:])
	return append(targets, appPath), nil
}
