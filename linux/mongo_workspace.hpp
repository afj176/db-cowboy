#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"
#include "mongo_search.hpp"

#include <mongoc/mongoc.h>
#include <json-glib/json-glib.h>
#include <gio/gio.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

class MongoWorkspace {
public:
    struct ViewField {
        std::string name, type, value;
        std::vector<ViewField> children;
    };
    struct Document { std::string title, json; };
    struct Source { std::string name; bool view; };
    enum class DocumentOrder : int { server = 0, ascending = 1, descending = -1 };
    struct Preview { std::vector<Document> documents; bool limited = false; };
    struct StagePreview { unsigned number; bool output; };

private:
    struct Driver {
        Driver() { mongoc_init(); }
        ~Driver() { mongoc_cleanup(); }
    };
    struct FreeBson { void operator()(bson_t* value) const { bson_destroy(value); } };
    using Bson = std::unique_ptr<bson_t, FreeBson>;
    using MongoClient = std::unique_ptr<mongoc_client_t, decltype(&mongoc_client_destroy)>;
    using MongoDatabase = std::unique_ptr<mongoc_database_t, decltype(&mongoc_database_destroy)>;
    MongoClient client{nullptr, mongoc_client_destroy};
    MongoDatabase database{nullptr, mongoc_database_destroy};
    std::string databaseName;

    static Bson parse(std::string_view text) {
        bson_error_t error{};
        Bson document(bson_new_from_json(reinterpret_cast<const uint8_t*>(text.data()), text.size(), &error));
        if (!document) throw std::invalid_argument("Enter valid MongoDB Extended JSON.");
        return document;
    }

    static JsonNode* parseRoot(JsonParser* parser, const std::string& text) {
        if (!json_parser_load_from_data(parser, text.data(), text.size(), nullptr))
            throw std::invalid_argument("Enter valid MongoDB Extended JSON.");
        return json_parser_get_root(parser);
    }

    static void validate(bson_iter_t entries) {
        static const std::set<std::string_view> disabled{
            "$out", "$merge", "$where", "$function", "$accumulator", "$eval", "$mapReduce"
        };
        while (bson_iter_next(&entries)) {
            const auto type = bson_iter_type(&entries);
            if (disabled.contains(bson_iter_key(&entries)) || type == BSON_TYPE_CODE || type == BSON_TYPE_CODEWSCOPE)
                throw std::invalid_argument("This workspace blocks write stages and server-side JavaScript.");
            bson_iter_t children;
            if (bson_iter_recurse(&entries, &children)) validate(children);
        }
    }

    static Bson filter(const std::string& text) {
        if (text.find_first_not_of(" \t\r\n") == std::string::npos) return Bson(bson_new());
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        auto root = parseRoot(parser.get(), text);
        if (!JSON_NODE_HOLDS_OBJECT(root)) throw std::invalid_argument("A find filter must be a JSON object.");
        auto document = parse(text);
        bson_iter_t entries;
        if (bson_iter_init(&entries, document.get())) validate(entries);
        return document;
    }

    static Bson pipeline(const std::string& text, std::optional<StagePreview> preview = {}) {
        static const std::set<std::string_view> reads{
            "$match", "$project", "$set", "$addFields", "$unset", "$sort", "$skip", "$limit", "$group",
            "$count", "$unwind", "$replaceRoot", "$replaceWith", "$sample", "$facet", "$lookup",
            "$unionWith", "$graphLookup", "$bucket", "$bucketAuto", "$sortByCount", "$setWindowFields",
            "$densify", "$fill", "$redact"
        };
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        auto root = parseRoot(parser.get(), text);
        if (!JSON_NODE_HOLDS_ARRAY(root)) throw std::invalid_argument("An aggregation pipeline must be a JSON array.");
        auto input = parse("{\"pipeline\":" + text + "}");
        bson_iter_t outer, array;
        bson_iter_init_find(&outer, input.get(), "pipeline");
        bson_iter_recurse(&outer, &array);
        Bson stages(bson_new());
        unsigned position = 0;
        while (bson_iter_next(&array)) {
            bson_iter_t stage;
            if (!BSON_ITER_HOLDS_DOCUMENT(&array) || !bson_iter_recurse(&array, &stage))
                throw std::invalid_argument("Use one supported read-only stage per pipeline entry.");
            auto fields = stage;
            if (!bson_iter_next(&fields) || !reads.contains(bson_iter_key(&fields)) || bson_iter_next(&fields))
                throw std::invalid_argument("Use one supported read-only stage per pipeline entry. Write stages are disabled.");
            validate(stage);
            ++position;
            if (!preview || position < preview->number || (preview->output && position == preview->number)) {
                const auto key = std::to_string(position - 1);
                if (!bson_append_iter(stages.get(), key.c_str(), -1, &array))
                    throw std::invalid_argument("The aggregation pipeline exceeds MongoDB's BSON size limit.");
            }
        }
        if (preview && (preview->number == 0 || preview->number > position))
            throw std::invalid_argument("Choose a stage number in the current pipeline.");
        const auto count = preview ? preview->number - !preview->output : position;
        bson_t limit = BSON_INITIALIZER;
        BSON_APPEND_INT32(&limit, "$limit", 51);
        const auto appended = BSON_APPEND_DOCUMENT(stages.get(), std::to_string(count).c_str(), &limit);
        bson_destroy(&limit);
        if (!appended) throw std::invalid_argument("The aggregation pipeline exceeds MongoDB's BSON size limit.");
        return stages;
    }

