#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
linux_build=$(cd "${1:?Pass the Linux CMake build directory}" && pwd)
mkdir -p "${2:?Pass the Swift check output directory}"
output=$(cd "$2" && pwd)
test -s "$linux_build/libcassandra_static.a"
ln -s "$linux_build/libcassandra_static.a" "$output/libcassandra.a"

cat > "$output/main.swift" <<'SWIFT'
try CqlWorkspace.check()
print("Swift CQL fixture passed.")
SWIFT

swiftc -swift-version 5 \
  -I "$root/mac/CCql" -Xcc "-I$linux_build/_deps/cql_driver-src/include" \
  -I "$root/mac/CLibPQ" -Xcc "-I$(pkg-config --variable=includedir libpq)" \
  -L "$output" -lstdc++ -luv -lssl -lcrypto -lz \
  "$root/mac/Database.swift" "$root/mac/PostgresPlan.swift" "$root/mac/SshTunnel.swift" \
  "$root/mac/ExtensionInsight.swift" "$root/mac/ExtensionGuide.swift" "$root/mac/VectorLens.swift" \
  "$root/mac/WorkspaceStore.swift" "$root/mac/ResultChartModel.swift" "$root/mac/SQLLanguage.swift" \
  "$root/mac/CqlWorkspace.swift" "$output/main.swift" -o "$output/check-swift-cql"
