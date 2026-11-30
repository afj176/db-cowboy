#!/usr/bin/env bash
set -euo pipefail
trap 'status=$?; echo "Linux package check failed at line $LINENO: $BASH_COMMAND" >&2; exit "$status"' ERR

if [[ $# != 3 ]]; then
    echo "Usage: check-debian-package.sh /path/to/package.deb version /path/to/generated-launcher-icons" >&2
    exit 2
fi
package=$1
version=$2
icons=$3

test "$(dpkg-deb -f "$package" Package)" = dbcowboy
test "$(dpkg-deb -f "$package" Version)" = "$version"
test "$(dpkg-deb -f "$package" Architecture)" = amd64

# Allow this package's bundled licenses even on the minimal Ubuntu image.
export DEBIAN_FRONTEND=noninteractive
apt-get -q update
apt-get -qy -o 'Dpkg::Options::=--path-include=/usr/share/doc/dbcowboy*' install --no-install-recommends "$package"
test "$(dpkg-query -W -f='${Status} ${Version}' dbcowboy)" = "install ok installed $version"
integrity=$(dpkg --verify dbcowboy)
if [[ -n "$integrity" ]]; then
    printf '%s\n' "$integrity" >&2
    exit 1
fi
test "$(command -v dbcowboy)" = /usr/bin/dbcowboy
dependencies=$(ldd /usr/bin/dbcowboy)
if grep -q 'not found' <<< "$dependencies"; then
    printf '%s\n' "$dependencies" >&2
    exit 1
fi

# Test runner dependencies must not mask missing app libraries in the loader check above.
apt-get -qy install --no-install-recommends appstream dbus-daemon desktop-file-utils xauth xvfb

launcher=/usr/share/applications/com.dbcowboy.App.desktop
desktop-file-validate "$launcher"
grep -qx 'Exec=dbcowboy' "$launcher"
grep -qx 'Icon=com.dbcowboy.App' "$launcher"
metainfo=/usr/share/metainfo/com.dbcowboy.App.metainfo.xml
appstreamcli validate --no-net "$metainfo"
grep -Fq "<release version=\"$version\" " "$metainfo"
grep -Fxq "  <launchable type=\"desktop-id\">${launcher##*/}</launchable>" "$metainfo"
for size in 48 128 256 512; do
    installed="/usr/share/icons/hicolor/${size}x${size}/apps/com.dbcowboy.App.png"
    cmp "$icons/$size.png" "$installed"
    # The PNG header stores width and height as big-endian 32-bit integers.
    actual=$(od -An -v -tx1 -j 16 -N 8 "$installed" | tr -d '[:space:]')
    test "$actual" = "$(printf '%08x%08x' "$size" "$size")"
done

scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
mkdir -m 700 "$scratch/data" "$scratch/config" "$scratch/cache" "$scratch/run"
chown -R nobody:nogroup "$scratch"
for high_contrast in 0 1; do
    runuser -u nobody -- env -u DBCOWBOY_TEST_URL HOME="$scratch" XDG_DATA_HOME="$scratch/data" \
        XDG_CONFIG_HOME="$scratch/config" XDG_CACHE_HOME="$scratch/cache" XDG_RUNTIME_DIR="$scratch/run" \
        ADW_DEBUG_HIGH_CONTRAST="$high_contrast" GTK_A11Y=none GSK_RENDERER=cairo G_DEBUG=fatal-criticals \
        timeout --kill-after=5s 75s xvfb-run -a dbus-run-session -- /usr/bin/dbcowboy --startup-check
done

mapfile -t package_paths < <(dpkg-query -L dbcowboy)
installed_files=()
for file in "${package_paths[@]}"; do
    if [[ -f "$file" || -L "$file" ]]; then installed_files+=("$file"); fi
done
settings="$scratch/config/db-cowboy/appearance.ini"
runuser -u nobody -- mkdir -p "$(dirname "$settings")"
printf '[Appearance]\nmode=dark\n' | runuser -u nobody -- tee "$settings" >/dev/null
settings_digest=$(sha256sum "$settings")
dpkg --purge dbcowboy
if dpkg-query -W -f='${db:Status-Status}' dbcowboy 2>/dev/null | grep -qx installed; then
    echo 'DB Cowboy is still registered as installed.' >&2
    exit 1
fi
for file in "${installed_files[@]}"; do
    if [[ -e "$file" || -L "$file" ]]; then
        echo "Purging DB Cowboy left a package file behind: $file" >&2
        exit 1
    fi
done
test "$(sha256sum "$settings")" = "$settings_digest"
echo "Linux package $version passed installation, launcher, icon, AppStream, startup, and removal checks. User settings were preserved."
