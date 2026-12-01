#pragma once

// Reviewed document edits for ArangoDB (README, ArangoDB). Every change goes through the document API with the
// staged _rev as a precondition: PUT /_api/document/{collection}/{key} with If-Match (replace), POST to insert,
// DELETE with If-Match. A batch runs in one stream transaction (x-arango-trx-id on each request), so a 412 or any
// other error aborts it and nothing is written. System collections stay read-only; an edge's _from and _to stay
// editable, checked as collection/key handles of this database's collections.

#include "arango_workspace.hpp"
#include "document_edits.hpp"

#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

class ArangoDocumentEdits {
    using Change = DocumentEdits::Change;
    using Kind = DocumentEdits::Kind;
    using Node = DocumentEdits::Node;
    std::shared_ptr<const ArangoWorkspace> session;
    mutable std::mutex known;
    mutable std::set<std::string> knownCollections;

    static bool success(long status) { return status >= 200 && status < 300; }

    static Node body(const std::string& text) {
        if (text.empty()) return Node(nullptr, json_node_unref);
        try { return DocumentEdits::parse(text); }
        catch (const std::exception&) { return Node(nullptr, json_node_unref); }
    }

    static std::string member(JsonNode* node, const char* name) {
        if (!node || !JSON_NODE_HOLDS_OBJECT(node)) return {};
        auto value = json_object_get_member(json_node_get_object(node), name);
        return value && JSON_NODE_HOLDS_VALUE(value) && json_node_get_value_type(value) == G_TYPE_STRING ? json_node_get_string(value) : "";
    }

    static long errorNumber(JsonNode* node) {
        if (!node || !JSON_NODE_HOLDS_OBJECT(node)) return 0;
        auto value = json_object_get_member(json_node_get_object(node), "errorNum");
        return value && JSON_NODE_HOLDS_VALUE(value) && json_node_get_value_type(value) == G_TYPE_INT64 ? static_cast<long>(json_node_get_int(value)) : 0;
    }

    static std::string displayError(long status) {
        if (status == 401 || status == 403) return "ArangoDB denied access. Check the account and database permissions.";
        if (status == 404) return "The ArangoDB database or collection could not be found.";
        return "ArangoDB declined the request (HTTP " + std::to_string(status) + ").";
    }

    static std::string error(JsonNode* node, long status) {
        const auto message = member(node, "errorMessage");
        return message.empty() ? displayError(status) : message;
    }

    static std::string documentPath(const std::string& collection, const std::optional<std::string>& key = std::nullopt) {
        return "_api/document/" + ArangoWorkspace::escapePath(collection) + (key ? "/" + ArangoWorkspace::escapePath(*key) : "");
    }

    static void erase(JsonObject* object, const char* name) { if (json_object_has_member(object, name)) json_object_remove_member(object, name); }

    // A document as the editor shows it: the stored document without _rev (the precondition carries it).
    static std::string shown(JsonNode* document) {
        Node copy(json_node_copy(document), json_node_unref);
        erase(json_node_get_object(copy.get()), "_rev");
        return DocumentEdits::text(copy.get());
    }

    void checkEdgeEnd(JsonObject* document, const char* end) const {
        auto value = json_object_get_member(document, end);
        if (!value || !JSON_NODE_HOLDS_VALUE(value) || json_node_get_value_type(value) != G_TYPE_STRING)
            throw std::invalid_argument(std::string("An edge needs ") + end + " as a string: the _id of a document, like \"parcels/saddle\".");
        const std::string handle = json_node_get_string(value);
        const auto slash = handle.find('/');
        if (slash == std::string::npos || slash == 0 || handle.find('/', slash + 1) != std::string::npos || !validKey(handle.substr(slash + 1)))
            throw std::invalid_argument(std::string(end) + " must be a document _id, collection/key, like \"parcels/saddle\". \"" + handle + "\" isn't one.");
        std::lock_guard lock(known);
        if (!knownCollections.empty() && !knownCollections.contains(handle.substr(0, slash)))
            throw std::invalid_argument(std::string(end) + " points into " + handle.substr(0, slash) + ", which isn't a collection of " + session->database() + ".");
    }

