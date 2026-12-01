#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"
#include "arango_services.hpp"
#include "arango_search.hpp"
#include "arango_queries.hpp"

#include <curl/curl.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

class ArangoWorkspace {
    using Json = std::unique_ptr<JsonNode, decltype(&json_node_unref)>;

public:
    struct Collection { std::string name; bool edge; };
    struct Edge { std::string collection; std::vector<std::string> from, to; };
    struct Graph { std::string name; std::vector<Edge> edges; std::vector<std::string> orphanCollections; };
    struct EdgeEndpoint {
        std::string collection, identifier;
        std::string filterValue() const {
            Json value(json_node_new(JSON_NODE_VALUE), json_node_unref);
            json_node_set_string(value.get(), identifier.c_str());
            return json(value.get(), false);
        }
    };
    struct Document { std::string name, json; std::optional<EdgeEndpoint> from, to; };
    struct Page { std::vector<Document> documents; bool more = false; };

    // AQL (README, ArangoDB): read-only queries checked by the server's own parser.
    static constexpr int aqlRowLimit = 100;
    /// What ArangoDB's parser reported: the collections a query names and the bind parameters it declares.
    struct AqlCheck { std::vector<std::string> collections, parameters; };
    struct AqlRow { std::string title, json; };
    struct AqlResult {
        std::vector<AqlRow> rows;
        bool more = false;
        double seconds = 0;
        int64_t scannedFull = 0, scannedIndex = 0;
        std::vector<std::string> warnings;
    };
    /// One step of an execution plan, in the order the server runs it. Cost is the running total; node is the plan node's id.
    struct AqlStep { int depth; std::string label, detail; double items, cost; bool fullScan; int node = 0; };
    struct AqlPlan {
        std::vector<AqlStep> steps;
        std::vector<std::string> rules, indexes, warnings;
        double cost = 0;
    };

private:
    struct Http {
        Http() { if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) throw std::runtime_error("Could not initialize HTTP."); }
        ~Http() { curl_global_cleanup(); }
    };
    static constexpr size_t responseLimit = 16 * 1024 * 1024;
    static constexpr int pageSize = 50;
    std::string root, credentials, identity, databaseName;

    static Json parse(const std::string& text) {
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), text.data(), text.size(), nullptr))
            throw std::invalid_argument("Check the JSON value or the server’s JSON response.");
        return Json(json_node_copy(json_parser_get_root(parser.get())), json_node_unref);
    }

    static JsonObject* object(JsonNode* node) {
        if (!node || !JSON_NODE_HOLDS_OBJECT(node)) throw std::runtime_error("ArangoDB returned an unexpected object.");
        return json_node_get_object(node);
    }

    static JsonArray* array(JsonObject* value, const char* key) {
        auto node = json_object_get_member(value, key);
        if (!node || !JSON_NODE_HOLDS_ARRAY(node)) throw std::runtime_error("ArangoDB returned an unexpected list.");
        return json_node_get_array(node);
    }

    static std::string string(JsonObject* value, const char* key) {
        auto node = json_object_get_member(value, key);
        return node && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING ?
            json_node_get_string(node) : "";
    }

    static std::string quote(const std::string& value) {
        std::unique_ptr<char, decltype(&g_free)> encoded(g_uri_escape_string(value.c_str(), nullptr, false), g_free);
        return encoded.get();
    }

    static std::string json(JsonNode* node, bool indent) {
        std::unique_ptr<char, decltype(&g_free)> text(json_to_string(node, indent), g_free);
        return text.get();
    }

    static std::optional<EdgeEndpoint> edgeEndpoint(const std::string& identifier) {
        const auto slash = identifier.find('/');
        if (identifier.size() > 1024 || identifier.find('\0') != std::string::npos || slash == std::string::npos ||
            slash == 0 || slash + 1 == identifier.size() || slash != identifier.rfind('/')) return std::nullopt;
        return EdgeEndpoint{identifier.substr(0, slash), identifier};
    }

    Json request(const std::string& path, const char* method, const std::string& body, GCancellable* cancel) const {
        static const Http http;
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
        if (!handle) throw std::runtime_error("Could not initialize the ArangoDB connection.");
        const auto url = root + path;
        auto headers = curl_slist_append(nullptr, "Accept: application/json");
        if (!body.empty()) headers = curl_slist_append(headers, "Content-Type: application/json");
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> cleanHeaders(headers, curl_slist_free_all);
        std::string buffer;
        curl_easy_setopt(handle.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(handle.get(), CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
        curl_easy_setopt(handle.get(), CURLOPT_USERPWD, credentials.c_str());
        curl_easy_setopt(handle.get(), CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(handle.get(), CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(handle.get(), CURLOPT_CONNECTTIMEOUT, 6L);
        curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT, 14L);
        curl_easy_setopt(handle.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(handle.get(), CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(handle.get(), CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(handle.get(), CURLOPT_CUSTOMREQUEST, method);
        curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, +[](char* data, size_t size, size_t count, void* context) -> size_t {
            auto& output = *static_cast<std::string*>(context);
            if (size != 0 && count > (responseLimit - output.size()) / size) return 0;
            const auto length = size * count;
            output.append(data, length);
            return length;
        });
        curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &buffer);
        if (cancel) {
            curl_easy_setopt(handle.get(), CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(handle.get(), CURLOPT_XFERINFOFUNCTION, +[](void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
                return g_cancellable_is_cancelled(G_CANCELLABLE(context)) ? 1 : 0;
            });
            curl_easy_setopt(handle.get(), CURLOPT_XFERINFODATA, cancel);
        }
        if (!body.empty()) {
            curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, body.data());
            curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
        }
        const auto status = curl_easy_perform(handle.get());
        if (status == CURLE_WRITE_ERROR) throw std::runtime_error("The ArangoDB response exceeded the preview limit.");
        if (status != CURLE_OK) throw std::runtime_error("Could not contact ArangoDB. Check the endpoint and TLS settings.");
        long code = 0;
        curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &code);
        if (code == 401 || code == 403) throw std::runtime_error("ArangoDB denied access. Check account and database permissions.");
        if (code < 200 || code >= 300) {
            if (const auto message = queryError(code, buffer)) throw std::runtime_error(*message);
            throw std::runtime_error("ArangoDB declined the request (HTTP " + std::to_string(code) + ").");
        }
        return parse(buffer);
    }

    static double number(JsonObject* value, const char* key) {
        auto node = json_object_get_member(value, key);
        if (!node || !JSON_NODE_HOLDS_VALUE(node)) return 0;
        const auto type = json_node_get_value_type(node);
        return type == G_TYPE_DOUBLE ? json_node_get_double(node) : type == G_TYPE_INT64 ? static_cast<double>(json_node_get_int(node)) : 0;
    }

    static std::vector<std::string> strings(JsonObject* value, const char* key) {
        std::vector<std::string> result;
        auto node = json_object_get_member(value, key);
        if (!node || !JSON_NODE_HOLDS_ARRAY(node)) return result;
        auto items = json_node_get_array(node);
        for (guint i = 0; i < json_array_get_length(items); ++i) {
            auto item = json_array_get_element(items, i);
            if (JSON_NODE_HOLDS_VALUE(item) && json_node_get_value_type(item) == G_TYPE_STRING) result.emplace_back(json_node_get_string(item));
        }
        return result;
    }

    static std::vector<std::string> warnings(JsonObject* holder) {
        std::vector<std::string> result;
        auto node = holder ? json_object_get_member(holder, "warnings") : nullptr;
        if (!node || !JSON_NODE_HOLDS_ARRAY(node)) return result;
        auto items = json_node_get_array(node);
        for (guint i = 0; i < json_array_get_length(items); ++i) {
            auto item = json_array_get_element(items, i);
            if (JSON_NODE_HOLDS_OBJECT(item)) {
                if (auto text = string(json_node_get_object(item), "message"); !text.empty()) result.push_back(std::move(text));
            }
        }
        return result;
    }

    static void checkText(const std::string& query) {
        if (query.find_first_not_of(" \t\r\n") == std::string::npos) throw std::invalid_argument("Enter an AQL query.");
        if (query.size() > 256 * 1024) throw std::invalid_argument("The AQL query is too large to send.");
    }

    /// The values for the parameters the query declares. Extra values are dropped.
    static JsonObject* bind(const AqlCheck& check, JsonNode* values) {
        auto given = json_node_get_object(values);
        auto result = json_object_new();
        for (const auto& name : check.parameters) {
            if (!json_object_has_member(given, name.c_str())) {
                json_object_unref(result);
                throw std::invalid_argument("Add a value for @" + name + " in the bind parameters.");
            }
            json_object_set_member(result, name.c_str(), json_node_copy(json_object_get_member(given, name.c_str())));
        }
        return result;
    }

    static std::string describe(JsonNode* value, size_t index) {
        if (JSON_NODE_HOLDS_OBJECT(value)) {
            auto item = json_node_get_object(value);
            if (auto id = string(item, "_id"); !id.empty()) return id;
            return "Object " + std::to_string(index + 1) + " · " + std::to_string(json_object_get_size(item)) + " fields";
        }
        if (JSON_NODE_HOLDS_ARRAY(value))
            return "Array " + std::to_string(index + 1) + " · " + std::to_string(json_array_get_length(json_node_get_array(value))) + " items";
        if (JSON_NODE_HOLDS_VALUE(value) && json_node_get_value_type(value) == G_TYPE_STRING) {
            std::string text = json_node_get_string(value);
            if (g_utf8_strlen(text.c_str(), -1) > 60) {
                const auto end = g_utf8_offset_to_pointer(text.c_str(), 60);
                text = text.substr(0, static_cast<size_t>(end - text.c_str())) + "…";
            }
            return text;
        }
        return json(value, false);
    }

public:
    explicit ArangoWorkspace(const std::string& endpoint) {
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(endpoint.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
        if (!uri || endpoint.find('\0') != std::string::npos || !g_uri_get_scheme(uri.get()) ||
            !g_uri_get_host(uri.get()) || !*g_uri_get_host(uri.get()) || g_uri_get_query(uri.get()) ||
            g_uri_get_fragment(uri.get()) || g_uri_get_port(uri.get()) == 0)
            throw std::invalid_argument("Enter a valid ArangoDB HTTP or HTTPS connection URI.");
        const std::string_view scheme = g_uri_get_scheme(uri.get());
        std::string host = g_uri_get_host(uri.get());
        std::unique_ptr<GInetAddress, decltype(&g_object_unref)> ip(g_inet_address_new_from_string(host.c_str()), g_object_unref);
        const bool local = g_ascii_strcasecmp(host.c_str(), "localhost") == 0 || (ip && g_inet_address_get_is_loopback(ip.get()));
        if (scheme != "https" && (scheme != "http" || !local))
            throw std::invalid_argument("Use HTTPS for a remote ArangoDB server. HTTP is available on loopback.");
        const std::string_view path = g_uri_get_path(uri.get());
        const char* user = g_uri_get_user(uri.get());
        if (path.size() < 2 || path.front() != '/' || path.find('/', 1) != std::string_view::npos ||
            path == "/." || path == "/.." || !user || !*user || std::string_view(user).find(':') != std::string_view::npos)
            throw std::invalid_argument("Include a username and one database name in the ArangoDB URI.");
        if (host.find(':') != std::string::npos) host = "[" + host + "]";
        const int port = g_uri_get_port(uri.get());
        if (port > 0) host += ":" + std::to_string(port);
        root = std::string(scheme) + "://" + host + "/_db/" + quote(std::string(path.substr(1))) + "/";
        identity = host + std::string(path);
        databaseName = std::string(path.substr(1));
        const char* password = g_uri_get_password(uri.get());
        credentials = std::string(user) + ":" + (password ? password : "");
    }

    const std::string& name() const { return identity; }
    // The database's name, for document edits' messages.
    const std::string& database() const { return databaseName; }
    // A path in this database as a request line shows it: /_db/<database>/<path>.
    std::string requestPath(const std::string& path) const { return "/_db/" + quote(databaseName) + "/" + path; }
    static std::string escapePath(const std::string& value) { return quote(value); }

    // A request for document edits (arango_document_edits.hpp): the status and body as they come, without throwing
    // for an error status, with extra headers such as If-Match and x-arango-trx-id.
    struct Response { long status = 0; std::string body; };
    Response send(const std::string& path, const char* method, const std::string& body, const std::vector<std::string>& extra,
                  GCancellable* cancel) const {
        static const Http http;
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
        if (!handle) throw std::runtime_error("Could not initialize the ArangoDB connection.");
        const auto url = root + path;
        auto headers = curl_slist_append(nullptr, "Accept: application/json");
        if (!body.empty()) headers = curl_slist_append(headers, "Content-Type: application/json");
        for (const auto& header : extra) headers = curl_slist_append(headers, header.c_str());
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> cleanHeaders(headers, curl_slist_free_all);
        Response response;
        curl_easy_setopt(handle.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(handle.get(), CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
        curl_easy_setopt(handle.get(), CURLOPT_USERPWD, credentials.c_str());
        curl_easy_setopt(handle.get(), CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(handle.get(), CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(handle.get(), CURLOPT_CONNECTTIMEOUT, 6L);
        curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT, 14L);
        curl_easy_setopt(handle.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(handle.get(), CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(handle.get(), CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(handle.get(), CURLOPT_CUSTOMREQUEST, method);
        curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, +[](char* data, size_t size, size_t count, void* context) -> size_t {
            auto& output = *static_cast<std::string*>(context);
            if (size != 0 && count > (responseLimit - output.size()) / size) return 0;
            const auto length = size * count;
            output.append(data, length);
            return length;
        });
        curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &response.body);
        if (cancel) {
            curl_easy_setopt(handle.get(), CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(handle.get(), CURLOPT_XFERINFOFUNCTION, +[](void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
                return g_cancellable_is_cancelled(G_CANCELLABLE(context)) ? 1 : 0;
            });
            curl_easy_setopt(handle.get(), CURLOPT_XFERINFODATA, cancel);
        }
        if (!body.empty()) {
            curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, body.data());
            curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
        }
        const auto status = curl_easy_perform(handle.get());
        if (status == CURLE_ABORTED_BY_CALLBACK) throw std::runtime_error("Cancelled.");
        if (status == CURLE_WRITE_ERROR) throw std::runtime_error("The ArangoDB response exceeded the preview limit.");
        if (status != CURLE_OK) throw std::runtime_error("Could not contact ArangoDB. Check the endpoint and TLS settings.");
        curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &response.status);
        return response;
    }

    // The server's version, license and mode, and the AQL queries running now and recently slow.
    ServerOverview serverStatus(GCancellable* cancel) const {
        const auto version = request("_api/version?details=true", "GET", "", cancel);
        auto root = object(version.get());
        auto detailsNode = json_object_get_member(root, "details");
        auto details = detailsNode && JSON_NODE_HOLDS_OBJECT(detailsNode) ? json_node_get_object(detailsNode) : nullptr;
        const auto detail = [&](const char* key) { return details ? string(details, key) : std::string{}; };
        auto license = string(root, "license");
        if (license == "enterprise") license = "Enterprise"; else if (license == "community") license = "Community";
        ServerOverview overview;
        overview.facts = ServerFacts::kept({{"Version", string(root, "version")}, {"License", license}, {"Deployment", detail("mode")},
            {"Role", detail("role")}, {"Storage engine", detail("engine")}, {"Database", identity.substr(identity.rfind('/') + 1)}});
        overview.activity.columns = {"Query", "State", "Seconds", "User", "Started", "AQL"};
        std::string notes = "AQL queries running now and recent slow queries in this database.";
        for (const auto& [path, label] : {std::pair{"_api/query/current", "running"}, std::pair{"_api/query/slow", "slow"}}) {
            try {
                const auto list = request(path, "GET", "", cancel);
                if (!JSON_NODE_HOLDS_ARRAY(list.get())) continue;
                auto items = json_node_get_array(list.get());
                for (guint i = 0; i < std::min<guint>(json_array_get_length(items), 100); ++i) {
                    auto item = json_array_get_element(items, i);
                    if (!JSON_NODE_HOLDS_OBJECT(item)) continue;
                    auto query = json_node_get_object(item);
                    auto aql = string(query, "query");
                    if (g_utf8_strlen(aql.c_str(), -1) > 300)
                        aql = aql.substr(0, static_cast<size_t>(g_utf8_offset_to_pointer(aql.c_str(), 300) - aql.c_str())) + "…";
                    std::unique_ptr<char, decltype(&g_free)> seconds(g_strdup_printf("%.2f", number(query, "runTime")), g_free);
                    const auto state = string(query, "state");
                    overview.activity.rows.push_back({string(query, "id"), std::string(label) == "slow" ? "Finished, slow" : state.empty() ? "Running" : state,
                        seconds.get(), string(query, "user"), string(query, "started"), aql});
                    overview.activity.nullColumns.push_back(std::vector<bool>(6, false));
                }
            } catch (const std::exception& error) {
                notes += std::string(" The ") + label + " query list is unavailable: " + error.what();
            }
        }
        overview.note = notes;
        return overview;
    }

    /// The server's own message for a query error (AQL syntax, a missing collection or bind parameter).
    static std::optional<std::string> queryError(long status, const std::string& body) {
        if ((status != 400 && status != 404) || body.size() > 64 * 1024) return std::nullopt;
        try {
            const auto parsed = parse(body);
            if (!JSON_NODE_HOLDS_OBJECT(parsed.get())) return std::nullopt;
            auto value = json_node_get_object(parsed.get());
            const auto code = static_cast<long>(number(value, "errorNum"));
            const auto message = string(value, "errorMessage");
            if (message.empty() || !(code == 1203 || (code >= 1500 && code < 1600))) return std::nullopt;
            return "ArangoDB: " + message;
        } catch (const std::exception&) { return std::nullopt; }
    }

    /// Whether ArangoDB's syntax tree contains an operation that writes. The server parses the query, so comments,
    /// strings and odd spacing can't hide a write the way they can from a text check.
    static bool modifies(JsonNode* nodes) {
        if (!nodes || !JSON_NODE_HOLDS_ARRAY(nodes)) return false;
        auto items = json_node_get_array(nodes);
        for (guint i = 0; i < json_array_get_length(items); ++i) {
            auto node = json_array_get_element(items, i);
            if (!JSON_NODE_HOLDS_OBJECT(node)) continue;
            auto value = json_node_get_object(node);
            const auto type = string(value, "type");
            if (type == "insert" || type == "update" || type == "replace" || type == "remove" || type == "upsert") return true;
            if (modifies(json_object_get_member(value, "subNodes"))) return true;
        }
        return false;
    }

    /// Reads the bind parameters box: empty, or one JSON object.
    static Json bindParameters(const std::string& text) {
        if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
            Json empty(json_node_new(JSON_NODE_OBJECT), json_node_unref);
            json_node_take_object(empty.get(), json_object_new());
            return empty;
        }
        if (text.size() > 256 * 1024) throw std::invalid_argument("The bind parameters are too large to send.");
        try {
            auto parsed = parse(text);
            if (JSON_NODE_HOLDS_OBJECT(parsed.get())) return parsed;
        } catch (const std::exception&) {}
        throw std::invalid_argument("Enter bind parameters as one JSON object, like {\"state\": \"received\"}.");
    }

    /// A plain name for a plan node type. The empty name hides the node.
    static std::string stepLabel(const std::string& type) {
        static const std::pair<const char*, const char*> names[] = {
            {"SingletonNode", ""}, {"EnumerateCollectionNode", "Full collection scan"}, {"IndexNode", "Index lookup"},
            {"FilterNode", "Filter"}, {"CalculationNode", "Calculate"}, {"SortNode", "Sort"}, {"LimitNode", "Limit"},
            {"ReturnNode", "Return"}, {"CollectNode", "Collect"}, {"EnumerateListNode", "Loop over a list"},
            {"TraversalNode", "Graph traversal"}, {"ShortestPathNode", "Shortest path"}, {"EnumeratePathsNode", "Find paths"},
            {"EnumerateViewNode", "Search a view"}, {"SubqueryStartNode", "Subquery"}, {"SubqueryEndNode", "End of subquery"},
            {"JoinNode", "Join"}, {"MaterializeNode", "Fetch documents"}, {"NoResultsNode", "No results"}, {"WindowNode", "Window"}};
        for (const auto& [key, label] : names) if (type == key) return label;
        return type.size() > 4 && type.ends_with("Node") ? type.substr(0, type.size() - 4) : type;
    }

    /// Turns ArangoDB's plan nodes into readable steps. Subqueries are indented between their start and end.
    static std::pair<std::vector<AqlStep>, std::vector<std::string>> planSteps(JsonArray* nodes) {
        std::vector<AqlStep> steps;
        std::vector<std::string> indexes;
        int depth = 0;
        for (guint i = 0; i < json_array_get_length(nodes); ++i) {
            auto element = json_array_get_element(nodes, i);
            if (!JSON_NODE_HOLDS_OBJECT(element)) continue;
            auto node = json_node_get_object(element);
            const auto type = string(node, "type");
            if (type == "SubqueryEndNode") depth = std::max(0, depth - 1);
            const auto label = stepLabel(type);
            if (label.empty()) continue;
            const auto collection = string(node, "collection");
            auto detail = collection;
            if (auto used = json_object_get_member(node, "indexes"); used && JSON_NODE_HOLDS_ARRAY(used)) {
                std::string names;
                auto list = json_node_get_array(used);
                for (guint j = 0; j < json_array_get_length(list); ++j) {
                    auto index = json_array_get_element(list, j);
                    if (!JSON_NODE_HOLDS_OBJECT(index)) continue;
                    const auto name = string(json_node_get_object(index), "name") + " (" + string(json_node_get_object(index), "type") + ")";
                    const auto entry = collection.empty() ? name : collection + " · " + name;
                    if (std::ranges::find(indexes, entry) == indexes.end()) indexes.push_back(entry);
                    names += (names.empty() ? "" : ", ") + name;
                }
                detail = collection.empty() ? names : names.empty() ? collection : collection + " · " + names;
            }
            if (type == "EnumerateViewNode") detail = string(node, "view");
            if (type == "TraversalNode") {
                detail = string(node, "graph");
                if (detail.empty()) for (const auto& edge : strings(node, "graph")) detail += (detail.empty() ? "" : ", ") + edge;
            }
            if (type == "LimitNode")
                detail = "offset " + std::to_string(static_cast<int64_t>(number(node, "offset"))) + ", limit " +
                    std::to_string(static_cast<int64_t>(number(node, "limit")));
            steps.push_back({depth, label, detail, number(node, "estimatedNrItems"), number(node, "estimatedCost"),
                type == "EnumerateCollectionNode", static_cast<int>(number(node, "id"))});
            if (type == "SubqueryStartNode") ++depth;
        }
        return {steps, indexes};
    }

    /// Asks the server to parse the query and refuses one that would write.
    AqlCheck checkAql(const std::string& query, GCancellable* cancel) const {
        checkText(query);
        Json payload(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto body = json_object_new();
        json_node_take_object(payload.get(), body);
        json_object_set_string_member(body, "query", query.c_str());
        const auto response = request("_api/query", "POST", json(payload.get(), false), cancel);
        auto parsed = object(response.get());
        auto tree = json_object_get_member(parsed, "ast");
        if (!tree || !JSON_NODE_HOLDS_ARRAY(tree)) throw std::runtime_error("ArangoDB did not return a parsed query.");
        if (modifies(tree))
            throw std::invalid_argument("This query changes data. DB Cowboy runs AQL read-only, so INSERT, UPDATE, REPLACE, REMOVE and UPSERT are refused.");
        return {strings(parsed, "collections"), strings(parsed, "bindVars")};
    }

    AqlResult runAql(const std::string& query, const std::string& parameters, GCancellable* cancel) const {
        const auto values = bindParameters(parameters);
        const auto check = checkAql(query, cancel);
        Json payload(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto body = json_object_new(), options = json_object_new();
        json_node_take_object(payload.get(), body);
        json_object_set_string_member(body, "query", query.c_str());
        json_object_set_object_member(body, "bindVars", bind(check, values.get()));
        json_object_set_int_member(body, "batchSize", aqlRowLimit + 1);
        json_object_set_int_member(body, "ttl", 10);
        json_object_set_int_member(body, "memoryLimit", 64 * 1024 * 1024);
        json_object_set_int_member(options, "maxRuntime", 12);
        json_object_set_object_member(body, "options", options);
        const auto response = request("_api/cursor", "POST", json(payload.get(), false), cancel);
        auto cursor = object(response.get());
        AqlResult result;
        result.more = json_object_has_member(cursor, "hasMore") && json_object_get_boolean_member(cursor, "hasMore");
        if (result.more) {
            const auto id = string(cursor, "id");
            if (!id.empty()) { try { request("_api/cursor/" + quote(id), "DELETE", "", cancel); } catch (const std::exception&) {} }
        }
        auto records = array(cursor, "result");
        const auto count = json_array_get_length(records);
        result.more = result.more || count > static_cast<guint>(aqlRowLimit);
        for (guint index = 0; index < std::min<guint>(count, aqlRowLimit); ++index) {
            auto record = json_array_get_element(records, index);
            result.rows.push_back({describe(record, index), json(record, true)});
        }
        if (auto extra = json_object_get_member(cursor, "extra"); extra && JSON_NODE_HOLDS_OBJECT(extra)) {
            auto details = json_node_get_object(extra);
            if (auto stats = json_object_get_member(details, "stats"); stats && JSON_NODE_HOLDS_OBJECT(stats)) {
                auto numbers = json_node_get_object(stats);
                result.seconds = number(numbers, "executionTime");
                result.scannedFull = static_cast<int64_t>(number(numbers, "scannedFull"));
                result.scannedIndex = static_cast<int64_t>(number(numbers, "scannedIndex"));
            }
            result.warnings = warnings(details);
        }
        return result;
    }

    AqlPlan explainAql(const std::string& query, const std::string& parameters, GCancellable* cancel) const {
        const auto values = bindParameters(parameters);
        const auto check = checkAql(query, cancel);
        Json payload(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto body = json_object_new();
        json_node_take_object(payload.get(), body);
        json_object_set_string_member(body, "query", query.c_str());
        json_object_set_object_member(body, "bindVars", bind(check, values.get()));
        const auto response = request("_api/explain", "POST", json(payload.get(), false), cancel);
        auto answer = object(response.get());
        auto planNode = json_object_get_member(answer, "plan");
        if (!planNode || !JSON_NODE_HOLDS_OBJECT(planNode)) throw std::runtime_error("ArangoDB did not return an execution plan.");
        auto plan = json_node_get_object(planNode);
        AqlPlan result;
        auto [steps, indexes] = planSteps(array(plan, "nodes"));
        result.steps = std::move(steps);
        result.indexes = std::move(indexes);
        result.rules = strings(plan, "rules");
        result.cost = number(plan, "estimatedCost");
        result.warnings = warnings(answer);
        return result;
    }

    /// The plan's steps with a profile's numbers (README, ArangoDB queries): rows out, calls, rows filtered, and each
    /// step's own time and share of the run.
    static std::vector<ArangoQueries::ProfiledStep> profiled(JsonArray* planNodes, JsonArray* statsNodes) {
        const auto [stats, own] = ArangoQueries::ownTimes(planNodes, statsNodes);
        double total = 0;
        for (const auto& [id, time] : own) total += time;
        total = std::max(total, 1e-9);
        std::vector<ArangoQueries::ProfiledStep> result;
        for (const auto& step : planSteps(planNodes).first) {
            ArangoQueries::ProfiledStep profiled{step.depth, step.label, step.detail, step.items, step.cost, step.fullScan};
            if (const auto found = stats.find(step.node); found != stats.end()) {
                profiled.items = found->second.items;
                profiled.calls = found->second.calls;
                profiled.filtered = found->second.filtered;
                profiled.seconds = own.contains(step.node) ? own.at(step.node) : 0;
                profiled.share = profiled.seconds / total;
            }
            result.push_back(std::move(profiled));
        }
        return result;
    }

    /// Runs a read-only query with profiling (README, ArangoDB queries): the same server-side check as Run, then the
    /// cursor with options.profile = 2, which returns the plan with each node's calls, rows and run time.
    ArangoQueries::Profile profileAql(const std::string& query, const std::string& parameters, GCancellable* cancel) const {
        const auto values = bindParameters(parameters);
        const auto check = checkAql(query, cancel);
        Json payload(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto body = json_object_new(), options = json_object_new();
        json_node_take_object(payload.get(), body);
        json_object_set_string_member(body, "query", query.c_str());
        json_object_set_object_member(body, "bindVars", bind(check, values.get()));
        json_object_set_int_member(body, "batchSize", aqlRowLimit + 1);
        json_object_set_int_member(body, "ttl", 10);
        json_object_set_int_member(body, "memoryLimit", 64 * 1024 * 1024);
        json_object_set_int_member(options, "maxRuntime", 12);
        json_object_set_int_member(options, "profile", 2);
        json_object_set_object_member(body, "options", options);
        const auto response = request("_api/cursor", "POST", json(payload.get(), false), cancel);
        auto cursor = object(response.get());
        ArangoQueries::Profile result;
        result.more = json_object_has_member(cursor, "hasMore") && json_object_get_boolean_member(cursor, "hasMore");
        if (result.more) {
            const auto id = string(cursor, "id");
            if (!id.empty()) { try { request("_api/cursor/" + quote(id), "DELETE", "", cancel); } catch (const std::exception&) {} }
        }
        if (auto records = json_object_get_member(cursor, "result"); records && JSON_NODE_HOLDS_ARRAY(records)) {
            const auto count = json_array_get_length(json_node_get_array(records));
            result.rows = std::min<size_t>(count, aqlRowLimit);
            result.more = result.more || count > static_cast<guint>(aqlRowLimit);
        }
        auto extra = ArangoCollections::objectMember(cursor, "extra");
        auto plan = ArangoCollections::objectMember(extra, "plan");
        auto nodes = ArangoSearch::list(plan, "nodes");
        if (!nodes) throw std::runtime_error("ArangoDB did not return a profiled plan.");
        auto stats = ArangoCollections::objectMember(extra, "stats");
        result.steps = profiled(nodes, ArangoSearch::list(stats, "nodes"));
        result.phases = ArangoQueries::phases(ArangoCollections::objectMember(extra, "profile"));
        result.seconds = ArangoQueries::number(stats, "executionTime");
        result.scannedFull = static_cast<long long>(ArangoQueries::number(stats, "scannedFull"));
        result.scannedIndex = static_cast<long long>(ArangoQueries::number(stats, "scannedIndex"));
        result.filtered = static_cast<long long>(ArangoQueries::number(stats, "filtered"));
        result.peakMemory = static_cast<long long>(ArangoQueries::number(stats, "peakMemoryUsage"));
        result.rules = strings(plan, "rules");
        result.indexes = planSteps(nodes).second;
        result.warnings = warnings(extra);
        return result;
    }

    // Every collection's indexes (with their memory), figures, count and schema rule (README, ArangoDB collections):
    // two reads per collection, for at most 200 collections.
    ArangoCollections::Reading collectionDetails(GCancellable* cancel) const {
        ArangoCollections::Reading reading;
        auto known = collections(cancel);
        if (known.size() > 200) {
            reading.notes.push_back("Showing the first 200 of " + ArangoCollections::grouped(static_cast<long long>(known.size())) + " collections.");
            known.resize(200);
        }
        for (const auto& collection : known) {
            const auto figures = request("_api/collection/" + quote(collection.name) + "/figures?details=true", "GET", "", cancel);
            reading.collections.push_back(ArangoCollections::readDetail(collection.name, collection.edge, object(figures.get())));
            const auto listed = request("_api/index?collection=" + quote(collection.name) + "&withStats=true", "GET", "", cancel);
            auto items = array(object(listed.get()), "indexes");
            for (guint i = 0; i < json_array_get_length(items); ++i)
                reading.indexes.push_back(ArangoCollections::readIndex(collection.name, object(json_array_get_element(items, i))));
        }
        return reading;
    }

    // The query tracking settings and the queries running now and recently slow (README, ArangoDB queries). A list the
    // account may not read is noted rather than failing the rest.
    ArangoQueries::Reading queries(GCancellable* cancel) const {
        ArangoQueries::Reading reading;
        try {
            const auto properties = request("_api/query/properties", "GET", "", cancel);
            reading.tracking = ArangoQueries::readTracking(object(properties.get()));
        } catch (const std::runtime_error& error) { reading.notes.push_back(std::string("The tracking settings are unavailable: ") + error.what()); }
        for (const auto& [path, slow] : {std::pair{"_api/query/current", false}, std::pair{"_api/query/slow", true}}) {
            try {
                const auto list = request(path, "GET", "", cancel);
                if (!JSON_NODE_HOLDS_ARRAY(list.get())) continue;
                auto items = json_node_get_array(list.get());
                for (guint i = 0; i < std::min<guint>(json_array_get_length(items), 200); ++i) {
                    auto item = json_array_get_element(items, i);
                    if (JSON_NODE_HOLDS_OBJECT(item)) (slow ? reading.slow : reading.running).push_back(ArangoQueries::readQuery(json_node_get_object(item), slow));
                }
            } catch (const std::runtime_error& error) {
                reading.notes.push_back(std::string("The ") + (slow ? "slow" : "running") + " query list is unavailable: " + error.what());
            }
        }
        return reading;
    }

    // Saved connections (README, Saved connections): split with this class's own URI parser.
    static SplitAddress splitPassword(const std::string& address) {
        const ArangoWorkspace parsed(address);
        return EngineUri::split(address);
    }
    static std::string withPassword(const std::string& address, const std::string& password) {
        return EngineUri::withPassword(address, password);
    }
    static bool signsIn(const std::string& address) { return EngineUri::signsIn(address); }


    // The database's Foxx services (system services aside) and user-defined AQL functions (README, ArangoDB services).
    ArangoServices::Reading services(GCancellable* cancel) const {
        ArangoServices::Reading reading;
        try {
            const auto list = request("_api/foxx?excludeSystem=true", "GET", "", cancel);
            if (JSON_NODE_HOLDS_ARRAY(list.get())) {
                auto items = json_node_get_array(list.get());
                for (guint i = 0; i < std::min<guint>(json_array_get_length(items), 100); ++i) {
                    auto item = json_array_get_object_element(items, i);
                    Json details(nullptr, json_node_unref);
                    try { details = request("_api/foxx/service?mount=" + quote(ArangoServices::text(item, "mount")), "GET", "", cancel); }
                    catch (const std::runtime_error&) {}
                    reading.services.push_back(ArangoServices::readService(item,
                        details && JSON_NODE_HOLDS_OBJECT(details.get()) ? json_node_get_object(details.get()) : nullptr));
                }
            }
        } catch (const std::runtime_error& error) { reading.serviceNote = std::string("The Foxx service list is unavailable: ") + error.what(); }
        try {
            const auto reply = request("_api/aqlfunction", "GET", "", cancel);
            auto items = array(object(reply.get()), "result");
            for (guint i = 0; i < std::min<guint>(json_array_get_length(items), 500); ++i)
                reading.functions.push_back(ArangoServices::readFunction(json_array_get_object_element(items, i)));
        } catch (const std::runtime_error& error) { reading.functionNote = std::string("The AQL function list is unavailable: ") + error.what(); }
        return reading;
    }

    // Views with the fields and analyzers they index, the analyzers, and every collection's vector indexes (README,
    // ArangoDB search). A link that indexes all fields is described by the string fields of a sample of 20 documents.
    ArangoSearch::Reading searchTargets(GCancellable* cancel) const {
        ArangoSearch::Reading reading;
        const auto views = request("_api/view", "GET", "", cancel);
        auto viewList = array(object(views.get()), "result");
        for (guint i = 0; i < std::min<guint>(json_array_get_length(viewList), 100); ++i) {
            auto view = object(json_array_get_element(viewList, i));
            ArangoSearch::View entry{string(view, "name"), string(view, "type"), {}, {}};
            const auto properties = request("_api/view/" + quote(entry.name) + "/properties", "GET", "", cancel);
            auto details = object(properties.get());
            if (entry.type == "arangosearch") {
                if (auto links = ArangoSearch::member(details, "links")) {
                    std::unique_ptr<GList, decltype(&g_list_free)> names(json_object_get_members(links), g_list_free);
                    for (auto item = names.get(); item; item = item->next) {
                        const std::string collection = static_cast<const char*>(item->data);
                        entry.collections.push_back(collection);
                        auto link = ArangoSearch::member(links, collection.c_str());
                        auto linked = ArangoSearch::linkFields(collection, link);
                        if (linked.empty() && link && json_object_has_member(link, "includeAllFields") && json_object_get_boolean_member(link, "includeAllFields")) {
                            const auto analyzer = ArangoSearch::firstAnalyzer(link, "identity");
                            const auto sampled = runAql("FOR d IN @@c LIMIT 20 FOR a IN ATTRIBUTES(d, true) FILTER IS_STRING(d[a]) RETURN DISTINCT a",
                                ArangoSearch::Binds().text("@c", collection).done(), cancel);
                            for (const auto& row : sampled.rows) {
                                const auto value = parse(row.json);
                                if (JSON_NODE_HOLDS_VALUE(value.get()) && linked.size() < 20) linked.push_back({collection, json_node_get_string(value.get()), analyzer});
                            }
                        }
                        entry.fields.insert(entry.fields.end(), linked.begin(), linked.end());
                    }
                }
            } else if (entry.type == "search-alias") {
                if (auto indexes = ArangoSearch::list(details, "indexes")) {
                    for (guint j = 0; j < json_array_get_length(indexes); ++j) {
                        auto alias = object(json_array_get_element(indexes, j));
                        const auto collection = string(alias, "collection"), indexName = string(alias, "index");
                        entry.collections.push_back(collection);
                        const auto listed = request("_api/index?collection=" + quote(collection), "GET", "", cancel);
                        auto items = array(object(listed.get()), "indexes");
                        for (guint k = 0; k < json_array_get_length(items); ++k) {
                            auto index = object(json_array_get_element(items, k));
                            if (string(index, "name") == indexName) {
                                auto fields = ArangoSearch::invertedFields(collection, index);
                                entry.fields.insert(entry.fields.end(), fields.begin(), fields.end());
                            }
                        }
                    }
                }
            }
            reading.views.push_back(std::move(entry));
        }
        const auto analyzers = request("_api/analyzer", "GET", "", cancel);
        auto analyzerList = array(object(analyzers.get()), "result");
        for (guint i = 0; i < std::min<guint>(json_array_get_length(analyzerList), 500); ++i)
            reading.analyzers.push_back(ArangoSearch::readAnalyzer(object(json_array_get_element(analyzerList, i))));
        auto known = collections(cancel);
        if (known.size() > 200) known.resize(200);
        for (const auto& collection : known) {
            const auto listed = request("_api/index?collection=" + quote(collection.name), "GET", "", cancel);
            auto items = array(object(listed.get()), "indexes");
            for (guint k = 0; k < json_array_get_length(items); ++k)
                if (auto vector = ArangoSearch::readVector(collection.name, object(json_array_get_element(items, k)))) reading.vectors.push_back(*vector);
        }
        if (reading.vectors.empty()) reading.vectorNote = ArangoSearch::vectorFlag;
        std::ranges::sort(reading.views, {}, &ArangoSearch::View::name);
        return reading;
    }

    SearchHits::Search searchHits(const std::string& kind, const std::string& target, const std::string& query, const std::string& measure, bool lower,
        const std::pair<std::string, std::string>& built, GCancellable* cancel) const {
        const auto started = g_get_monotonic_time();
        const auto result = runAql(built.first, built.second, cancel);
        SearchHits::Search search{kind, target, query, measure, lower, {}, 0};
        for (const auto& row : result.rows) {
            const auto document = parse(row.json);
            if (JSON_NODE_HOLDS_OBJECT(document.get())) search.hits.push_back(ArangoSearch::hit(json_node_get_object(document.get())));
        }
        search.milliseconds = SearchHits::since(started);
        return search;
    }

    static std::string trimmed(const std::string& text) {
        const auto first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
        return first == std::string::npos ? "" : text.substr(first, last - first + 1);
    }

    // A view searched for words, best BM25 first (README, ArangoDB search).
    SearchHits::Search searchView(const ArangoSearch::View& view, const std::string& words, int limit, GCancellable* cancel) const {
        const auto query = trimmed(words);
        if (query.empty()) throw std::invalid_argument("Enter words to search for.");
        return searchHits("Text", view.name, query, "BM25", false, ArangoSearch::textQuery(view, query, std::clamp(limit, 1, 100)), cancel);
    }

    // The documents nearest a vector by a vector index, by its metric (README, ArangoDB search).
    SearchHits::Search searchVector(const ArangoSearch::VectorIndex& index, const std::string& input, int limit, GCancellable* cancel) const {
        const auto chosen = ArangoSearch::metric(index.metric);
        return searchHits("Vector", index.collection + "." + index.field, trimmed(input), chosen.measure, chosen.lowerIsCloser,
            ArangoSearch::vectorQuery(index, SearchHits::parseVector(input), std::clamp(limit, 1, 100)), cancel);
    }

    // How an analyzer splits a text, from TOKENS() (README, ArangoDB search).
    std::vector<std::string> tokens(const std::string& analyzer, const std::string& input, GCancellable* cancel) const {
        if (input.empty()) throw std::invalid_argument("Enter some text to split.");
        if (g_utf8_strlen(input.c_str(), -1) > 10'000) throw std::invalid_argument("Try an analyzer on at most 10,000 characters.");
        const auto result = runAql("RETURN TOKENS(@text, @analyzer)", ArangoSearch::Binds().text("text", input).text("analyzer", analyzer).done(), cancel);
        std::vector<std::string> split;
        if (result.rows.empty()) return split;
        const auto value = parse(result.rows.front().json);
        if (!JSON_NODE_HOLDS_ARRAY(value.get())) return split;
        auto items = json_node_get_array(value.get());
        for (guint i = 0; i < std::min<guint>(json_array_get_length(items), 500); ++i) {
            auto node = json_array_get_element(items, i);
            split.push_back(JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : json(node, false));
        }
        return split;
    }

    std::vector<Collection> collections(GCancellable* cancel) const {
        const auto response = request("_api/collection?excludeSystem=true", "GET", "", cancel);
        auto entries = array(object(response.get()), "result");
        std::vector<Collection> result;
        for (guint i = 0; i < json_array_get_length(entries); ++i) {
            auto value = object(json_array_get_element(entries, i));
            if (!json_object_has_member(value, "type")) continue;
            const auto type = json_object_get_int_member(value, "type");
            if (type == 2 || type == 3) result.push_back({string(value, "name"), type == 3});
        }
        std::ranges::sort(result, {}, &Collection::name);
        return result;
    }

    std::vector<Graph> graphs(GCancellable* cancel) const {
        const auto response = request("_api/gharial", "GET", "", cancel);
        auto graphs = array(object(response.get()), "graphs");
        auto endpoints = [](JsonObject* item, const char* name) {
            auto values = array(item, name);
            std::vector<std::string> result;
            for (guint i = 0; i < json_array_get_length(values); ++i)
                if (const auto value = json_array_get_string_element(values, i)) result.emplace_back(value);
            return result;
        };
        std::vector<Graph> result;
        for (guint i = 0; i < json_array_get_length(graphs); ++i) {
            auto item = object(json_array_get_element(graphs, i));
            Graph graph{string(item, "_key"), {},
                json_object_has_member(item, "orphanCollections") ? endpoints(item, "orphanCollections") : std::vector<std::string>{}};
            auto edges = array(item, "edgeDefinitions");
            for (guint j = 0; j < json_array_get_length(edges); ++j) {
                auto edge = object(json_array_get_element(edges, j));
                graph.edges.push_back({string(edge, "collection"), endpoints(edge, "from"), endpoints(edge, "to")});
            }
            result.push_back(std::move(graph));
        }
        std::ranges::sort(result, {}, &Graph::name);
        return result;
    }

    Page browse(const Collection& collection, unsigned page, const std::string& field, const std::string& value,
                GCancellable* cancel) const {
        if (field.size() > 256 || field.find('\0') != std::string::npos || value.size() > 128 * 1024 ||
            (field.empty() && !value.empty())) throw std::invalid_argument("Enter a field name and a JSON value for the filter.");
        Json payload(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto body = json_object_new(), bind = json_object_new(), options = json_object_new();
        json_node_take_object(payload.get(), body);
        std::string clause;
        json_object_set_string_member(bind, "@collection", collection.name.c_str());
        json_object_set_int_member(bind, "offset", int64_t{page} * pageSize);
        json_object_set_int_member(bind, "limit", pageSize + 1);
        json_object_set_object_member(body, "bindVars", bind);
        if (!field.empty()) {
            const auto filter = parse(value);
            json_object_set_string_member(bind, "field", field.c_str());
            json_object_set_member(bind, "value", json_node_copy(filter.get()));
            clause = " FILTER HAS(doc,@field) AND doc[@field] == @value";
        }
        const auto query = "FOR doc IN @@collection" + clause + " SORT doc._key LIMIT @offset,@limit RETURN doc";
        json_object_set_string_member(body, "query", query.c_str());
        json_object_set_int_member(body, "batchSize", pageSize + 1);
        json_object_set_int_member(body, "ttl", 10);
        json_object_set_int_member(body, "memoryLimit", 32 * 1024 * 1024);
        json_object_set_int_member(options, "maxRuntime", 8);
        json_object_set_object_member(body, "options", options);
        const auto response = request("_api/cursor", "POST", json(payload.get(), false), cancel);
        auto cursor = object(response.get());
        Page result;
        result.more = json_object_get_boolean_member(cursor, "hasMore");
        if (result.more) {
            const auto id = string(cursor, "id");
            if (!id.empty()) { try { request("_api/cursor/" + quote(id), "DELETE", "", cancel); } catch (const std::exception&) {} }
        }
        auto records = array(cursor, "result");
        const auto count = json_array_get_length(records);
        result.more = result.more || count > pageSize;
        for (guint index = 0; index < std::min<guint>(count, pageSize); ++index) {
            auto record = json_array_get_element(records, index);
            auto value = object(record);
            auto title = string(value, "_key");
            auto from = collection.edge ? edgeEndpoint(string(value, "_from")) : std::nullopt;
            auto to = collection.edge ? edgeEndpoint(string(value, "_to")) : std::nullopt;
            if (title.empty()) title = "Document " + std::to_string(index + 1);
            if (from && to) title += " · " + from->identifier + " → " + to->identifier;
            result.documents.push_back({std::move(title), json(record, true), std::move(from), std::move(to)});
        }
        return result;
    }
};
