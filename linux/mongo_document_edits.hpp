#pragma once

// Reviewed document edits for MongoDB (README, MongoDB). Documents are edited as relaxed Extended JSON; a field the
// user left as it was keeps its exact BSON type. An edit is replaceOne and a delete deleteOne, each filtered on the
// whole original document ({_id, $expr: {$eq: ["$$ROOT", {$literal: original}]}}), so any change made since staging
// matches nothing and is a conflict. A replica set or sharded cluster applies the batch in one transaction; a
// standalone server applies it one change at a time and stops at the first conflict.

#include "document_edits.hpp"
#include "mongo_workspace.hpp"

#include <mongoc/mongoc.h>

#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

class MongoDocumentEdits {
    using Change = DocumentEdits::Change;
    using Kind = DocumentEdits::Kind;
    using Bson = std::unique_ptr<bson_t, decltype(&bson_destroy)>;
    std::shared_ptr<MongoWorkspace> session;

    static Bson empty() { return Bson(bson_new(), bson_destroy); }

    static Bson parse(const std::string& text) {
        bson_error_t error{};
        Bson document(bson_new_from_json(reinterpret_cast<const uint8_t*>(text.data()), static_cast<ssize_t>(text.size()), &error), bson_destroy);
        if (!document) throw std::invalid_argument(std::string("Enter the document as relaxed Extended JSON: ") + error.message);
        return document;
    }

    static std::string json(const bson_t* document, bool canonical) {
        std::unique_ptr<char, decltype(&bson_free)> text(canonical ? bson_as_canonical_extended_json(document, nullptr) :
            bson_as_relaxed_extended_json(document, nullptr), bson_free);
        if (!text) throw std::runtime_error("MongoDB returned a document that could not be displayed.");
        return text.get();
    }

    // One value as relaxed or canonical Extended JSON, without the wrapper document it is written through.
    static std::string valueJson(const bson_iter_t& value, bool canonical) {
        Bson holder = empty();
        bson_append_iter(holder.get(), "v", 1, &value);
        auto text = json(holder.get(), canonical);
        const auto start = text.find(':') + 1, end = text.rfind('}');
        text = text.substr(start, end - start);
        text.erase(0, text.find_first_not_of(' '));
        text.erase(text.find_last_not_of(' ') + 1);
        return text;
    }

    static bool find(const bson_t* document, const char* key, bson_iter_t& found) {
        return bson_iter_init_find(&found, document, key);
    }

    static std::string label(const bson_iter_t& id) {
        std::string text;
        if (BSON_ITER_HOLDS_OID(&id)) { char hex[25]; bson_oid_to_string(bson_iter_oid(&id), hex); text = hex; }
        else if (BSON_ITER_HOLDS_UTF8(&id)) text = bson_iter_utf8(&id, nullptr);
        else text = valueJson(id, false);
        if (g_utf8_strlen(text.c_str(), -1) > 60) {
            const auto end = g_utf8_offset_to_pointer(text.c_str(), 59);
            text = text.substr(0, static_cast<size_t>(end - text.c_str())) + "…";
        }
        return text;
    }

    static void checkValues(bson_iter_t entries) {
        while (bson_iter_next(&entries)) {
            const auto type = bson_iter_type(&entries);
            if (type == BSON_TYPE_CODE || type == BSON_TYPE_CODEWSCOPE)
                throw std::invalid_argument("This workspace blocks server-side JavaScript, so a document can't hold code.");
            bson_iter_t children;
            if (bson_iter_recurse(&entries, &children)) checkValues(children);
        }
    }