    std::string refusal(long status, JsonNode* reply, const Change& change, size_t index) const {
        const auto who = DocumentEdits::name(change, index);
        const auto number = errorNumber(reply);
        if (status == 412) return who + " conflicted: the document's _rev changed since it was staged (HTTP 412).";
        if (status == 404 && number == 1202) return who + " conflicted: the document was deleted since it was staged.";
        if (status == 409 && number == 1210) return who + " conflicted: a document with this _key is already in " + change.collection.name + ".";
        if (status == 409) {
            const auto message = member(reply, "errorMessage");
            return who + " conflicted with another write in progress: " + (message.empty() ? "write-write conflict" : message) + ".";
        }
        if (status == 401 || status == 403) return "This account can't write to " + session->database() + ". " + who + " was refused.";
        return who + " failed: " + error(reply, status);
    }

public:
    explicit ArangoDocumentEdits(std::shared_ptr<const ArangoWorkspace> session) : session(std::move(session)) {}

    std::string target() const { return session->name(); }

    // Whether a _key is one ArangoDB accepts: 1 to 254 bytes of letters, digits and _-:.@()+,=;$!*'%~.
    static bool validKey(const std::string& key) {
        if (key.empty() || key.size() > 254) return false;
        return std::ranges::all_of(key, [](char c) {
            return g_ascii_isalnum(c) || std::string_view("_-:.@()+,=;$!*'%~").find(c) != std::string_view::npos;
        });
    }

    // The _key of a browsed document's JSON, or nothing.
    static std::optional<std::string> keyOf(const std::string& document) {
        try {
            auto root = DocumentEdits::parse(document);
            auto key = member(root.get(), "_key");
            if (!key.empty()) return key;
        } catch (const std::exception&) {}
        return std::nullopt;
    }

    DocumentEdits::Collection inspect(const std::string& name, GCancellable* cancel) const {
        if (name.starts_with("_")) return {name, name + " is a system collection, so it is read-only here."};
        std::set<std::string> names;
        for (const auto& entry : session->collections(cancel)) names.insert(entry.name);
        {
            std::lock_guard lock(known);
            knownCollections = std::move(names);
        }
        const auto reply = session->send("_api/collection/" + ArangoWorkspace::escapePath(name), "GET", "", {}, cancel);
        if (reply.status == 404) return {name, name + " is no longer in this database. Refresh the collections."};
        auto parsed = body(reply.body);
        if (!success(reply.status)) throw std::runtime_error(error(parsed.get(), reply.status));
        if (parsed && JSON_NODE_HOLDS_OBJECT(parsed.get())) {
            auto info = json_node_get_object(parsed.get());
            auto system = json_object_get_member(info, "isSystem");
            if (system && JSON_NODE_HOLDS_VALUE(system) && json_node_get_value_type(system) == G_TYPE_BOOLEAN && json_node_get_boolean(system))
                return {name, name + " is a system collection, so it is read-only here."};
            auto type = json_object_get_member(info, "type");
            const bool edge = type && JSON_NODE_HOLDS_VALUE(type) && json_node_get_value_type(type) == G_TYPE_INT64 && json_node_get_int(type) == 3;
            return {name, "", edge};
        }
        return {name, ""};
    }

    Change snapshot(const DocumentEdits::Collection& target, Kind kind, const std::string& key, GCancellable* cancel) const {
        if (!target.editable()) throw std::invalid_argument(target.readOnly);
        const auto reply = session->send(documentPath(target.name, key), "GET", "", {}, cancel);
        if (reply.status == 404) throw std::invalid_argument("The document " + target.name + "/" + key + " is gone. Read the collection again.");
        auto document = body(reply.body);
        if (!success(reply.status) || !document || !JSON_NODE_HOLDS_OBJECT(document.get())) throw std::runtime_error(error(document.get(), reply.status));
        const auto revision = member(document.get(), "_rev");
        if (revision.empty()) throw std::runtime_error("ArangoDB returned a document without a _rev.");
        Change change;
        change.kind = kind;
        change.collection = target;
        change.key = key;
        change.label = key;
        change.original = DocumentEdits::text(document.get());
        change.originalShown = shown(document.get());
        change.revision = revision;
        return change;
    }

