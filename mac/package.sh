#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
version="${1:-0.1.0}"
if [[ ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "Expected a three-part version." >&2
    exit 1
fi
pq=$(brew --prefix libpq)
mongo=$(brew --prefix mongo-c-driver@1)
mysql=$(brew --prefix mysql-client@8.4)
cql=$(brew --prefix cassandra-cpp-driver)
architecture=$(uname -m)
output="$root/mac/artifacts"
mkdir -p "$output"
temp=$(mktemp -d "$output/package.XXXXXX")
trap 'rm -rf -- "$temp"' EXIT
app="$temp/DB Cowboy.app"
contents="$app/Contents"
mkdir -p "$contents/MacOS" "$contents/Resources" "$contents/Frameworks"
swiftc -swift-version 5 -O -parse-as-library \
    -target "$architecture-apple-macosx13.0" \
    -I "$root/mac/CLibPQ" -Xcc "-I$pq/include" -L "$pq/lib" -Xlinker -headerpad_max_install_names \
    -I "$root/mac/CMongo" -Xcc "-I$mongo/include/libmongoc-1.0" -Xcc "-I$mongo/include/libbson-1.0" -L "$mongo/lib" \
    -I "$root/mac/CSqlite" \
    -I "$root/mac/CMySql" -Xcc "-I$mysql/include/mysql" -L "$mysql/lib" \
    -I "$root/mac/CCql" -Xcc "-I$cql/include" -L "$cql/lib" \
    -framework Security -framework Network "$root/mac/Database.swift" "$root/mac/WorkspaceStore.swift" "$root/mac/ProfilePasswords.swift" "$root/mac/SshTunnel.swift" \
    "$root/mac/SQLLanguage.swift" "$root/mac/AqlLanguage.swift" "$root/mac/SQLEditor.swift" "$root/mac/EngineQueryBox.swift" "$root/mac/PlanSteps.swift" "$root/mac/PlanStepsView.swift" "$root/mac/ServerOverview.swift" "$root/mac/EngineServerSheet.swift" "$root/mac/Figures.swift" "$root/mac/InsightSheet.swift" "$root/mac/SqliteSpace.swift" "$root/mac/SqliteCapabilities.swift" "$root/mac/MongoSchema.swift" "$root/mac/MySqlHealth.swift" "$root/mac/MySqlPlugins.swift" "$root/mac/RedisMemory.swift" "$root/mac/RedisModules.swift" "$root/mac/CqlModel.swift" "$root/mac/ArangoGraph.swift" "$root/mac/ArangoServices.swift" "$root/mac/ArangoCollections.swift" "$root/mac/ArangoQueries.swift" "$root/mac/ArangoGraphView.swift" "$root/mac/SearchHits.swift" "$root/mac/SearchSheet.swift" "$root/mac/SqliteSearch.swift" "$root/mac/SqliteJson.swift" "$root/mac/SqliteRtree.swift" "$root/mac/SqliteTraits.swift" "$root/mac/SqliteTriggers.swift" "$root/mac/SqliteRecent.swift" "$root/mac/SqliteExtrasView.swift" "$root/mac/RedisSearch.swift" "$root/mac/MongoSearch.swift" "$root/mac/MySqlSearch.swift" "$root/mac/ArangoSearch.swift" "$root/mac/CqlSearch.swift" "$root/mac/EngineCompletion.swift" "$root/mac/PostgresPlan.swift" "$root/mac/PostgresPlanView.swift" \
    "$root/mac/CommandSearch.swift" "$root/mac/CommandPalette.swift" \
    "$root/mac/ConnectionLibrary.swift" "$root/mac/ConnectionEditor.swift" "$root/mac/ActivityView.swift" \
    "$root/mac/RowEditor.swift" "$root/mac/EngineChanges.swift" "$root/mac/EngineChangeReview.swift" "$root/mac/Appearance.swift" \
    "$root/mac/ResultChartModel.swift" "$root/mac/ResultChart.swift" "$root/mac/ResultChartSVG.swift" "$root/mac/RelationshipDiagram.swift" \
    "$root/mac/CellJSONPreview.swift" \
    "$root/mac/VectorLens.swift" "$root/mac/VectorLab.swift" "$root/mac/ExtensionInsight.swift" "$root/mac/ExtensionGuide.swift" \
    "$root/mac/MongoWorkspace.swift" "$root/mac/MongoView.swift" "$root/mac/MongoExtras.swift" "$root/mac/MongoExtrasChecks.swift" "$root/mac/MongoExtrasView.swift" \
    "$root/mac/RedisWorkspace.swift" "$root/mac/RedisNetwork.swift" "$root/mac/RedisView.swift" \
    "$root/mac/RedisReply.swift" "$root/mac/RedisFigures.swift" "$root/mac/RedisLatency.swift" "$root/mac/RedisStreams.swift" "$root/mac/RedisPubSub.swift" "$root/mac/RedisTypes.swift" "$root/mac/RedisConsole.swift" "$root/mac/RedisCluster.swift" "$root/mac/RedisLive.swift" "$root/mac/RedisExtras.swift" "$root/mac/RedisExtrasChecks.swift" "$root/mac/RedisExtrasView.swift" \
    "$root/mac/RedisEdits.swift" "$root/mac/RedisEditsChecks.swift" "$root/mac/RedisEditsView.swift" \
    "$root/mac/SqlResultTable.swift" "$root/mac/SqliteWorkspace.swift" "$root/mac/SqliteView.swift" \
    "$root/mac/MySqlWorkspace.swift" "$root/mac/MySqlExtras.swift" "$root/mac/MySqlExtrasView.swift" "$root/mac/MySqlView.swift" \
    "$root/mac/ArangoWorkspace.swift" "$root/mac/ArangoView.swift" \
    "$root/mac/DocumentEdits.swift" "$root/mac/DocumentEditReview.swift" "$root/mac/MongoDocumentEdits.swift" "$root/mac/ArangoDocumentEdits.swift" \
    "$root/mac/CqlWorkspace.swift" "$root/mac/CqlView.swift" "$root/mac/CqlCluster.swift" "$root/mac/CqlSchema.swift" "$root/mac/CqlCells.swift" "$root/mac/CqlEdits.swift" "$root/mac/CqlEditChecks.swift" \
    "$root/mac/ExtensionWorkbench.swift" "$root/mac/ExtensionDiagnosticsView.swift" "$root/mac/SshConfiguration.swift" "$root/mac/EngineConnectionModel.swift" "$root/mac/EngineConnections.swift" "$root/mac/EngineChrome.swift" "$root/mac/NewConnection.swift" "$root/mac/DBCowboy.swift" \
    -o "$contents/MacOS/DbCowboy"

cp "$root/mac/Resources/rowdy-review.png" "$contents/Resources/Rowdy.png"
mkdir "$contents/Resources/Rowdy"
for pose in 01-welcome 03-connect 07-empty-search; do
    cp "$root/mac/Resources/Rowdy/$pose.png" "$contents/Resources/Rowdy/"
done
cp "$root/mac/Resources/postgresql-extensions.json" "$contents/Resources/postgresql-extensions.json"
# Manrope (SIL Open Font License), registered at launch by TrailFonts; the system font is the fallback.
cp "$root/mac/Resources/Manrope.ttf" "$contents/Resources/Manrope.ttf"
mkdir -p "$contents/Resources/ThirdParty/Manrope"
cp "$root/mac/Resources/LICENSE-Manrope.txt" "$contents/Resources/ThirdParty/Manrope/OFL.txt"

cp "$root/LICENSE" "$contents/Resources/LICENSE.txt"
postgres_notices="$contents/Resources/ThirdParty/PostgreSQL"
mkdir -p "$postgres_notices"
cp "$pq/COPYRIGHT" "$postgres_notices/COPYRIGHT"
mongo_notices="$contents/Resources/ThirdParty/MongoDB"
mkdir -p "$mongo_notices"
cp "$mongo/share/mongo-c-driver/COPYING" "$mongo/share/mongo-c-driver/THIRD_PARTY_NOTICES" "$mongo_notices/"
mysql_notices="$contents/Resources/ThirdParty/MySQL"
mkdir -p "$mysql_notices"
for license in "$mysql/LICENSE" "$mysql/share/doc/mysql-client@8.4/LICENSE"; do
    if [[ -f "$license" ]]; then cp "$license" "$mysql_notices/LICENSE"; break; fi
done
test -s "$mysql_notices/LICENSE"
mkdir -p "$contents/Resources/ThirdParty/Cassandra"
cp "$cql/LICENSE.txt" "$contents/Resources/ThirdParty/Cassandra/LICENSE.txt"
cp "$root/THIRD-PARTY-NOTICES.md" "$contents/Resources/ThirdParty/README.md"
iconset="$temp/Rowdy.iconset"
mkdir -p "$iconset"
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" "$contents/Resources/Rowdy.png" --out "$iconset/icon_${size}x${size}.png" >/dev/null
    double=$((size*2))
    sips -z "$double" "$double" "$contents/Resources/Rowdy.png" --out "$iconset/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$iconset" -o "$contents/Resources/Rowdy.icns"

minimum=$(python3 "$root/mac/bundle-libraries.py" "$contents/MacOS/DbCowboy" "$contents/Frameworks" "$architecture" \
    "$pq/lib" "$mongo/lib" "$mysql/lib" "$cql/lib")
cat > "$contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "https://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>com.dbcowboy.App</string>
<key>CFBundleExecutable</key><string>DbCowboy</string>
<key>CFBundleName</key><string>DB Cowboy</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleIconFile</key><string>Rowdy</string>
<key>CFBundleShortVersionString</key><string>$version</string>
<key>CFBundleVersion</key><string>$version</string>
<key>LSMinimumSystemVersion</key><string>$minimum</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
EOF

plutil -lint "$contents/Info.plist"
python3 "$root/mac/bundle-libraries.py" --verify "$app" "$architecture"
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"
bash "$root/mac/archive-app.sh" "$app" "$output/DbCowboy-mac-$architecture"
rm -rf -- "$output/DB Cowboy.app"
mv "$app" "$output/DB Cowboy.app"