    // The edited value with every part the user left as it was (the same relaxed Extended JSON) taken from the
    // original, so its exact BSON type is kept; a changed whole number keeps the original's numeric type when it fits.
    static void preserve(bson_t* out, const char* key, const bson_iter_t* original, const bson_iter_t& edited) {
        if (original && valueJson(*original, false) == valueJson(edited, false)) { bson_append_iter(out, key, -1, original); return; }
        if (original && BSON_ITER_HOLDS_DOCUMENT(original) && BSON_ITER_HOLDS_DOCUMENT(&edited)) {
            bson_t child;
            bson_append_document_begin(out, key, -1, &child);
            merge(&child, *original, edited, false);
            bson_append_document_end(out, &child);
            return;
        }
        if (original && BSON_ITER_HOLDS_ARRAY(original) && BSON_ITER_HOLDS_ARRAY(&edited)) {
            bson_t child;
            bson_append_array_begin(out, key, -1, &child);
            merge(&child, *original, edited, true);
            bson_append_array_end(out, &child);
            return;
        }
        if (original && (BSON_ITER_HOLDS_INT32(&edited) || BSON_ITER_HOLDS_INT64(&edited))) {
            const auto whole = BSON_ITER_HOLDS_INT32(&edited) ? bson_iter_int32(&edited) : bson_iter_int64(&edited);
            if (BSON_ITER_HOLDS_INT64(original)) { bson_append_int64(out, key, -1, whole); return; }
            if (BSON_ITER_HOLDS_DOUBLE(original) && std::llabs(whole) < (1LL << 53)) { bson_append_double(out, key, -1, static_cast<double>(whole)); return; }
        }
        bson_append_iter(out, key, -1, &edited);
    }

    static void merge(bson_t* out, const bson_iter_t& original, const bson_iter_t& edited, bool array) {
        bson_iter_t before, after;
        bson_iter_recurse(&original, &before);
        bson_iter_recurse(&edited, &after);
        mergeFields(out, before, after, array);
    }

    // Each field of edited, preserved against the original's field of the same name (or the same position in an array).
    static void mergeFields(bson_t* out, const bson_iter_t& before, bson_iter_t after, bool array) {
        size_t position = 0;
        while (bson_iter_next(&after)) {
            bson_iter_t match = before;
            bool found = false;
            if (array) { for (size_t i = 0; i <= position && (found = bson_iter_next(&match)); ++i) {} }
            else found = bson_iter_find(&match, bson_iter_key(&after));
            const auto key = array ? std::to_string(position) : std::string(bson_iter_key(&after));
            preserve(out, key.c_str(), found ? &match : nullptr, after);
            ++position;
        }
    }

    static Bson filter(const Change& change) {
        auto original = parse(*change.original);
        bson_iter_t id;
        if (!find(original.get(), "_id", id)) throw std::runtime_error("The staged document has no _id.");
        auto result = empty();
        bson_append_iter(result.get(), "_id", 3, &id);
        bson_t expr, eq, literal;
        bson_append_document_begin(result.get(), "$expr", 5, &expr);
        bson_append_array_begin(&expr, "$eq", 3, &eq);
        bson_append_utf8(&eq, "0", 1, "$$ROOT", 6);
        bson_append_document_begin(&eq, "1", 1, &literal);
        bson_append_document(&literal, "$literal", 8, original.get());
        bson_append_document_end(&eq, &literal);
        bson_append_array_end(&expr, &eq);
        bson_append_document_end(result.get(), &expr);
        return result;
    }

    using Collection = std::unique_ptr<mongoc_collection_t, decltype(&mongoc_collection_destroy)>;
    Collection collection(const std::string& name) const {
        return Collection(mongoc_client_get_collection(session->clientHandle(), session->name().c_str(), name.c_str()), mongoc_collection_destroy);
    }

    struct Conflict : std::runtime_error { using std::runtime_error::runtime_error; };
    struct Failure : std::runtime_error {
        uint32_t code;
        bool transient;
        Failure(const std::string& message, uint32_t code, bool transient) : std::runtime_error(message), code(code), transient(transient) {}
    };

    static int64_t count(const bson_t* reply, const char* name) {
        bson_iter_t value;
        return bson_iter_init_find(&value, reply, name) && BSON_ITER_HOLDS_NUMBER(&value) ? bson_iter_as_int64(&value) : -1;
    }

    // A failed write, with the server's code from the error or the reply's first write error.
    static Failure failure(const bson_error_t& error, const bson_t* reply) {
        uint32_t code = error.code;
        bson_iter_t writes, first, inner;
        if (reply && bson_iter_init_find(&writes, reply, "writeErrors") && bson_iter_recurse(&writes, &first) && bson_iter_next(&first) &&
            bson_iter_recurse(&first, &inner) && bson_iter_find(&inner, "code")) code = static_cast<uint32_t>(bson_iter_as_int64(&inner));
        return Failure(error.message, code, reply && mongoc_error_has_label(reply, "TransientTransactionError"));
    }

