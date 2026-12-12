#!/usr/bin/env bash
set -euo pipefail

APP_PATH="/Applications/WWMM Remote.app"
CERT_NAME="WWMM Personal Code Signing"
EXPORT_PATH=""

usage() {
    cat <<'EOF'
用法：macos-local-sign.sh [--app <路径>] [--name <证书名称>] [--export <文件.p12>]

为本机安装的 WWMM Remote 创建或复用个人代码签名证书并重新签名。

  --app <路径>          应用路径，默认为 /Applications/WWMM Remote.app
  --name <证书名称>     证书名称，默认为 WWMM Personal Code Signing
  --export <文件.p12>   备份新建的证书和私钥。复用已有证书时显示手动导出步骤
  -h, --help            显示此帮助
EOF
}

fail() {
    printf '错误：%s\n' "$1" >&2
    exit 1
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --app|--name|--export)
            [[ $# -ge 2 && -n "$2" ]] || fail "参数 $1 需要一个值。请运行 --help 查看用法。"
            case "$1" in
                --app) APP_PATH="$2" ;;
                --name) CERT_NAME="$2" ;;
                --export) EXPORT_PATH="$2" ;;
            esac
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *) fail "未知参数 $1。请运行 --help 查看用法。" ;;
    esac
done

[[ "$(uname -s)" == Darwin ]] || fail "请在 macOS 上运行此脚本。"
for tool in openssl security codesign xattr mktemp find sort cat rm; do
    command -v "$tool" >/dev/null 2>&1 || fail "找不到所需命令 $tool。"
done

