package main

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"math/big"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"
)

func TestIsAdhocCodesignOutput(t *testing.T) {
	tests := []struct {
		name string
		out  string
		want bool
	}{
		{"signature field", "Identifier=dev.wwmm.remote\nSignature=adhoc\nTeamIdentifier=not set", true},
		{"single flag", "CodeDirectory v=20400 size=258 flags=0x2(adhoc) hashes=3+2", true},
		{"multiple flags", "CodeDirectory v=20400 size=258 flags=0x20002(adhoc,linker-signed) hashes=3+2", true},
		{"standalone flags", "flags=0x10002(runtime,adhoc)", true},
		{"Developer ID", "CodeDirectory v=20500 size=306 flags=0x10000(runtime)\nAuthority=Developer ID Application: Example", false},
		{"personal certificate", "Signature size=1320\nAuthority=WWMM Personal Code Signing", false},
		{"adhoc in path", "Executable=/Applications/flags=0x2(adhoc)/WWMM Remote\nAuthority=WWMM Personal Code Signing", false},
		{"signature marker in multiline path", "Executable=/Applications/Example\nSignature=adhoc\n/WWMM Remote\nSignature size=1320", false},
		{"different flag", "CodeDirectory v=20400 flags=0x4(notadhoc)", false},
		{"empty", "", false},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := isAdhocCodesignOutput(tt.out); got != tt.want {
				t.Errorf("isAdhocCodesignOutput(%q) = %t，期望 %t", tt.out, got, tt.want)
			}
		})
	}
}

func TestIsPersonalLocalCert(t *testing.T) {
	if isPersonalLocalCert(nil) {
		t.Fatal("空证书不应被识别为个人证书")
	}
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	otherKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	personal := pkix.Name{CommonName: "WWMM Personal Code Signing"}
	now := time.Now()
	tests := []struct {
		name    string
		subject pkix.Name
		issuer  pkix.Name
		signer  *ecdsa.PrivateKey
		want    bool
	}{
		{"self signed", personal, personal, key, true},
		{"Apple issuer organization", personal, pkix.Name{Organization: []string{"Apple Inc."}}, key, false},
		{"Developer ID issuer", personal, pkix.Name{CommonName: "Developer ID Certification Authority"}, key, false},
		{"Apple issuer", personal, pkix.Name{CommonName: "Apple Worldwide Developer Relations Certification Authority"}, key, false},
		{"Developer ID subject", pkix.Name{CommonName: "Developer ID Application: Example"}, personal, key, false},
		{"Apple subject", pkix.Name{CommonName: "Apple Development: Example"}, personal, key, false},
		{"third-party issuer", personal, pkix.Name{CommonName: "Example Code Signing CA"}, otherKey, false},
		{"same issuer name with another key", personal, personal, otherKey, false},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			leaf := &x509.Certificate{
				SerialNumber:          big.NewInt(1),
				Subject:               tt.subject,
				NotBefore:             now.Add(-time.Hour),
				NotAfter:              now.Add(time.Hour),
				BasicConstraintsValid: true,
				KeyUsage:              x509.KeyUsageDigitalSignature,
				ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageCodeSigning},
			}
			der, err := x509.CreateCertificate(rand.Reader, leaf, &x509.Certificate{Subject: tt.issuer}, &key.PublicKey, tt.signer)
			if err != nil {
				t.Fatal(err)
			}
			cert, err := x509.ParseCertificate(der)
			if err != nil {
				t.Fatal(err)
			}
			if got := isPersonalLocalCert(cert); got != tt.want {
				t.Errorf("isPersonalLocalCert() = %t，期望 %t", got, tt.want)
			}
		})
	}
}