    void apply(mongoc_client_session_t* transaction, const Change& change, size_t index) const {
        auto target = collection(change.collection.name);
        auto options = empty();
        bson_error_t error{};
        if (transaction && !mongoc_client_session_append(transaction, options.get(), &error)) throw Failure(error.message, error.code, false);
        bson_t reply;
        bson_init(&reply);
        std::unique_ptr<bson_t, decltype(&bson_destroy)> keep(&reply, bson_destroy);
        const auto who = DocumentEdits::name(change, index);
        if (change.kind == Kind::insert) {
            auto document = parse(*change.edited);
            if (!mongoc_collection_insert_one(target.get(), document.get(), options.get(), &reply, &error)) {
                auto failed = failure(error, &reply);
                if (failed.code == 11000) throw Conflict(who + " conflicted: a document with this _id is already in " + change.collection.name + ".");
                throw failed;
            }
        } else if (change.kind == Kind::edit) {
            auto replacement = parse(*change.edited);
            if (!mongoc_collection_replace_one(target.get(), filter(change).get(), replacement.get(), options.get(), &reply, &error)) throw failure(error, &reply);
            if (count(&reply, "matchedCount") != 1) throw Conflict(who + " conflicted: the document changed or was deleted since it was staged.");
        } else {
            if (!mongoc_collection_delete_one(target.get(), filter(change).get(), options.get(), &reply, &error)) throw failure(error, &reply);
            if (count(&reply, "deletedCount") != 1) throw Conflict(who + " conflicted: the document changed or was already deleted since it was staged.");
        }
    }

    // The message for an error the server returned while writing, with "This account can't write …" for permissions.
    std::string message(const std::exception& error, const Change& change, size_t index) const {
        if (dynamic_cast<const Conflict*>(&error)) return error.what();
        const auto who = DocumentEdits::name(change, index);
        if (auto failed = dynamic_cast<const Failure*>(&error); failed && failed->code == 13)
            return "This account can't write to " + session->name() + "." + change.collection.name + ". " + who + " was refused.";
        return who + " failed: " + error.what();
    }

public:
    explicit MongoDocumentEdits(std::shared_ptr<MongoWorkspace> session) : session(std::move(session)) {}

    // host:port[,host:port]/database, for the review's connection line.
    std::string target() const {
        std::string hosts;
        if (auto uri = mongoc_client_get_uri(session->clientHandle()))
            for (auto host = mongoc_uri_get_hosts(uri); host; host = host->next)
                hosts += (hosts.empty() ? "" : ",") + std::string(host->host_and_port);
        return hosts + "/" + session->name();
    }

    // A document's key as staged changes carry it: its _id as canonical Extended JSON, wrapped in a document.
    static std::string documentKey(const bson_iter_t& id) {
        auto holder = Bson(bson_new(), bson_destroy);
        bson_append_iter(holder.get(), "_id", 3, &id);
        return json(holder.get(), true);
    }

    // The key of a document shown as Extended JSON (a browsed document), or nothing when it has no _id.
    static std::optional<std::string> keyOf(const std::string& document) {
        bson_error_t error{};
        Bson parsed(bson_new_from_json(reinterpret_cast<const uint8_t*>(document.data()), static_cast<ssize_t>(document.size()), &error), bson_destroy);
        bson_iter_t id;
        if (!parsed || !bson_iter_init_find(&id, parsed.get(), "_id")) return std::nullopt;
        return documentKey(id);
    }