    static std::string newDocument(const DocumentEdits::Collection& target) {
        return target.edge ? "{\n  \"_from\": \"collection/key\",\n  \"_to\": \"collection/key\"\n}" : "{\n  \n}";
    }

    Change check(const DocumentEdits::Collection& target, const std::optional<Change>& original, const std::string& text) const {
        if (!target.editable()) throw std::invalid_argument(target.readOnly);
        Node root(nullptr, json_node_unref);
        try { root = DocumentEdits::parse(text); }
        catch (const std::invalid_argument& problem) { throw std::invalid_argument(std::string("Enter the document as JSON: ") + problem.what()); }
        if (!JSON_NODE_HOLDS_OBJECT(root.get())) throw std::invalid_argument("A document must be one JSON object, in braces.");
        auto edited = json_node_get_object(root.get());
        if (target.edge) { checkEdgeEnd(edited, "_from"); checkEdgeEnd(edited, "_to"); }
        else if (json_object_has_member(edited, "_from") || json_object_has_member(edited, "_to"))
            throw std::invalid_argument(target.name + " is a document collection; only edges have _from and _to.");
        if (!original) {
            if (json_object_has_member(edited, "_id") || json_object_has_member(edited, "_rev"))
                throw std::invalid_argument("Leave out _id and _rev: ArangoDB sets them. Give a _key to choose the key, or leave it out for a generated one.");
            Change change;
            change.kind = Kind::insert;
            change.collection = target;
            if (json_object_has_member(edited, "_key")) {
                auto key = json_object_get_member(edited, "_key");
                if (!JSON_NODE_HOLDS_VALUE(key) || json_node_get_value_type(key) != G_TYPE_STRING || !validKey(json_node_get_string(key)))
                    throw std::invalid_argument("_key must be a string of letters, digits and _-:.@()+,=;$!*'%~, at most 254 bytes.");
                change.label = json_node_get_string(key);
            }
            change.edited = change.editedShown = DocumentEdits::text(root.get());
            return change;
        }
        auto before = DocumentEdits::parse(*original->original);
        auto old = json_node_get_object(before.get());
        for (const char* name : {"_key", "_id"}) {
            if (!json_object_has_member(edited, name)) continue;
            if (DocumentEdits::text(json_object_get_member(edited, name)) != DocumentEdits::text(json_object_get_member(old, name)))
                throw std::invalid_argument(std::string(name) + " can't change. Insert a copy with the new key and delete this document instead.");
        }
        Node shownNode(json_node_new(JSON_NODE_OBJECT), json_node_unref);
        auto result = json_object_new();
        json_node_take_object(shownNode.get(), result);
        json_object_set_member(result, "_key", json_node_copy(json_object_get_member(old, "_key")));
        json_object_set_member(result, "_id", json_node_copy(json_object_get_member(old, "_id")));
        std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(edited), g_list_free);
        for (auto item = members.get(); item; item = item->next) {
            const std::string name = static_cast<const char*>(item->data);
            if (name == "_rev" || name == "_id" || name == "_key") continue;
            json_object_set_member(result, name.c_str(), json_node_copy(json_object_get_member(edited, name.c_str())));
        }
        const auto editedShown = DocumentEdits::text(shownNode.get());
        if (editedShown == original->originalShown) throw std::invalid_argument("No changed values to stage.");
        json_object_remove_member(result, "_id");
        auto change = *original;
        change.kind = Kind::edit;
        change.edited = DocumentEdits::text(shownNode.get());
        change.editedShown = editedShown;
        return change;
    }

    std::vector<std::string> plan(const Change& change) const {
        const auto transaction = std::string("\nx-arango-trx-id: (this batch's stream transaction)\n\n");
        if (change.kind == Kind::insert)
            return {"POST " + session->requestPath(documentPath(change.collection.name)) + transaction + *change.edited};
        const auto line = session->requestPath(documentPath(change.collection.name, change.key)) + "\nIf-Match: \"" + change.revision.value_or("") + "\"";
        if (change.kind == Kind::edit)
            return {"PUT " + line + transaction + *change.edited + "\n\nA different _rev now (HTTP 412) is a conflict."};
        return {"DELETE " + line + transaction + "A different _rev now (HTTP 412) is a conflict."};
    }

    static std::optional<std::string> nonAtomic(GCancellable*) { return std::nullopt; }

    void applyAll(const std::vector<Change>& changes, GCancellable* cancel) const {
        using DocumentEdits::ApplyError;
        if (changes.empty()) return;
        std::set<std::string> written;
        std::string collections;
        for (const auto& change : changes) {
            if (!written.insert(change.collection.name).second) continue;
            std::string quoted;
            DocumentEdits::escape(quoted, change.collection.name.c_str());
            collections += (collections.empty() ? "" : ",") + quoted;
        }
        ArangoWorkspace::Response begun;
        try { begun = session->send("_api/transaction/begin", "POST", "{\"collections\":{\"write\":[" + collections + "]}}", {}, cancel); }
        catch (const std::exception& problem) { throw ApplyError(std::string("ArangoDB didn't start the batch's transaction: ") + problem.what() + " Nothing was written."); }
        auto started = body(begun.body);
        std::string transaction;
        if (started && JSON_NODE_HOLDS_OBJECT(started.get())) {
            auto result = json_object_get_member(json_node_get_object(started.get()), "result");
            transaction = member(result, "id");
        }
        if (!success(begun.status) || transaction.empty()) {
            throw ApplyError(begun.status == 401 || begun.status == 403
                ? "This account can't write to " + session->database() + ". ArangoDB refused to start the batch's transaction; nothing was written."
                : "ArangoDB didn't start the batch's transaction: " + error(started.get(), begun.status) + " Nothing was written.");
        }
        const auto abort = [&] {
            try { session->send("_api/transaction/" + ArangoWorkspace::escapePath(transaction), "DELETE", "", {}, nullptr); }
            catch (const std::exception&) {}
        };
        for (size_t index = 0; index < changes.size(); ++index) {
            const auto& change = changes[index];
            const char* method = change.kind == Kind::insert ? "POST" : change.kind == Kind::edit ? "PUT" : "DELETE";
            const auto path = change.kind == Kind::insert ? documentPath(change.collection.name) : documentPath(change.collection.name, change.key);
            std::vector<std::string> headers{"x-arango-trx-id: " + transaction};
            if (change.kind != Kind::insert) headers.push_back("If-Match: \"" + change.revision.value_or("") + "\"");
            ArangoWorkspace::Response answer;
            try {
                if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("Cancelled.");
                answer = session->send(path, method, change.kind == Kind::remove ? "" : *change.edited, headers, cancel);
            } catch (const std::exception& problem) {
                abort();
                const bool cancelled = cancel && g_cancellable_is_cancelled(cancel);
                throw ApplyError((cancelled ? std::string("Apply cancelled") : DocumentEdits::name(change, index) + " failed: " + problem.what()) +
                    "; the transaction was aborted and nothing was written.");
            }
            if (!success(answer.status)) {
                abort();
                auto reply = body(answer.body);
                throw ApplyError(refusal(answer.status, reply.get(), change, index) + " The transaction was aborted; nothing was written.");
            }
        }
        ArangoWorkspace::Response committed;
        try { committed = session->send("_api/transaction/" + ArangoWorkspace::escapePath(transaction), "PUT", "", {}, nullptr); }
        catch (const std::exception& problem) {
            abort();
            throw ApplyError(std::string("ArangoDB didn't commit the batch: ") + problem.what() + " Nothing was written.");
        }
        if (!success(committed.status)) {
            abort();
            auto reply = body(committed.body);
            throw ApplyError("ArangoDB didn't commit the batch: " + error(reply.get(), committed.status) + " Nothing was written.");
        }
    }
};
