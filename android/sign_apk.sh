#!/usr/bin/env bash
# Align/sign helper: resolves signing keystore (env vars -> private/keystore.env ->
# android/keystore/release.keystore -> ~/.android/debug.keystore), signs aligned APK, and verifies it.
# Usage: android/sign_apk.sh <build-tools-dir> <aligned-apk> <output-apk>
set -euo pipefail

if [ "$#" -ne 3 ]; then
    echo "usage: $0 <build-tools-dir> <aligned-apk> <output-apk>" >&2
    exit 2
fi

bt="$1"
aligned_apk="$2"
out_apk="$3"
root="$(cd "$(dirname "$0")/.." && pwd)"

ks="${P5R_KEYSTORE:-}"
ks_pass="${P5R_KEYSTORE_PASSWORD:-}"
key_alias="${P5R_KEY_ALIAS:-}"
key_pass="${P5R_KEY_PASSWORD:-}"

strip_ws() {
    local v="$1"
    v="${v//$'\r'/}"
    v="${v#"${v%%[![:space:]]*}"}"
    v="${v%"${v##*[![:space:]]}"}"
    printf '%s' "$v"
}

if [ -z "$ks" ] && [ -f "$root/private/keystore.env" ]; then
    while IFS= read -r line || [ -n "$line" ]; do
        line="$(strip_ws "$line")"
        [ -z "$line" ] && continue
        case "$line" in
            \#*) continue ;;
            *=*)
                k="$(strip_ws "${line%%=*}")"
                v="$(strip_ws "${line#*=}")"
                case "$v" in
                    \"*\") v="${v#\"}" ; v="${v%\"}" ;;
                    \'*\') v="${v#\'}" ; v="${v%\'}" ;;
                esac
                case "$k" in
                    P5R_KEYSTORE) [ -z "$ks" ] && ks="$v" ;;
                    P5R_KEYSTORE_PASSWORD) [ -z "$ks_pass" ] && ks_pass="$v" ;;
                    P5R_KEY_ALIAS) [ -z "$key_alias" ] && key_alias="$v" ;;
                    P5R_KEY_PASSWORD) [ -z "$key_pass" ] && key_pass="$v" ;;
                esac
                ;;
        esac
    done < "$root/private/keystore.env"
fi

if [ -n "$ks" ]; then
    if [[ "$ks" != /* && ! "$ks" =~ ^[A-Za-z]:[/\\] ]]; then
        ks="$root/$ks"
    fi
    if [ ! -f "$ks" ]; then
        echo "ERROR: missing keystore $ks" >&2
        exit 1
    fi
    ks_pass="${ks_pass:-android}"
    key_pass="${key_pass:-$ks_pass}"
elif [ -f "$root/android/keystore/release.keystore" ]; then
    ks="$root/android/keystore/release.keystore"
    ks_pass="${ks_pass:-android}"
    key_pass="${key_pass:-$ks_pass}"
else
    ks="$HOME/.android/debug.keystore"
    if [ ! -f "$ks" ]; then
        mkdir -p "$(dirname "$ks")"
        keytool -genkeypair -v -keystore "$ks" -storepass android -alias androiddebugkey -keypass android \
            -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
    fi
    ks_pass="${ks_pass:-android}"
    key_alias="${key_alias:-androiddebugkey}"
    key_pass="${key_pass:-$ks_pass}"
fi

echo "Signing APK with keystore: $ks${key_alias:+ (alias: $key_alias)}"

sign_args=(
    sign
    --ks "$ks"
    --ks-pass "env:_SIGN_KS_PASS"
    --key-pass "env:_SIGN_KEY_PASS"
    --v1-signing-enabled true
    --v2-signing-enabled true
    --v3-signing-enabled true
    --out "$out_apk"
)
if [ -n "$key_alias" ]; then
    sign_args+=(--ks-key-alias "$key_alias")
fi
sign_args+=("$aligned_apk")

_SIGN_KS_PASS="$ks_pass" _SIGN_KEY_PASS="$key_pass" "$bt/apksigner" "${sign_args[@]}"
"$bt/apksigner" verify --print-certs "$out_apk"