    DocumentEdits::Collection inspect(const std::string& name, GCancellable* cancel) const {
        if (name.starts_with("system.")) return {name, name + " is a system collection, so it is read-only here."};
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("Cancelled.");
        auto options = empty();
        bson_t filterDocument;
        bson_append_document_begin(options.get(), "filter", 6, &filterDocument);
        bson_append_utf8(&filterDocument, "name", 4, name.c_str(), -1);
        bson_append_document_end(options.get(), &filterDocument);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_database_find_collections_with_opts(session->databaseHandle(), options.get()), mongoc_cursor_destroy);
        const bson_t* entry = nullptr;
        std::optional<std::string> type;
        while (mongoc_cursor_next(cursor.get(), &entry)) {
            bson_iter_t value;
            type = bson_iter_init_find(&value, entry, "type") && BSON_ITER_HOLDS_UTF8(&value) ? bson_iter_utf8(&value, nullptr) : "collection";
        }
        bson_error_t error{};
        if (mongoc_cursor_error(cursor.get(), &error)) throw std::runtime_error(std::string("MongoDB could not list the collection: ") + error.message);
        if (!type) return {name, name + " is no longer in this database. Refresh the collections."};
        if (*type == "view") return {name, name + " is a view. Views are read-only here; edit the collection it reads from."};
        if (*type == "timeseries") return {name, name + " is a time series collection, so it is read-only here."};
        if (*type != "collection") return {name, name + " is a " + *type + ", not a collection, so it is read-only here."};
        return {name, ""};
    }

    Change snapshot(const DocumentEdits::Collection& target, Kind kind, const std::string& key, GCancellable* cancel) const {
        if (!target.editable()) throw std::invalid_argument(target.readOnly);
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("Cancelled.");
        auto selector = parse(key);
        bson_iter_t id;
        find(selector.get(), "_id", id);
        auto options = empty();
        bson_append_int64(options.get(), "limit", 5, 2);
        auto source = collection(target.name);
        std::unique_ptr<mongoc_cursor_t, decltype(&mongoc_cursor_destroy)> cursor(
            mongoc_collection_find_with_opts(source.get(), selector.get(), options.get(), nullptr), mongoc_cursor_destroy);
        const bson_t* document = nullptr;
        std::optional<std::pair<std::string, std::string>> found;
        int matches = 0;
        while (mongoc_cursor_next(cursor.get(), &document)) { ++matches; found = {json(document, true), json(document, false)}; }
        bson_error_t error{};
        if (mongoc_cursor_error(cursor.get(), &error)) throw std::runtime_error(std::string("MongoDB could not read the document: ") + error.message);
        if (matches != 1) throw std::invalid_argument("The document " + label(id) + " is no longer in " + target.name + ". Read the collection again.");
        Change change;
        change.kind = kind;
        change.collection = target;
        change.key = key;
        change.label = label(id);
        change.original = found->first;
        change.originalShown = found->second;
        return change;
    }

    static std::string newDocument(const DocumentEdits::Collection&) { return "{\n  \n}"; }

    Change check(const DocumentEdits::Collection& target, const std::optional<Change>& original, const std::string& text) const {
        if (!target.editable()) throw std::invalid_argument(target.readOnly);
        try {
            auto root = DocumentEdits::parse(text);
            if (!JSON_NODE_HOLDS_OBJECT(root.get())) throw std::invalid_argument("A document must be one JSON object, in braces.");
        } catch (const std::invalid_argument& error) {
            if (std::string(error.what()) == "A document must be one JSON object, in braces.") throw;
            throw std::invalid_argument(std::string("Enter the document as relaxed Extended JSON: ") + error.what());
        }
        auto edited = parse(text);
        bson_iter_t fields;
        bson_iter_init(&fields, edited.get());
        while (bson_iter_next(&fields))
            if (bson_iter_key(&fields)[0] == '$')
                throw std::invalid_argument(std::string("A top-level field can't start with $ (") + bson_iter_key(&fields) +
                    "). Write the whole document, not update operators.");
        bson_iter_init(&fields, edited.get());
        checkValues(fields);
        if (!original) {
            Change change;
            change.kind = Kind::insert;
            change.collection = target;
            bson_iter_t id;
            if (find(edited.get(), "_id", id)) change.label = label(id);
            change.edited = json(edited.get(), true);
            change.editedShown = json(edited.get(), false);
            return change;
        }
        auto before = parse(*original->original);
        bson_iter_t beforeId, editedId;
        find(before.get(), "_id", beforeId);
        auto kept = empty();
        if (!find(edited.get(), "_id", editedId)) bson_append_iter(kept.get(), "_id", 3, &beforeId);
        else if (valueJson(editedId, false) != valueJson(beforeId, false))
            throw std::invalid_argument("The _id can't change. Insert a copy with the new _id and delete this document instead.");
        bson_iter_t beforeFields, afterFields;
        bson_iter_init(&beforeFields, before.get());
        bson_iter_init(&afterFields, edited.get());
        mergeFields(kept.get(), beforeFields, afterFields, false);
        if (json(kept.get(), true) == *original->original) throw std::invalid_argument("No changed values to stage.");
        auto change = *original;
        change.kind = Kind::edit;
        change.edited = json(kept.get(), true);
        change.editedShown = json(kept.get(), false);
        return change;
    }

    std::vector<std::string> plan(const Change& change) const {
        std::string name;
        DocumentEdits::escape(name, change.collection.name.c_str());
        const auto collection = "db.getCollection(" + name + ")";
        if (change.kind == Kind::insert) {
            auto document = parse(*change.edited);
            bson_iter_t id;
            return {collection + ".insertOne(\n  " + *change.edited + "\n)" +
                (find(document.get(), "_id", id) ? "" : "\nThe driver adds a new ObjectId as _id.")};
        }
        if (change.kind == Kind::edit)
            return {collection + ".replaceOne(\n  " + json(filter(change).get(), true) + ",\n  " + *change.edited +
                "\n)\nExpect 1 matched; 0 matched is a conflict."};
        return {collection + ".deleteOne(\n  " + json(filter(change).get(), true) + "\n)\nExpect 1 deleted; 0 deleted is a conflict."};
    }

    std::optional<std::string> nonAtomic(GCancellable* cancel) const {
        if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("Cancelled.");
        auto [hello, code] = session->adminCommand(R"({"hello": 1})");
        if (!hello) throw std::runtime_error("MongoDB did not answer. Check the endpoint, TLS, and credentials.");
        (void)code;
        if (!MongoWorkspace::field(hello.get(), {"setName"}).empty() || MongoWorkspace::field(hello.get(), {"msg"}) == "isdbgrid") return std::nullopt;
        return std::string("This is a standalone MongoDB server, which can't apply a batch atomically.");
    }

    void applyAll(const std::vector<Change>& changes, GCancellable* cancel) const {
        using DocumentEdits::ApplyError;
        if (changes.empty()) return;
        const auto cancelled = [&] { return cancel && g_cancellable_is_cancelled(cancel); };
        if (!nonAtomic(cancel)) {
            bson_error_t error{};
            std::unique_ptr<mongoc_client_session_t, decltype(&mongoc_client_session_destroy)> transaction(
                mongoc_client_start_session(session->clientHandle(), nullptr, &error), mongoc_client_session_destroy);
            if (!transaction) throw ApplyError(std::string("MongoDB didn't start a session: ") + error.message + " Nothing was written.");
            if (!mongoc_client_session_start_transaction(transaction.get(), nullptr, &error))
                throw ApplyError(std::string("MongoDB didn't start the transaction: ") + error.message + " Nothing was written.");
            const auto abort = [&] {
                bson_error_t ignored{};
                if (mongoc_client_session_in_transaction(transaction.get())) mongoc_client_session_abort_transaction(transaction.get(), &ignored);
            };
            size_t index = 0;
            try {
                for (; index < changes.size(); ++index) {
                    if (cancelled()) { abort(); throw ApplyError("Apply cancelled; the transaction was rolled back and nothing was written."); }
                    apply(transaction.get(), changes[index], index);
                }
                bson_t reply;
                if (!mongoc_client_session_commit_transaction(transaction.get(), &reply, &error)) {
                    const bool transient = mongoc_error_has_label(&reply, "TransientTransactionError") ||
                        mongoc_error_has_label(&reply, "UnknownTransactionCommitResult");
                    bson_destroy(&reply);
                    throw Failure(error.message, error.code, transient);
                }
                bson_destroy(&reply);
            } catch (const ApplyError&) {
                throw;
            } catch (const std::exception& problem) {
                abort();
                auto failed = dynamic_cast<const Failure*>(&problem);
                std::string what;
                if (index < changes.size())
                    what = failed && failed->transient ? DocumentEdits::name(changes[index], index) + " conflicted with another write in progress." :
                        message(problem, changes[index], index);
                else what = failed && failed->transient ? "The commit conflicted with another write." : std::string("The commit failed: ") + problem.what();
                throw ApplyError(what + " The transaction was rolled back; nothing was written.");
            }
            return;
        }
        for (size_t index = 0; index < changes.size(); ++index) {
            if (cancelled()) {
                auto who = DocumentEdits::name(changes[index], index);
                who[0] = 'c';
                throw ApplyError("Apply cancelled before " + who + " was written. " + DocumentEdits::written(index, changes.size()), index);
            }
            try { apply(nullptr, changes[index], index); }
            catch (const std::exception& problem) {
                throw ApplyError(message(problem, changes[index], index) + " " + DocumentEdits::written(index, changes.size()), index);
            }
        }
    }
};
