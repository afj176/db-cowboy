#!/usr/bin/env bash
set -euo pipefail

archive="${1:?Pass the macOS build ZIP}"
output="${2:?Pass the signed artifact directory}"
for variable in MAC_SIGNING_CERTIFICATE MAC_SIGNING_PASSWORD MAC_NOTARY_KEY MAC_NOTARY_KEY_ID MAC_NOTARY_ISSUER; do
    if [[ -z "${!variable:-}" ]]; then
        echo "The release requires the $variable GitHub Actions secret." >&2
        exit 1
    fi
done

umask 077
root=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/dbcowboy-signing.XXXXXX")
keychain="$work/release.keychain-db"
cleanup() {
    if [[ -f "$keychain" ]]; then security delete-keychain "$keychain" || true; fi
    rm -rf -- "$work"
}
trap cleanup EXIT

printf '%s' "$MAC_SIGNING_CERTIFICATE" | base64 --decode > "$work/release.p12"
printf '%s' "$MAC_NOTARY_KEY" | base64 --decode > "$work/notary.p8"
unset MAC_SIGNING_CERTIFICATE MAC_NOTARY_KEY
keychain_password=$(openssl rand -hex 24)
security create-keychain -p "$keychain_password" "$keychain"
security set-keychain-settings -lut 7200 "$keychain"
security unlock-keychain -p "$keychain_password" "$keychain"
security import "$work/release.p12" -k "$keychain" -P "$MAC_SIGNING_PASSWORD" -T /usr/bin/codesign
rm -f -- "$work/release.p12"
unset MAC_SIGNING_PASSWORD
security set-key-partition-list -S apple-tool:,apple: -s -k "$keychain_password" "$keychain" >/dev/null
unset keychain_password
identities=$(security find-identity -v -p codesigning "$keychain")
identity=$(sed -nE 's/^[[:space:]]*[0-9]+\)[[:space:]]+([[:xdigit:]]{40}) "Developer ID Application: .+"[[:space:]]*$/\1/p' <<< "$identities")
if [[ ! "$identity" =~ ^[[:xdigit:]]{40}$ ]]; then
    echo "The temporary keychain must contain one valid Developer ID Application signing identity." >&2
    exit 1
fi

auth=(--key "$work/notary.p8" --key-id "$MAC_NOTARY_KEY_ID" --issuer "$MAC_NOTARY_ISSUER")
notary_field() {
    python3 -c 'import json, sys; print(json.load(sys.stdin).get(sys.argv[1], ""))' "$1"
}

notarize() {
    local result="$work/notary.json" status submission command_status=0
    xcrun notarytool submit "$1" "${auth[@]}" --wait --output-format json > "$result" || command_status=$?
    status=$(notary_field status < "$result" 2>/dev/null || true)
    if [[ "$command_status" != 0 || "$status" != Accepted ]]; then
        submission=$(notary_field id < "$result" 2>/dev/null || true)
        if [[ -n "$submission" ]]; then xcrun notarytool log "$submission" "${auth[@]}" >&2 || true; fi
        echo "Apple notarization did not accept $(basename "$1") (${status:-no status})." >&2
        return 1
    fi
}

mkdir "$work/extracted" "$work/artifacts"
ditto -x -k "$archive" "$work/extracted"
app="$work/extracted/DB Cowboy.app"
python3 "$root/bundle-libraries.py" --verify "$app" arm64
sign=(--force --sign "$identity" --keychain "$keychain" --timestamp)
for library in "$app/Contents/Frameworks/"*.dylib; do
    if [[ -f "$library" ]]; then codesign "${sign[@]}" "$library"; fi
done
codesign "${sign[@]}" --options runtime "$app"
codesign --verify --deep --strict "$app"
ditto -c -k --keepParent "$app" "$work/notarize-app.zip"
notarize "$work/notarize-app.zip"
xcrun stapler staple "$app"
xcrun stapler validate "$app"

target="$work/artifacts/DbCowboy-mac-arm64"
bash "$root/archive-app.sh" "$app" "$target"
codesign "${sign[@]}" "$target.dmg"
notarize "$target.dmg"
xcrun stapler staple "$target.dmg"
xcrun stapler validate "$target.dmg"
hdiutil verify -quiet "$target.dmg"
mkdir -p "$output"
mv -f "$target.zip" "$target.dmg" "$output/"