APP_PATH="${APP_PATH%/}"
if [[ "$APP_PATH" != /* ]]; then
    APP_PATH="$PWD/$APP_PATH"
fi
[[ "$APP_PATH" == *.app && -d "$APP_PATH" ]] || fail "应用目录无效或不存在：$APP_PATH"

LOGIN_KEYCHAIN="$HOME/Library/Keychains/login.keychain-db"
if [[ ! -f "$LOGIN_KEYCHAIN" ]]; then
    LOGIN_KEYCHAIN=$(security default-keychain -d user) || fail "无法获取用户登录钥匙串。"
    LOGIN_KEYCHAIN="${LOGIN_KEYCHAIN#*\"}"
    LOGIN_KEYCHAIN="${LOGIN_KEYCHAIN%\"*}"
    [[ -f "$LOGIN_KEYCHAIN" ]] || fail "找不到用户登录钥匙串。"
fi

find_identity() {
    local output line
    local pattern='^[[:blank:]]*[0-9]+\)[[:blank:]]+([0-9A-Fa-f]{40})[[:blank:]]+"(.+)"[[:space:]]*$'
    output=$(security find-identity -v -p codesigning "$LOGIN_KEYCHAIN") || fail "无法查询登录钥匙串中的签名身份。"
    while IFS= read -r line; do
        if [[ "$line" =~ $pattern && "${BASH_REMATCH[2]}" == "$CERT_NAME" ]]; then
            printf '%s\n' "${BASH_REMATCH[1]}"
            return 0
        fi
    done <<< "$output"
}

CERT_SHA1=$(find_identity)
if [[ -z "$CERT_SHA1" ]]; then
    if [[ -n "$EXPORT_PATH" && ( -e "$EXPORT_PATH" || -L "$EXPORT_PATH" ) ]]; then
        fail "导出路径已存在：$EXPORT_PATH"
    fi

    printf '正在创建个人代码签名证书「%s」。\n' "$CERT_NAME"
    TMP_DIR=$(mktemp -d) || fail "无法创建用于生成证书的临时目录。"
    trap 'rm -rf "$TMP_DIR"' EXIT
    CERT_PEM="$TMP_DIR/cert.pem"
    P12_FILE="$TMP_DIR/identity.p12"

    # 将证书名称转义为单个通用名称，兼容 LibreSSL 和 OpenSSL 的主题参数。
    SUBJECT_NAME="${CERT_NAME//\\/\\\\}"
    SUBJECT_NAME="${SUBJECT_NAME//\//\\/}"
    SUBJECT_NAME="${SUBJECT_NAME//+/\\+}"

    cat > "$TMP_DIR/codesigning.cnf" <<'EOF'
[req]
distinguished_name = subject
x509_extensions = codesigning

[subject]

[codesigning]
basicConstraints = critical, CA:false
keyUsage = critical, digitalSignature
extendedKeyUsage = critical, codeSigning
subjectKeyIdentifier = hash
EOF
    if ! openssl req -new -x509 -newkey rsa:2048 -nodes -sha256 -days 3650 -utf8 -subj "/CN=$SUBJECT_NAME" \
        -config "$TMP_DIR/codesigning.cnf" -keyout "$TMP_DIR/key.pem" -out "$CERT_PEM" 2> "$TMP_DIR/openssl.log"; then
        cat "$TMP_DIR/openssl.log" >&2
        fail "无法生成个人代码签名证书。"
    fi

    # 显式指定 LibreSSL、OpenSSL 和 macOS 钥匙串都支持的 PKCS#12 算法。
    P12_PASS=$(openssl rand -hex 24) || fail "无法生成 .p12 密码。"
    openssl pkcs12 -export -inkey "$TMP_DIR/key.pem" -in "$CERT_PEM" -name "$CERT_NAME" \
        -certpbe PBE-SHA1-3DES -keypbe PBE-SHA1-3DES -macalg sha1 \
        -passout "pass:$P12_PASS" -out "$P12_FILE" || fail "无法打包证书和私钥。"

    security import "$P12_FILE" -k "$LOGIN_KEYCHAIN" -P "$P12_PASS" -T /usr/bin/codesign || fail "无法将证书和私钥导入登录钥匙串。"
    printf '正在设置本机代码签名信任。系统可能弹出密码确认框，只需为这张有效期为 3650 天的证书授权一次。\n'
    security add-trusted-cert -r trustRoot -p codeSign -k "$LOGIN_KEYCHAIN" "$CERT_PEM" || \
        fail "无法设置信任。请在「钥匙串访问」中将刚导入的证书设为受信任的代码签名证书后重试。"

    if [[ -n "$EXPORT_PATH" ]]; then
        if ! (
            umask 077
            set -o noclobber
            cat "$P12_FILE" > "$EXPORT_PATH"
        ); then
            fail "无法导出证书和私钥：$EXPORT_PATH"
        fi
        printf '已导出证书和私钥至「%s」。\n双击 .p12 文件导入登录钥匙串时，请输入密码 %s。\n请妥善保管备份文件和密码。\n' "$EXPORT_PATH" "$P12_PASS"
    fi

    CERT_SHA1=$(find_identity)
    [[ -n "$CERT_SHA1" ]] || fail "导入后未找到有效的代码签名身份。请在「钥匙串访问」中确认代码签名信任。"
else
    printf '正在复用登录钥匙串中的证书「%s」。\n' "$CERT_NAME"
    if [[ -n "$EXPORT_PATH" ]]; then
        printf '请在「钥匙串访问」的「登录」钥匙串中打开「我的证书」，选中「%s」并使用「文件」菜单中的「导出项目」，以 .p12 格式保存到「%s」，并设置和妥善保管导出密码。\n' "$CERT_NAME" "$EXPORT_PATH"
    fi
fi

sign_item() {
    printf '正在签名「%s」。\n' "$1"
    codesign --force --sign "$CERT_SHA1" --timestamp=none "$1" || fail "签名失败：$1"
}

sign_sorted_targets() {
    local item
    LC_ALL=C sort -z | while IFS= read -r -d '' item; do
        sign_item "$item"
    done
}

xattr -dr com.apple.quarantine "$APP_PATH" 2>/dev/null || true

# 与更新器一致，先签辅助进程、插件和框架，再签应用包本身。
PLUGINS="$APP_PATH/Contents/PlugIns"
FRAMEWORKS="$APP_PATH/Contents/Frameworks"
for HELPER in "$APP_PATH/Contents/Helpers/wwmm-update" "$APP_PATH/Contents/Helpers/wwmm-network"; do
    if [[ -e "$HELPER" ]]; then
        sign_item "$HELPER"
    fi
done
if [[ -d "$PLUGINS" ]]; then
    find "$PLUGINS" -type f -name '*.dylib' -print0 | sign_sorted_targets || fail "无法完成插件签名。"
fi
if [[ -d "$FRAMEWORKS" ]]; then
    {
        find "$FRAMEWORKS" -type d -name '*.framework' -prune -print0 &&
        find "$FRAMEWORKS" -mindepth 1 -maxdepth 1 -name '*.dylib' ! -type d -print0
    } | sign_sorted_targets || fail "无法完成框架和动态库签名。"
fi
sign_item "$APP_PATH"

codesign --verify --deep --strict "$APP_PATH" || fail "应用包签名校验失败：$APP_PATH"
printf '已验证「%s」的签名。\n证书为「%s」，SHA-1 指纹为 %s。\n' "$APP_PATH" "$CERT_NAME" "$CERT_SHA1"
printf '从 WWMM Remote 1.7.8 或更新版本发起应用内更新时，更新器会为 ad-hoc 签名的新包自动沿用本机个人自签证书。\n'
