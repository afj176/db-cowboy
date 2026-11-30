// Search fixture for ArangoDB, after arango.js (which makes cowboy_reader): its own database with an ArangoSearch view
// using a custom analyzer, a search-alias view over an inverted index, and a cosine vector index when the server runs
// with --vector-index (north [1,0,0], east [0,1,0], northeast [0.7071,0.7071,0]).
const { db } = require("@arangodb");
const users = require("@arangodb/users");
const analyzers = require("@arangodb/analyzers");

db._createDatabase("cowboy_search");
db._useDatabase("cowboy_search");
const notes = db._create("notes");
notes.insert([
  { _key: "harbour", title: "Harbour delay", body: "The parcel shipment waits at the harbour for customs." },
  { _key: "rail", title: "Rail freight", body: "A shipment of parcels left by rail; the parcel count matched." },
  { _key: "warehouse", title: "Warehouse", body: "Nothing to report from the warehouse." },
  { _key: "customs", title: "Customs", body: "Customs cleared the parcel shipment after a shipment check and a parcel check." }
]);
analyzers.save("cargo_words", "text", { locale: "en", case: "lower", stemming: true, accent: false, stopwords: [] }, ["frequency", "norm", "position"]);
db._createView("notes_view", "arangosearch", {
  links: { notes: { fields: { title: { analyzers: ["cargo_words"] }, body: { analyzers: ["cargo_words"] } } } }
});
notes.ensureIndex({ type: "inverted", name: "notes_inverted", fields: ["title", "body"], analyzer: "text_en" });
db._createView("notes_alias", "search-alias", { indexes: [{ collection: "notes", index: "notes_inverted" }] });
const cargo = db._create("cargo");
cargo.insert([
  { _key: "north", title: "cold crate north", embedding: [1, 0, 0] },
  { _key: "east", title: "dry crate east", embedding: [0, 1, 0] },
  { _key: "northeast", title: "cold pallet northeast", embedding: [0.7071, 0.7071, 0] }
]);
try {
  cargo.ensureIndex({ type: "vector", name: "cargo_embedding", fields: ["embedding"], params: { metric: "cosine", dimension: 3, nLists: 1 } });
  print("ArangoDB search fixture ready, with a vector index.");
} catch (error) {
  print("ArangoDB search fixture ready, without a vector index: " + error.message);
}
// Views update asynchronously; wait until both see the notes.
for (let attempt = 0; ; attempt++) {
  const seen = db._query("RETURN [LENGTH(FOR d IN notes_view SEARCH ANALYZER(d.title IN TOKENS('customs', 'cargo_words'), 'cargo_words') RETURN 1), " +
    "LENGTH(FOR d IN notes_alias SEARCH d.title IN TOKENS('customs', 'text_en') RETURN 1)]").toArray()[0];
  if (seen[0] === 1 && seen[1] === 1) break;
  if (attempt > 60) throw new Error("The search views didn't catch up: " + JSON.stringify(seen));
  require("internal").sleep(0.5);
}
db._useDatabase("_system");
users.grantDatabase("cowboy_reader", "cowboy_search", "ro");
