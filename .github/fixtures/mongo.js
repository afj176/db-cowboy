const fixture = db.getSiblingDB("cowboy_mongo_fixture");
fixture.createCollection("shipments", {
  validator: { $jsonSchema: { bsonType: "object", required: ["state"], properties: { state: { bsonType: "string" } } } },
  validationLevel: "moderate",
  validationAction: "warn"
});
fixture.createCollection("archive", { capped: true, size: 32 * 1024 * 1024 });
fixture.archive.insertMany(Array.from({ length: 52 }, (_, index) => {
  const ordinal = ((index + 1) * 13) % 53;
  return { _id: String(ordinal).padStart(3, "0"), eligible: ordinal !== 52 };
}));
const payload = "x".repeat(7 * 1024 * 1024);
for (let index = 1; index <= 3; index++) {
  fixture.archive.insertOne({ _id: `byte-${index}`, preview_bytes: true, payload });
}
fixture.shipments.insertOne({
  _id: ObjectId("64f000000000000000000001"),
  state: "received",
  cost: NumberDecimal("17.20"),
  received: ISODate("2025-01-15T00:00:00Z"),
  details: { notes: ["fixture", null] }
});
fixture.shipments.insertMany(Array.from({ length: 51 }, (_, index) => ({ reference: index + 1, state: "pending" })));
fixture.shipments.createIndex({ state: 1, reference: -1 }, {
  name: "shipment_state_reference",
  hidden: true,
  partialFilterExpression: { reference: { $exists: true } }
});
fixture.createView("shipment_summary", "shipments", [
  { $match: { state: "received" } }, { $project: { _id: 0, state: 1 } }
]);
fixture.createUser({ user: "cowboy_reader", pwd: "cowboy-mongo-fixture", roles: [{ role: "read", db: fixture.getName() }] });
fixture.createRole({ role: "shipmentViewReader", privileges: [
  { resource: { db: fixture.getName(), collection: "shipment_summary" }, actions: ["find"] }
], roles: [] });
fixture.createUser({ user: "cowboy_view_only", pwd: "cowboy-view-fixture", roles: [{ role: "shipmentViewReader", db: fixture.getName() }] });