    static std::string canonical(const bson_t* value) {
        std::unique_ptr<char, decltype(&bson_free)> json(bson_as_canonical_extended_json(value, nullptr), bson_free);
        if (!json) throw std::runtime_error("MongoDB returned a document that could not be displayed.");
        return json.get();
    }

    static const char* typeName(bson_type_t type) {
        switch (type) {
        case BSON_TYPE_DOUBLE: return "Double";
        case BSON_TYPE_UTF8: return "String";
        case BSON_TYPE_DOCUMENT: return "Document";
        case BSON_TYPE_ARRAY: return "Array";
        case BSON_TYPE_BINARY: return "Binary";
        case BSON_TYPE_OID: return "ObjectId";
        case BSON_TYPE_BOOL: return "Boolean";
        case BSON_TYPE_DATE_TIME: return "Date";
        case BSON_TYPE_NULL: return "Null";
        case BSON_TYPE_REGEX: return "Regular expression";
        case BSON_TYPE_INT32: return "Int32";
        case BSON_TYPE_INT64: return "Int64";
        case BSON_TYPE_DECIMAL128: return "Decimal128";
        case BSON_TYPE_TIMESTAMP: return "Timestamp";
        default: return "BSON value";
        }
    }

    static std::string valueJson(const bson_iter_t& field, size_t limit) {
        bson_t value = BSON_INITIALIZER;
        bson_append_iter(&value, "value", -1, &field);
        auto text = canonical(&value);
        bson_destroy(&value);
        // Strip only the wrapper generated above, leaving the BSON type annotation intact.
        const auto start = text.find(':') + 1;
        text = text.substr(start, text.rfind('}') - start);
        auto first = text.find_first_not_of(' ');
        auto last = text.find_last_not_of(' ');
        if (first == std::string::npos) return {};
        text = text.substr(first, last - first + 1);
        if (text.size() <= limit) return text;
        const char* boundary = text.c_str() + limit;
        while ((static_cast<unsigned char>(*boundary) & 0xc0) == 0x80) --boundary;
        return text.substr(0, boundary - text.c_str()) + "…";
    }

    static std::vector<ViewField> inspectFields(bson_iter_t fields, int depth, int& remaining, bool array = false) {
        std::vector<ViewField> result;
        while (bson_iter_next(&fields)) {
            if (remaining <= 0 || depth >= 12) {
                result.push_back({"Preview limited", "", "Copy Extended JSON for the full document.", {}});
                break;
            }
            --remaining;
            const auto type = bson_iter_type(&fields);
            ViewField field{array ? "[" + std::string(bson_iter_key(&fields)) + "]" : bson_iter_key(&fields), typeName(type), {}, {}};
            bson_iter_t nested;
            if (bson_iter_recurse(&fields, &nested)) field.children = inspectFields(nested, depth + 1, remaining, type == BSON_TYPE_ARRAY);
            else field.value = valueJson(fields, 220);
            result.push_back(std::move(field));
        }
        return result;
    }

public:
    MongoWorkspace(const std::string& address, std::string name) {
        static const Driver driver;
        if (!address.starts_with("mongodb://") && !address.starts_with("mongodb+srv://"))
            throw std::invalid_argument("Enter a mongodb:// or mongodb+srv:// connection URI.");
        bson_error_t error{};
        std::unique_ptr<mongoc_uri_t, decltype(&mongoc_uri_destroy)> uri(mongoc_uri_new_with_error(address.c_str(), &error), mongoc_uri_destroy);
        if (!uri) throw std::invalid_argument("Check the MongoDB URI and connection options.");
        if (name.empty()) if (auto value = mongoc_uri_get_database(uri.get())) name = value;
        if (name.empty()) throw std::invalid_argument("Choose a database or include one in the URI.");
        if (name.find_first_of("/\\.\" $") != std::string::npos) throw std::invalid_argument("Enter a valid MongoDB database name.");
        for (const auto* option : {MONGOC_URI_CONNECTTIMEOUTMS, MONGOC_URI_SERVERSELECTIONTIMEOUTMS, MONGOC_URI_SOCKETTIMEOUTMS})
            mongoc_uri_set_option_as_int32(uri.get(), option, 10000);
        mongoc_uri_set_option_as_bool(uri.get(), MONGOC_URI_RETRYWRITES, false);
        client.reset(mongoc_client_new_from_uri(uri.get()));
        if (!client) throw std::runtime_error("Could not initialize the MongoDB client.");
        mongoc_client_set_appname(client.get(), "DB Cowboy");
        database.reset(mongoc_client_get_database(client.get(), name.c_str()));
        databaseName = std::move(name);
    }

