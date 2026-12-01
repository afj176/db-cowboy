// Fixture for the MongoDB change stream, time series, validation, GridFS and index health views, in its own database
// (cowboy_extras) so the main fixture's counts stay put. Runs after mongo.js on a standalone server (as root) and after
// mongo-search.js on MongoDB Atlas local; either way the existing cowboy_reader account gets read on cowboy_extras,
// plus indexStats there for index usage.
const extras = db.getSiblingDB("cowboy_extras");
extras.dropDatabase();

// Time series: three sensors every five minutes for an hour.
extras.createCollection("readings", { timeseries: { timeField: "ts", metaField: "sensor", granularity: "minutes" } });
const start = ISODate("2025-01-01T00:00:00Z").getTime();
const sensors = [["north", 20], ["south", 25], ["east", 15]];
extras.readings.insertMany(sensors.flatMap(([sensor, base]) => Array.from({ length: 12 }, (_, step) => ({
  ts: new Date(start + step * 5 * 60 * 1000), sensor, temp: base + step * 0.5, humidity: 40 + step
}))));

// Validation: a $jsonSchema with required fields, types, an enum, bounds, a pattern, a nested object and an array.
extras.createCollection("crates", {
  validator: { $jsonSchema: {
    bsonType: "object", required: ["sku", "weight"],
    properties: {
      sku: { bsonType: "string", pattern: "^CR-[0-9]{4}$", description: "Crate code" },
      weight: { bsonType: ["double", "int"], minimum: 0, maximum: 500 },
      status: { enum: ["packed", "shipped", "returned"] },
      dims: { bsonType: "object", required: ["w"], properties: { w: { bsonType: "int", minimum: 1 }, h: { bsonType: "int" } } },
      tags: { bsonType: "array", maxItems: 5, items: { bsonType: "string", minLength: 2 } }
    }
  } },
  validationLevel: "strict",
  validationAction: "error"
});
extras.crates.insertMany([
  { sku: "CR-0001", weight: 12.5, status: "packed", dims: { w: 3, h: 2 }, tags: ["cold"] },
  { sku: "CR-0002", weight: 40, status: "shipped" }
]);

// GridFS: a bucket named manifests with a small text file in four chunks, a PNG, a binary file, and a 70,000-byte log
// that the preview cuts at 64 KB. scratch.files has no chunks collection, so it isn't a bucket.
function addFile(id, filename, bytes, chunkSize, uploaded, type) {
  const file = { _id: ObjectId(id), filename, length: bytes.length, chunkSize, uploadDate: ISODate(uploaded) };
  if (type.top) file.contentType = type.top;
  if (type.metadata) file.metadata = { contentType: type.metadata };
  extras.getCollection("manifests.files").insertOne(file);
  for (let n = 0; n * chunkSize < bytes.length; n++)
    extras.getCollection("manifests.chunks").insertOne({ files_id: ObjectId(id), n, data: new Binary(bytes.subarray(n * chunkSize, (n + 1) * chunkSize)) });
}
addFile("65a000000000000000000001", "notes.txt", Buffer.from("Crate manifest\nCR-0001 cold, packed\nCR-0002 shipped\nChecked by the night shift.\n", "utf8"),
  32, "2025-03-01T09:00:00Z", { top: "text/plain" });
addFile("65a000000000000000000002", "pixel.png", Buffer.from("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==", "base64"),
  261120, "2025-03-02T09:00:00Z", { metadata: "image/png" });
addFile("65a000000000000000000003", "blob.bin", Buffer.from(Array.from({ length: 16 }, (_, i) => i)), 261120, "2025-03-03T09:00:00Z", {});
addFile("65a000000000000000000004", "long.log", Buffer.from("a".repeat(70000), "utf8"), 16384, "2025-03-04T09:00:00Z", { top: "text/plain" });
extras.getCollection("manifests.files").createIndex({ filename: 1, uploadDate: 1 });
extras.getCollection("manifests.chunks").createIndex({ files_id: 1, n: 1 }, { unique: true });
extras.getCollection("scratch.files").insertOne({ filename: "orphan.txt", length: 0, chunkSize: 255, uploadDate: ISODate("2025-03-05T09:00:00Z") });

// Index health: by_city is used by the checks' own reads; by_zip never is.
extras.stops.insertMany(Array.from({ length: 20 }, (_, i) => ({ city: ["Leeds", "York", "Hull", "Ripon"][i % 4], zip: 1000 + i })));
extras.stops.createIndex({ city: 1 }, { name: "by_city" });
extras.stops.createIndex({ zip: 1 }, { name: "by_zip" });

// Change stream: an empty collection the checks write to through their own connection on a replica set.
extras.createCollection("dispatch");

// The reader: read on cowboy_extras and indexStats there. It lives in cowboy_mongo_fixture on the standalone server
// and in cowboy_search on Atlas local.
if (!extras.getRole("cowboyExtrasReader")) extras.createRole({ role: "cowboyExtrasReader", privileges: [
  { resource: { db: "cowboy_extras", collection: "" }, actions: ["indexStats"] }
], roles: [{ role: "read", db: "cowboy_extras" }] });
for (const home of ["cowboy_mongo_fixture", "cowboy_search"]) {
  const users = db.getSiblingDB(home);
  if (users.getUser("cowboy_reader")) users.grantRolesToUser("cowboy_reader", [{ role: "cowboyExtrasReader", db: "cowboy_extras" }]);
}
print("MongoDB extras fixture ready.");
