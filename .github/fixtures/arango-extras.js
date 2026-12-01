// Indexes, collection figures, schema rules and query tracking for ArangoDB, after arango.js (which makes
// cowboy_reader): its own database so the other checks keep their counts. parcels carries one index of each kind
// (a vector index only when the server runs with --vector-index), manifests a JSON Schema rule. The slow query
// threshold drops to 1 second so the checks can see their own slow query; the app itself never changes it.
const { db } = require("@arangodb");
const users = require("@arangodb/users");

db._createDatabase("cowboy_extras");
db._useDatabase("cowboy_extras");
const parcels = db._create("parcels");
parcels.insert(Array.from({ length: 12 }, (_, index) => ({
  _key: "p" + String(index + 1).padStart(2, "0"),
  code: "C" + (index + 1),
  state: index % 3 === 0 ? "held" : "moving",
  created: 1700000000 + index * 60,
  expiresAt: 4102444800 + index,
  location: { type: "Point", coordinates: [-107.88 + index / 100, 37.27] },
  note: index % 2 === 0 ? "fragile parcel for the harbour" : "regular parcel",
  x: index, y: index * 2,
  embedding: [Math.cos(index), Math.sin(index), index / 12]
})));
parcels.ensureIndex({ type: "persistent", name: "by_state_created", fields: ["state", "created"], storedValues: ["code"] });
parcels.ensureIndex({ type: "persistent", name: "by_code", fields: ["code"], unique: true, sparse: true });
parcels.ensureIndex({ type: "ttl", name: "expiry", fields: ["expiresAt"], expireAfter: 3600 });
parcels.ensureIndex({ type: "geo", name: "where", fields: ["location"], geoJson: true });
parcels.ensureIndex({ type: "fulltext", name: "note_words", fields: ["note"], minLength: 3 });
parcels.ensureIndex({ type: "mdi", name: "grid", fields: ["x", "y"], fieldValueTypes: "double" });
parcels.ensureIndex({ type: "mdi-prefixed", name: "grid_by_state", fields: ["x", "y"], prefixFields: ["state"], fieldValueTypes: "double" });
parcels.ensureIndex({ type: "inverted", name: "note_search", fields: ["note"], analyzer: "text_en" });
try {
  parcels.ensureIndex({ type: "vector", name: "parcel_embedding", fields: ["embedding"], params: { metric: "l2", dimension: 3, nLists: 2 } });
  print("ArangoDB extras fixture: with a vector index.");
} catch (error) {
  print("ArangoDB extras fixture: without a vector index: " + error.message);
}
const manifests = db._create("manifests", {
  schema: {
    rule: {
      type: "object",
      properties: { code: { type: "string", pattern: "^M[0-9]+$" }, weight: { type: "number", minimum: 0 }, tags: { type: "array", items: { type: "string" } } },
      required: ["code"],
      additionalProperties: false
    },
    level: "moderate",
    message: "A manifest needs a code like M1 and a weight of at least 0."
  }
});
manifests.insert([{ _key: "m1", code: "M1", weight: 4.5, tags: ["cold"] }, { _key: "m2", code: "M2", weight: 0 }]);
require("@arangodb/aql/queries").properties({ slowQueryThreshold: 1 });
// ArangoDB fills in index memory, selectivity and the inverted index's size in the background; wait until the
// figures the checks read are there, so the checks don't race them.
for (let attempt = 0; ; attempt++) {
  const listed = arango.GET("/_db/cowboy_extras/_api/index?collection=parcels&withStats=true").indexes;
  const byName = Object.fromEntries(listed.map(index => [index.name, index]));
  const memory = index => index && index.figures ? (index.figures.memory || 0) + (index.figures.indexSize || 0) : 0;
  // The primary index's memory can stay 0, so it isn't waited on.
  const ready = memory(byName.note_search) > 0 &&
    byName.by_state_created && byName.by_state_created.selectivityEstimate > 0;
  if (ready) break;
  if (attempt > 120) throw new Error("ArangoDB didn't report the parcels index figures: " + JSON.stringify(listed.map(i => [i.name, i.figures, i.selectivityEstimate])));
  require("internal").sleep(0.5);
}
db._useDatabase("_system");
users.grantDatabase("cowboy_reader", "cowboy_extras", "ro");