    const std::string& name() const { return databaseName; }
    // The driver handles, for the reads in mongo_extras.hpp (change streams, time series, GridFS, index health).
    mongoc_client_t* clientHandle() const { return client.get(); }
    mongoc_database_t* databaseHandle() const { return database.get(); }

    // Saved connections (README, Saved connections). mongodb+srv:// and multi-host seed lists are outside GUri's
    // grammar, so the user information is cut textually and checked against the MongoDB driver's own parser.
    static std::pair<size_t, size_t> authority(const std::string& address) {
        if (!address.starts_with("mongodb://") && !address.starts_with("mongodb+srv://"))
            throw std::invalid_argument("Enter a mongodb:// or mongodb+srv:// connection URI.");
        bson_error_t error{};
        std::unique_ptr<mongoc_uri_t, decltype(&mongoc_uri_destroy)> uri(mongoc_uri_new_with_error(address.c_str(), &error), mongoc_uri_destroy);
        if (!uri) throw std::invalid_argument("Check the MongoDB URI and connection options.");
        const auto start = address.find("://") + 3;
        const auto end = address.find_first_of("/?", start);
        return {start, end == std::string::npos ? address.size() : end};
    }

    static SplitAddress splitPassword(const std::string& address) {
        const auto [start, end] = authority(address);
        const auto at = address.rfind('@', end - 1);
        if (at == std::string::npos || at < start) return {address, {}};
        const auto colon = address.find(':', start);
        if (colon == std::string::npos || colon > at) return {address, {}};
        const auto encoded = address.substr(colon + 1, at - colon - 1);
        std::unique_ptr<char, decltype(&g_free)> password(g_uri_unescape_string(encoded.c_str(), nullptr), g_free);
        if (!password) throw std::invalid_argument("The password in this MongoDB URI is not valid percent-encoding.");
        bson_error_t error{};
        std::unique_ptr<mongoc_uri_t, decltype(&mongoc_uri_destroy)> uri(mongoc_uri_new_with_error(address.c_str(), &error), mongoc_uri_destroy);
        if (!uri || g_strcmp0(mongoc_uri_get_password(uri.get()), password.get()) != 0)
            throw std::invalid_argument("Check the MongoDB URI's user name and password encoding.");
        return {address.substr(0, colon) + address.substr(at), password.get()};
    }

    static std::string withPassword(const std::string& address, const std::string& password) {
        if (password.empty()) return address;
        const auto [start, end] = authority(address);
        const auto at = address.rfind('@', end - 1);
        if (at == std::string::npos || at < start)
            throw std::invalid_argument("Add a user name to this MongoDB address before giving a password.");
        std::unique_ptr<char, decltype(&g_free)> encoded(g_uri_escape_string(password.c_str(), nullptr, false), g_free);
        return address.substr(0, at) + ":" + encoded.get() + address.substr(at);
    }

    static bool signsIn(const std::string& address) {
        const auto [start, end] = authority(address);
        const auto at = address.rfind('@', end - 1);
        return at != std::string::npos && at >= start;
    }

