// Search fixture for MongoDB Atlas local (mongod with mongot): a small cargo collection with an Atlas Search index and
// a Vector Search index, and a read-only account. Run with mongosh against the Atlas local container; it waits until
// both indexes can be queried.
const search = db.getSiblingDB("cowboy_search");
search.cargo.drop();
search.cargo.insertMany([
  { _id: "north", title: "cold crate north", kind: "cold", embedding: [1, 0, 0] },
  { _id: "east", title: "dry crate east", kind: "dry", embedding: [0, 1, 0] },
  { _id: "northeast", title: "cold pallet northeast", kind: "cold", embedding: [0.7071, 0.7071, 0] }
]);
search.cargo.createSearchIndex("cargo_text", { mappings: { dynamic: true } });
search.cargo.createSearchIndex({
  name: "cargo_vectors", type: "vectorSearch",
  definition: { fields: [{ type: "vector", path: "embedding", numDimensions: 3, similarity: "cosine" }] }
});
if (!search.getUser("cowboy_reader")) search.createUser({ user: "cowboy_reader", pwd: "cowboy-mongo-fixture", roles: [{ role: "read", db: "cowboy_search" }] });
for (let attempt = 0; ; attempt++) {
  const indexes = search.cargo.aggregate([{ $listSearchIndexes: {} }]).toArray();
  let found = [];
  // An index still building refuses queries.
  try { found = search.cargo.aggregate([{ $search: { index: "cargo_text", text: { query: "cold", path: { wildcard: "*" } } } }]).toArray(); } catch (error) { }
  if (indexes.length === 2 && indexes.every(index => index.queryable) && found.length === 2) break;
  if (attempt > 120) throw new Error("The search indexes didn't become queryable: " + JSON.stringify(indexes));
  sleep(1000);
}
print("MongoDB search fixture ready.");
