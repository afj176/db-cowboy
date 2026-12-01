// Reviewed document edits (README, MongoDB): the cowboy_edits database, a writer that may change only it, and read
// access to it for the existing cowboy_reader. Runs after mongo.js on the standalone server (as root) and after
// mongo-search.js on MongoDB Atlas local; cowboy_reader lives in cowboy_mongo_fixture or cowboy_search respectively.
// The checks reset the documents themselves through cowboy_writer (deleteMany and insertMany), so they can run again on
// the same servers; the documents below are the starting state they reset to.
const edits = db.getSiblingDB("cowboy_edits");
edits.items.drop();
edits.notes.drop();
edits.item_names.drop();
// Varied BSON types: ObjectId, string and integer ids, Decimal128, Int32, Int64, double, dates, nested documents,
// arrays, binary, booleans and null.
edits.items.insertMany([
  {
    _id: ObjectId("650000000000000000000001"), name: "Saddle", price: NumberDecimal("19.99"), count: NumberInt(3),
    serial: NumberLong("9007199254740993"), weight: 2.5, shipped: ISODate("2024-03-01T10:15:30.125Z"),
    tags: ["leather", "brown"], dims: { w: 40, h: 30, unit: "cm" }, tag: BinData(0, "AP8Q"), active: true, note: null
  },
  {
    _id: ObjectId("650000000000000000000002"), name: "Lasso", price: NumberDecimal("5.00"), count: NumberInt(1),
    serial: NumberLong("12"), weight: 0.1, shipped: ISODate("2024-03-02T08:00:00Z"), tags: [], dims: { length: 12 },
    active: false
  },
  { _id: "spurs", name: "Spurs", count: NumberInt(2) },
  { _id: NumberInt(7), name: "Hat", sizes: [NumberInt(6), NumberInt(7)] }
]);
edits.notes.insertOne({ _id: "welcome", body: "Howdy", at: ISODate("2024-01-01T00:00:00Z") });
// A view stays read-only.
edits.createView("item_names", "items", [{ $project: { name: 1 } }]);

if (!edits.getUser("cowboy_writer")) {
  edits.createUser({ user: "cowboy_writer", pwd: "cowboy-mongo-writer", roles: [{ role: "readWrite", db: "cowboy_edits" }] });
}
// The reader may browse cowboy_edits; applying edits as the reader is refused.
for (const home of ["cowboy_mongo_fixture", "cowboy_search"]) {
  const users = db.getSiblingDB(home);
  if (users.getUser("cowboy_reader")) users.grantRolesToUser("cowboy_reader", [{ role: "read", db: "cowboy_edits" }]);
}
print("MongoDB edits fixture ready.");