    // Runs an admin command; returns the reply as a JSON object node, or null with the server's error code.
    std::pair<std::unique_ptr<JsonNode, decltype(&json_node_unref)>, uint32_t> adminCommand(const char* json) const {
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> none(nullptr, json_node_unref);
        bson_error_t failure;
        std::unique_ptr<bson_t, decltype(&bson_destroy)> command(bson_new_from_json(reinterpret_cast<const uint8_t*>(json), -1, &failure), bson_destroy);
        if (!command) return {std::move(none), 0};
        bson_t reply;
        const bool ok = mongoc_client_command_simple(client.get(), "admin", command.get(), nullptr, &reply, &failure);
        if (!ok) { bson_destroy(&reply); return {std::move(none), failure.code}; }
        std::unique_ptr<char, decltype(&bson_free)> text(bson_as_relaxed_extended_json(&reply, nullptr), bson_free);
        bson_destroy(&reply);
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!text || !json_parser_load_from_data(parser.get(), text.get(), -1, nullptr)) return {std::move(none), 0};
        return {std::unique_ptr<JsonNode, decltype(&json_node_unref)>(json_node_copy(json_parser_get_root(parser.get())), json_node_unref), 0};
    }

    static std::string field(JsonNode* node, std::initializer_list<const char*> path) {
        for (const auto* part : path) {
            if (!node || !JSON_NODE_HOLDS_OBJECT(node)) return "";
            node = json_object_get_member(json_node_get_object(node), part);
        }
        if (!node) return "";
        if (JSON_NODE_HOLDS_OBJECT(node)) {
            for (const auto* wrapper : {"$numberLong", "$date"})
                if (auto inner = json_object_get_member(json_node_get_object(node), wrapper); inner && JSON_NODE_HOLDS_VALUE(inner))
                    return json_node_get_value_type(inner) == G_TYPE_STRING ? json_node_get_string(inner) : "";
            return "";
        }
        if (!JSON_NODE_HOLDS_VALUE(node)) return "";
        switch (json_node_get_value_type(node)) {
            case G_TYPE_STRING: return json_node_get_string(node);
            case G_TYPE_INT64: return std::to_string(json_node_get_int(node));
            case G_TYPE_BOOLEAN: return json_node_get_boolean(node) ? "true" : "false";
            case G_TYPE_DOUBLE: { std::unique_ptr<char, decltype(&g_free)> text(g_strdup_printf("%g", json_node_get_double(node)), g_free); return text.get(); }
            default: return "";
        }
    }

    // Version, role and replica set from hello and buildInfo; uptime, connections and operation counts from
    // serverStatus when the account may read it; and this account's running operations from $currentOp.
    ServerOverview serverStatus(GCancellable* cancel = nullptr) const {
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("Cancelled.");
        auto [hello, helloCode] = adminCommand(R"({"hello": 1})");
        if (!hello) throw std::runtime_error("MongoDB did not answer. Check the endpoint, TLS, and credentials.");
        auto [build, buildCode] = adminCommand(R"({"buildInfo": 1})");
        auto [status, statusCode] = adminCommand(R"({"serverStatus": 1})");
        (void)helloCode; (void)buildCode; (void)statusCode;
        const bool primary = field(hello.get(), {"isWritablePrimary"}) == "true" || field(hello.get(), {"ismaster"}) == "true";
        const auto setName = field(hello.get(), {"setName"});
        const auto role = primary ? (setName.empty() ? "Standalone" : "Primary") : field(hello.get(), {"secondary"}) == "true" ? "Secondary" : "Other member";
        std::string counters;
        if (status) for (const auto* name : {"query", "insert", "update", "delete", "getmore", "command"})
            counters += (counters.empty() ? "" : " · ") + std::string(name) + " " + field(status.get(), {"opcounters", name});
        ServerOverview overview;
        overview.facts = ServerFacts::kept({
            {"Version", field(build.get(), {"version"})}, {"Role", role}, {"Replica set", setName},
            {"Up for", status ? ServerFacts::uptime(ServerFacts::number(field(status.get(), {"uptime"}))) : ""},
            {"Connections", status ? field(status.get(), {"connections", "current"}) + " open · " + field(status.get(), {"connections", "available"}) + " available" : ""},
            {"Operations since start", counters},
            {"Memory in use", status ? field(status.get(), {"mem", "resident"}) + " MB" : ""},
            {"Server status", status ? "" : "Uptime, connections and counters need the clusterMonitor role."}});
        overview.activity.columns = {"Operation", "Type", "Namespace", "Seconds", "Client", "Description"};
        auto [current, currentCode] = adminCommand(R"({"aggregate": 1, "pipeline": [{"$currentOp": {"allUsers": false, "idleConnections": false}}, {"$limit": 100}], "cursor": {}})");
        if (current) {
            auto cursorNode = JSON_NODE_HOLDS_OBJECT(current.get()) ? json_object_get_member(json_node_get_object(current.get()), "cursor") : nullptr;
            auto batch = cursorNode && JSON_NODE_HOLDS_OBJECT(cursorNode) ? json_object_get_member(json_node_get_object(cursorNode), "firstBatch") : nullptr;
            if (batch && JSON_NODE_HOLDS_ARRAY(batch)) {
                auto items = json_node_get_array(batch);
                for (guint i = 0; i < json_array_get_length(items); ++i) {
                    auto op = json_array_get_element(items, i);
                    std::string description = field(op, {"desc"});
                    if (auto command = JSON_NODE_HOLDS_OBJECT(op) ? json_object_get_member(json_node_get_object(op), "command") : nullptr) {
                        std::unique_ptr<char, decltype(&g_free)> text(json_to_string(command, false), g_free);
                        description = text.get();
                        if (g_utf8_strlen(description.c_str(), -1) > 300)
                            description = description.substr(0, static_cast<size_t>(g_utf8_offset_to_pointer(description.c_str(), 300) - description.c_str())) + "…";
                    }
                    overview.activity.rows.push_back({field(op, {"opid"}), field(op, {"op"}), field(op, {"ns"}), field(op, {"secs_running"}), field(op, {"client"}), description});
                    overview.activity.nullColumns.push_back(std::vector<bool>(6, false));
                }
            }
            overview.note = "Operations this account is running now. Other users' operations need the inprog privilege.";
        } else {
            overview.note = "Running operations are unavailable (server code " + std::to_string(currentCode) + ").";
        }
        return overview;
    }

    std::vector<Source> refreshCollections(GCancellable* cancel = nullptr) {
        bson_t options = BSON_INITIALIZER;
        BSON_APPEND_BOOL(&options, "authorizedCollections", true);
        BSON_APPEND_BOOL(&options, "nameOnly", true);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_database_find_collections_with_opts(database.get(), &options), mongoc_cursor_destroy);
        bson_destroy(&options);
        std::vector<Source> visible;
        const bson_t* object = nullptr;
        while (nextDocument(cursor.get(), &object, cancel)) {
            bson_iter_t name, type;
            if (bson_iter_init_find(&name, object, "name") && BSON_ITER_HOLDS_UTF8(&name) &&
                bson_iter_init_find(&type, object, "type") && BSON_ITER_HOLDS_UTF8(&type)) {
                visible.push_back({bson_iter_utf8(&name, nullptr), std::string_view(bson_iter_utf8(&type, nullptr)) == "view"});
            }
        }
        bson_error_t error{};
        if (mongoc_cursor_error(cursor.get(), &error))
            throw std::runtime_error("MongoDB could not list collections and views. Check the endpoint, TLS, and credentials.");
        std::ranges::sort(visible, {}, &Source::name);
        return visible;
    }

    Preview read(const std::string& name, const std::string& query, bool aggregate, std::optional<StagePreview> preview = {},
                 DocumentOrder order = DocumentOrder::server, int32_t offset = 0, GCancellable* cancel = nullptr) {
        if (name.empty() || name.find('\0') != std::string::npos) throw std::invalid_argument("Select a valid collection.");
        if (offset < 0 || (offset > 0 && (aggregate || order == DocumentOrder::server)))
            throw std::invalid_argument("Paging requires documents sorted by _id.");
        const auto input = aggregate ? pipeline(query, preview) : filter(query);
        std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)> collection(
            mongoc_database_get_collection(database.get(), name.c_str()), mongoc_collection_destroy);
        bson_t options = BSON_INITIALIZER;
        BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
        BSON_APPEND_INT32(&options, "batchSize", 16);
        if (!aggregate) {
            BSON_APPEND_INT32(&options, "limit", 51);
            if (offset > 0) BSON_APPEND_INT32(&options, "skip", offset);
            if (order != DocumentOrder::server) {
                bson_t sort;
                BSON_APPEND_DOCUMENT_BEGIN(&options, "sort", &sort);
                BSON_APPEND_INT32(&sort, "_id", static_cast<int>(order));
                bson_append_document_end(&options, &sort);
            }
        }
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            aggregate ? mongoc_collection_aggregate(collection.get(), MONGOC_QUERY_NONE, input.get(), &options, nullptr)
                      : mongoc_collection_find_with_opts(collection.get(), input.get(), &options, nullptr),
            mongoc_cursor_destroy);
        bson_destroy(&options);
        return previewCursor(cursor.get(), false, offset, cancel);
    }

    // A random sample of a collection's documents as canonical Extended JSON, for the schema map, and the estimated
    // document count. $sample reads only; a view is sampled through its own pipeline.
    std::pair<std::vector<std::string>, long long> sample(const std::string& name, int size, GCancellable* cancel = nullptr) {
        if (name.empty() || name.find('\0') != std::string::npos) throw std::invalid_argument("Select a valid collection.");
        std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)> collection(
            mongoc_database_get_collection(database.get(), name.c_str()), mongoc_collection_destroy);
        bson_t countOptions = BSON_INITIALIZER;
        BSON_APPEND_INT32(&countOptions, "maxTimeMS", 10000);
        const auto estimated = mongoc_collection_estimated_document_count(collection.get(), &countOptions, nullptr, nullptr, nullptr);
        bson_destroy(&countOptions);
        const auto stages = "[{\"$sample\": {\"size\": " + std::to_string(size) + "}}]";
        bson_error_t failure{};
        std::unique_ptr<bson_t, decltype(&bson_destroy)> input(
            bson_new_from_json(reinterpret_cast<const uint8_t*>(stages.c_str()), -1, &failure), bson_destroy);
        bson_t options = BSON_INITIALIZER;
        BSON_APPEND_INT32(&options, "maxTimeMS", 30000);
        BSON_APPEND_INT32(&options, "batchSize", 200);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_collection_aggregate(collection.get(), MONGOC_QUERY_NONE, input.get(), &options, nullptr), mongoc_cursor_destroy);
        bson_destroy(&options);
        std::vector<std::string> documents;
        size_t bytes = 0;
        const bson_t* document = nullptr;
        while (bytes <= 64U * 1024 * 1024 && nextDocument(cursor.get(), &document, cancel)) {
            documents.push_back(canonical(document));
            bytes += documents.back().size();
        }
        bson_error_t error{};
        if (mongoc_cursor_error(cursor.get(), &error))
            throw std::runtime_error("MongoDB declined the sample (code " + std::to_string(error.code) + ").");
        return {std::move(documents), std::max<long long>(estimated, static_cast<long long>(documents.size()))};
    }

    // Whether a name is a view rather than a collection; throws when it's neither any more.
    bool isView(const std::string& name, GCancellable* cancel) const {
        if (name.empty() || name.find('\0') != std::string::npos) throw std::invalid_argument("Select a valid collection.");
        bson_t options = BSON_INITIALIZER, filter;
        BSON_APPEND_DOCUMENT_BEGIN(&options, "filter", &filter);
        BSON_APPEND_UTF8(&filter, "name", name.c_str());
        bson_append_document_end(&options, &filter);
        BSON_APPEND_BOOL(&options, "authorizedCollections", true);
        BSON_APPEND_BOOL(&options, "nameOnly", true);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_database_find_collections_with_opts(database.get(), &options), mongoc_cursor_destroy);
        bson_destroy(&options);
        const bson_t* found = nullptr;
        if (!nextDocument(cursor.get(), &found, cancel)) throw std::invalid_argument("Select an available collection or view.");
        bson_iter_t type;
        return bson_iter_init_find(&type, found, "type") && BSON_ITER_HOLDS_UTF8(&type) && std::string_view(bson_iter_utf8(&type, nullptr)) == "view";
    }

    // Runs an aggregation built here and returns each document as relaxed Extended JSON; a server error comes back as
    // its message and code for the caller to explain.
    struct Aggregated { std::vector<std::string> documents; std::string error; uint32_t code = 0; };
    Aggregated aggregateJson(const std::string& name, const std::string& stages, int32_t maxTime, int32_t batch, GCancellable* cancel) const {
        const auto input = parse(stages);
        std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)> collection(
            mongoc_database_get_collection(database.get(), name.c_str()), mongoc_collection_destroy);
        bson_t options = BSON_INITIALIZER;
        BSON_APPEND_INT32(&options, "maxTimeMS", maxTime);
        BSON_APPEND_INT32(&options, "batchSize", batch);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_collection_aggregate(collection.get(), MONGOC_QUERY_NONE, input.get(), &options, nullptr), mongoc_cursor_destroy);
        bson_destroy(&options);
        Aggregated result;
        const bson_t* document = nullptr;
        while (result.documents.size() < 500 && nextDocument(cursor.get(), &document, cancel)) {
            std::unique_ptr<char, decltype(&bson_free)> json(bson_as_relaxed_extended_json(document, nullptr), bson_free);
            if (json) result.documents.emplace_back(json.get());
        }
        bson_error_t error{};
        if (mongoc_cursor_error(cursor.get(), &error)) { result.error = error.message; result.code = error.code ? error.code : 1; }
        return result;
    }

    // A collection's Atlas Search and Vector Search indexes (README, MongoDB search). A server without search (no
    // mongot) answers with an error, which becomes the note.
    MongoSearch::Reading searchIndexes(const std::string& name, GCancellable* cancel = nullptr) const {
        if (isView(name, cancel)) throw std::invalid_argument("Select a collection to see its search indexes.");
        MongoSearch::Reading reading;
        reading.collection = name;
        const auto listed = aggregateJson(name, "[{\"$listSearchIndexes\": {}}]", 10000, 100, cancel);
        if (listed.code) {
            if (!MongoSearch::notEnabled(listed.error, listed.code))
                throw std::runtime_error("MongoDB declined the search index list (code " + std::to_string(listed.code) + ").");
            reading.note = MongoSearch::unavailable;
            return reading;
        }
        for (const auto& text : listed.documents) {
            std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
            if (!json_parser_load_from_data(parser.get(), text.c_str(), -1, nullptr)) continue;
            auto root = json_parser_get_root(parser.get());
            if (root && JSON_NODE_HOLDS_OBJECT(root) && reading.indexes.size() < 100) reading.indexes.push_back(MongoSearch::read(json_node_get_object(root)));
        }
        std::ranges::sort(reading.indexes, {}, &MongoSearch::Index::name);
        return reading;
    }

    // $search with words, or $vectorSearch with a vector in brackets, on one search index, best first, with each hit's
    // score from $meta (README, MongoDB search). Only reads.
    SearchHits::Search search(const std::string& name, const MongoSearch::Index& index, const std::string& input, int limit, GCancellable* cancel = nullptr) const {
        if (isView(name, cancel)) throw std::invalid_argument("Select a collection to search.");
        const auto first = input.find_first_not_of(" \t\r\n"), last = input.find_last_not_of(" \t\r\n");
        const auto query = first == std::string::npos ? "" : input.substr(first, last - first + 1);
        if (query.empty()) throw std::invalid_argument("Enter words to search for, or a vector like [0.1, 0.2].");
        limit = std::clamp(limit, 1, 100);
        const bool vector = query.front() == '[';
        if (vector != (index.type == "vectorSearch"))
            throw std::invalid_argument(vector ? index.name + " is an Atlas Search index; search it with words."
                                               : index.name + " is a Vector Search index; search it with a vector like [0.1, 0.2].");
        std::string stages = "[" + (vector ? MongoSearch::vectorStage(index, SearchHits::parseVector(query), limit) : MongoSearch::textStage(index.name, query));
        if (!vector) stages += ", {\"$limit\": " + std::to_string(limit) + "}";
        stages += std::string(", {\"$addFields\": {\"__score\": {\"$meta\": \"") + (vector ? "vectorSearchScore" : "searchScore") + "\"}}}";
        for (const auto& path : index.vectors) stages += ", {\"$unset\": " + MongoSearch::quote(path.path) + "}";
        stages += "]";
        const auto started = g_get_monotonic_time();
        const auto found = aggregateJson(name, stages, 15000, limit, cancel);
        if (found.code) {
            if (MongoSearch::notEnabled(found.error, found.code)) throw std::invalid_argument(MongoSearch::unavailable);
            throw std::invalid_argument("MongoDB couldn't run that search: " + found.error);
        }
        SearchHits::Search result{vector ? "Vector" : "Text", name + " (" + index.name + ")", query, vector ? "vectorSearchScore" : "searchScore", false, {}, 0};
        for (const auto& text : found.documents) {
            std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
            if (!json_parser_load_from_data(parser.get(), text.c_str(), -1, nullptr)) continue;
            auto root = json_parser_get_root(parser.get());
            if (!root || !JSON_NODE_HOLDS_OBJECT(root)) continue;
            auto document = json_node_get_object(root);
            SearchHits::Hit hit;
            hit.key = MongoSearch::label(document);
            hit.label = SearchHits::clip(hit.key, 60);
            if (json_object_has_member(document, "__score")) hit.score = MongoSearch::number(json_object_get_member(document, "__score")).value_or(0);
            std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(document), g_list_free);
            for (auto item = members.get(); item && hit.fields.size() < 6; item = item->next) {
                const std::string member = static_cast<const char*>(item->data);
                if (member == "_id" || member == "__score") continue;
                hit.fields.emplace_back(member, SearchHits::clip(MongoSearch::text(document, member.c_str()), 160));
            }
            result.hits.push_back(std::move(hit));
        }
        result.milliseconds = SearchHits::since(started);
        return result;
    }

    Preview indexes(const std::string& name, GCancellable* cancel = nullptr) {
        if (name.empty() || name.find('\0') != std::string::npos) throw std::invalid_argument("Select a valid collection.");
        std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)> collection(
            mongoc_database_get_collection(database.get(), name.c_str()), mongoc_collection_destroy);
        bson_t options = BSON_INITIALIZER;
        BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_collection_find_indexes_with_opts(collection.get(), &options), mongoc_cursor_destroy);
        bson_destroy(&options);
        return previewCursor(cursor.get(), true, 0, cancel);
    }

    Preview validation(const std::string& name, GCancellable* cancel = nullptr) {
        if (name.empty() || name.find('\0') != std::string::npos) throw std::invalid_argument("Select a valid collection.");
        bson_t options = BSON_INITIALIZER, filter;
        BSON_APPEND_DOCUMENT_BEGIN(&options, "filter", &filter);
        BSON_APPEND_UTF8(&filter, "name", name.c_str());
        bson_append_document_end(&options, &filter);
        BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_database_find_collections_with_opts(database.get(), &options), mongoc_cursor_destroy);
        bson_destroy(&options);
        const bson_t* collection = nullptr;
        if (!nextDocument(cursor.get(), &collection, cancel)) {
            bson_error_t error{};
            if (mongoc_cursor_error(cursor.get(), &error))
                throw std::runtime_error("MongoDB declined the validation metadata request (code " + std::to_string(error.code) + ").");
            throw std::runtime_error("The collection is no longer available. Refresh the collection list.");
        }
        Bson settings(bson_new());
        bson_iter_t configuration, field;
        if (bson_iter_init_find(&configuration, collection, "options") && BSON_ITER_HOLDS_DOCUMENT(&configuration) &&
            bson_iter_recurse(&configuration, &field)) {
            while (bson_iter_next(&field)) {
                const std::string_view key = bson_iter_key(&field);
                bson_iter_t rules;
                if (key == "validationLevel" || key == "validationAction" ||
                    (key == "validator" && BSON_ITER_HOLDS_DOCUMENT(&field) && bson_iter_recurse(&field, &rules) && bson_iter_next(&rules)))
                    bson_append_iter(settings.get(), bson_iter_key(&field), -1, &field);
            }
        }
        Preview result;
        if (!bson_empty(settings.get())) result.documents.push_back({"Collection validation", canonical(settings.get())});
        return result;
    }

