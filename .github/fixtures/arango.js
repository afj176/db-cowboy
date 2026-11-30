const { db } = require("@arangodb");
const graphs = require("@arangodb/general-graph");
const users = require("@arangodb/users");

db._createDatabase("cowboy_arango_fixture");
db._useDatabase("cowboy_arango_fixture");
const shipments = db._create("shipments");
const warehouses = db._create("warehouses");
const depots = db._create("depots");
shipments.insert(Array.from({ length: 53 }, (_, index) => ({
  _key: String(index + 1).padStart(3, "0"),
  state: index === 0 ? "received" : "pending",
  detail: index === 0 ? { stops: ["Durango", null], packageCount: 3 } : {}
})));
warehouses.insert({ _key: "western", city: "Durango" });
depots.insert({ _key: "overflow", city: "Boise" });
graphs._create("registry", [graphs._relation("routes", ["shipments"], ["warehouses"])], ["depots"]);
db.routes.insert({ _key: "audit", _from: "shipments/001", _to: "warehouses/western" });
db.routes.insert({ _key: "dangling", _from: "shipments/001", _to: "warehouses/missing" });
// A user-defined AQL function for the Services view.
require("@arangodb/aql/functions").register("COWBOY::DOUBLE", function (value) { return value * 2; }, true);
db._useDatabase("_system");
users.save("cowboy_reader", "cowboy-arango-fixture", true);
users.grantDatabase("cowboy_reader", "cowboy_arango_fixture", "ro");