func TestFindMatchingIdentity(t *testing.T) {
	const personal = "0123456789ABCDEF0123456789ABCDEF01234567"
	const other = "ABCDEF0123456789ABCDEF0123456789ABCDEF01"
	const valid = `  1) ` + other + ` "Another Code Signing Certificate"
  2) ` + personal + ` "WWMM Personal Code Signing"
     2 valid identities found`
	tests := []struct {
		name string
		out  string
		sha1 string
		want bool
	}{
		{"multiple identities", valid, personal, true},
		{"lowercase input", valid, strings.ToLower(personal), true},
		{"lowercase output", strings.Replace(valid, personal, strings.ToLower(personal), 1), personal, true},
		{"no match", valid, strings.Repeat("F", 40), false},
		{"partial fingerprint", valid, personal[:39], false},
		{"overlong fingerprint", `  1) ` + personal + `0 "WWMM Personal Code Signing"`, personal, false},
		{"no valid identities", "     0 valid identities found\n", personal, false},
		{"invalid identity", `  1) ` + personal + ` "WWMM Personal Code Signing" (CSSMERR_TP_NOT_TRUSTED)`, personal, false},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := findMatchingIdentity(tt.out, tt.sha1); got != tt.want {
				t.Errorf("findMatchingIdentity(%q, %q) = %t，期望 %t", tt.out, tt.sha1, got, tt.want)
			}
		})
	}
}

func TestCollectBundleSignTargets(t *testing.T) {
	app := filepath.Join(t.TempDir(), "WWMM Remote.app")
	for _, rel := range []string{
		"Contents/Frameworks/vendor/libignored.dylib",
		"Contents/Frameworks/vendor/Custom.framework/Custom",
		"Contents/Frameworks/QtCore.framework/Versions/A/Nested.framework/Nested",
		"Contents/Frameworks/QtCore.framework/Versions/A/libinternal.dylib",
		"Contents/Frameworks/archive.dylib/readme.txt",
		"Contents/Frameworks/libcustom.dylib",
		"Contents/PlugIns/styles/libqmacstyle.dylib",
		"Contents/PlugIns/styles/readme.txt",
		"Contents/PlugIns/platforms/libqcocoa.dylib",
		"Contents/PlugIns/platforms-extra.dylib",
		"Contents/Helpers/wwmm-update",
		"Contents/Helpers/wwmm-network",
	} {
		path := filepath.Join(app, rel)
		if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(path, nil, 0600); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.Symlink("libcustom.dylib", filepath.Join(app, "Contents/Frameworks/liblink.dylib")); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink("libqcocoa.dylib", filepath.Join(app, "Contents/PlugIns/platforms/libalias.dylib")); err != nil {
		t.Fatal(err)
	}

	want := []string{
		filepath.Join(app, "Contents/Helpers/wwmm-update"),
		filepath.Join(app, "Contents/Helpers/wwmm-network"),
		filepath.Join(app, "Contents/PlugIns/platforms-extra.dylib"),
		filepath.Join(app, "Contents/PlugIns/platforms/libqcocoa.dylib"),
		filepath.Join(app, "Contents/PlugIns/styles/libqmacstyle.dylib"),
		filepath.Join(app, "Contents/Frameworks/QtCore.framework"),
		filepath.Join(app, "Contents/Frameworks/libcustom.dylib"),
		filepath.Join(app, "Contents/Frameworks/liblink.dylib"),
		filepath.Join(app, "Contents/Frameworks/vendor/Custom.framework"),
		app,
	}
	got, err := collectBundleSignTargets(app)
	if err != nil {
		t.Fatal(err)
	}
	if !slices.Equal(got, want) {
		t.Errorf("签名目标顺序不符\n实际 %q\n期望 %q", got, want)
	}
}

func TestCollectBundleSignTargetsWithoutNestedCode(t *testing.T) {
	app := filepath.Join(t.TempDir(), "WWMM Remote.app")
	if err := os.Mkdir(app, 0700); err != nil {
		t.Fatal(err)
	}
	got, err := collectBundleSignTargets(app)
	if err != nil {
		t.Fatal(err)
	}
	if !slices.Equal(got, []string{app}) {
		t.Errorf("没有嵌套代码时只应签名 %q，实际目标为 %q", app, got)
	}
}