private:
    static bool nextDocument(mongoc_cursor_t* cursor, const bson_t** document, GCancellable* cancel) {
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("MongoDB operation stopped.");
        const bool available = mongoc_cursor_next(cursor, document);
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("MongoDB operation stopped.");
        return available;
    }

    static Preview previewCursor(mongoc_cursor_t* cursor, bool indexes, int32_t offset, GCancellable* cancel) {
        Preview result;
        size_t bytes = 0;
        const bson_t* document = nullptr;
        while (nextDocument(cursor, &document, cancel)) {
            bytes += document->len;
            if (result.documents.size() >= (indexes ? 64U : 50U) || (!result.documents.empty() && bytes > 12 * 1024 * 1024)) {
                result.limited = true;
                break;
            }
            bson_iter_t id;
            auto title = std::string(indexes ? "Index " : "Document ") + std::to_string(offset + result.documents.size() + 1);
            if (bson_iter_init_find(&id, document, indexes ? "name" : "_id")) {
                if (indexes && BSON_ITER_HOLDS_UTF8(&id)) title = bson_iter_utf8(&id, nullptr);
                else if (!indexes && !BSON_ITER_HOLDS_DOCUMENT(&id) && !BSON_ITER_HOLDS_ARRAY(&id)) title = valueJson(id, 100);
            }
            result.documents.push_back({std::move(title), canonical(document)});
        }
        bson_error_t error{};
        if (mongoc_cursor_error(cursor, &error))
            throw std::runtime_error("MongoDB declined the query (code " + std::to_string(error.code) + ").");
        return result;
    }

public:
    static std::vector<ViewField> inspect(const std::string& json) {
        const auto document = parse(json);
        bson_iter_t fields;
        int limit = 2000;
        return bson_iter_init(&fields, document.get()) ? inspectFields(fields, 0, limit) : std::vector<ViewField>{};
    }
};
