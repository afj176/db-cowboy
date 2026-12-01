// Reviewed document edits (README, ArangoDB): the cowboy_edits database with a document and an edge collection, a
// writer with rw on it only, and ro for the existing cowboy_reader. Runs after arango.js (which creates cowboy_reader).
// The checks reset the documents themselves through cowboy_writer, so they can run again on the same servers; the
// documents below are the starting state they reset to.
const { db } = require("@arangodb");
const users = require("@arangodb/users");

db._useDatabase("_system");
if (db._databases().includes("cowboy_edits")) db._dropDatabase("cowboy_edits");
db._createDatabase("cowboy_edits");
db._useDatabase("cowboy_edits");
const parcels = db._create("parcels");
const depots = db._create("depots");
const routes = db._createEdgeCollection("routes");
parcels.insert([
  { _key: "saddle", label: "Saddle", weight: 2.5, tags: ["leather", "brown"], dims: { w: 40, h: 30 }, active: true, note: null },
  { _key: "lasso", label: "Lasso", weight: 0.1, tags: [], dims: { length: 12 } },
  { _key: "spurs", label: "Spurs" }
]);
depots.insert([{ _key: "north", city: "Durango" }, { _key: "south", city: "Boise" }]);
routes.insert([
  { _key: "saddle-north", _from: "parcels/saddle", _to: "depots/north", miles: 12 },
  { _key: "lasso-south", _from: "parcels/lasso", _to: "depots/south", miles: 40 }
]);

db._useDatabase("_system");
if (!users.exists("cowboy_writer")) users.save("cowboy_writer", "cowboy-arango-writer", true);
users.grantDatabase("cowboy_writer", "cowboy_edits", "rw");
users.grantCollection("cowboy_writer", "cowboy_edits", "*", "rw");
// The reader may browse cowboy_edits; applying edits as the reader is refused.
users.grantDatabase("cowboy_reader", "cowboy_edits", "ro");
users.grantCollection("cowboy_reader", "cowboy_edits", "*", "ro");
print("ArangoDB edits fixture ready.");
