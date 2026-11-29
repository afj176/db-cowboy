#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

cat > "$work/Check.swift" <<'SWIFT'
import Foundation

@main enum PostgreSQLIntegration {
    static func main() {
        do {
            try SQLLanguage.check()
            try Database.check()
            print("Swift PostgreSQL integration checks passed.")
        } catch {
            FileHandle.standardError.write(Data((error.localizedDescription + "\n").utf8))
            exit(EXIT_FAILURE)
        }
    }
}
SWIFT

swiftc -swift-version 5 -I "$root/mac/CLibPQ" -Xcc "-I$(pg_config --includedir)" \
    "$root/mac/"{Database,SQLLanguage,SshTunnel,VectorLens,WorkspaceStore,ExtensionInsight,PostgresPlan,ResultChartModel}.swift \
    "$work/Check.swift" -o "$work/check-postgres"
"$work/check-postgres"
