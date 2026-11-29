#!/usr/bin/env bash
set -euo pipefail

app="${1:?Pass the signed macOS app bundle}"
target="${2:?Pass the output path without an extension}"
test -d "$app/Contents"
work=$(mktemp -d "$(dirname "$target")/archive.XXXXXX")
trap 'rm -rf -- "$work"' EXIT

ditto -c -k --keepParent "$app" "$work/app.zip"
mkdir "$work/image"
ditto "$app" "$work/image/DB Cowboy.app"
ln -s /Applications "$work/image/Applications"
hdiutil create -quiet -volname "DB Cowboy" -srcfolder "$work/image" -fs HFS+ -format UDZO "$work/app.dmg"
hdiutil verify -quiet "$work/app.dmg"

mv -f "$work/app.zip" "$target.zip"
mv -f "$work/app.dmg" "$target.dmg"
