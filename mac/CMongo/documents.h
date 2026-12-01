#include <mongoc/mongoc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Reviewed document edits (README, MongoDB): the BSON work behind MongoDocumentEdits.swift, kept on the C side
// because libbson's structs are over-aligned. Strings returned here are freed with bson_free; errors come back as
// "code:message".

static inline char *cowboy_doc_error(const bson_error_t *error) {
    return bson_strdup_printf("%u:%s", error->code, error->message);
}

// Relaxed Extended JSON as the editor and the diff show it. libbson writes doubles with up to 20 significant digits
// (0.1 as 0.10000000000000000555); here a finite double is written in the shortest form that reads back to the same
// value, with ".0" kept on whole values (40.0) as the Windows edition writes them. NaN and Infinity, and every other
// type, are written as libbson writes them ({"$numberDouble": "NaN"} and so on).
static inline void cowboy_doc_relaxed_double(bson_string_t *out, double value) {
    char text[40];
    snprintf(text, sizeof text, "%.15g", value);
    if (strtod(text, NULL) != value) snprintf(text, sizeof text, "%.17g", value);
    bson_string_append(out, text);
    if (!strpbrk(text, ".eE")) bson_string_append(out, ".0");
}

static inline void cowboy_doc_relaxed_entries(bson_string_t *out, bson_iter_t *entries, bool array);

static inline void cowboy_doc_relaxed_value(bson_string_t *out, const bson_iter_t *iter) {
    bson_type_t type = bson_iter_type(iter);
    if (type == BSON_TYPE_DOUBLE && isfinite(bson_iter_double(iter))) { cowboy_doc_relaxed_double(out, bson_iter_double(iter)); return; }
    if (type == BSON_TYPE_DOCUMENT || type == BSON_TYPE_ARRAY) {
        bson_iter_t children;
        if (bson_iter_recurse(iter, &children)) { cowboy_doc_relaxed_entries(out, &children, type == BSON_TYPE_ARRAY); return; }
    }
    // Everything else as libbson writes it: { "v" : <value> } without the wrapper.
    bson_t wrapper = BSON_INITIALIZER;
    bson_append_iter(&wrapper, "v", 1, iter);
    char *text = bson_as_relaxed_extended_json(&wrapper, NULL);
    bson_destroy(&wrapper);
    if (!text) { bson_string_append(out, "null"); return; }
    size_t length = strlen(text);
    const char *prefix = "{ \"v\" : ";
    size_t start = strncmp(text, prefix, strlen(prefix)) == 0 ? strlen(prefix) : 0;
    size_t end = length >= 2 && strcmp(text + length - 2, " }") == 0 ? length - 2 : length;
    char *value = bson_strndup(text + start, end > start ? end - start : 0);
    bson_string_append(out, value);
    bson_free(value);
    bson_free(text);
}

static inline void cowboy_doc_relaxed_entries(bson_string_t *out, bson_iter_t *entries, bool array) {
    bson_string_append(out, array ? "[ " : "{ ");
    bool first = true;
    while (bson_iter_next(entries)) {
        if (!first) bson_string_append(out, ", ");
        first = false;
        if (!array) {
            char *key = bson_utf8_escape_for_json(bson_iter_key(entries), -1);
            bson_string_append_printf(out, "\"%s\" : ", key ? key : "");
            bson_free(key);
        }
        cowboy_doc_relaxed_value(out, entries);
    }
    bson_string_append(out, array ? " ]" : " }");
}

static inline char *cowboy_doc_relaxed_json(const bson_t *document) {
    bson_iter_t entries;
    if (!bson_iter_init(&entries, document)) return NULL;
    bson_string_t *out = bson_string_new(NULL);
    cowboy_doc_relaxed_entries(out, &entries, false);
    return bson_string_free(out, false);
}

// A document given as Extended JSON (canonical or relaxed) rendered again, relaxed or canonical; NULL with *error set
// when it isn't valid Extended JSON.
static inline char *cowboy_doc_convert(const char *json, bool relaxed, char **error) {
    bson_error_t failure;
    bson_t *document = bson_new_from_json((const uint8_t *)json, -1, &failure);
    if (!document) { *error = bson_strdup(failure.message); return NULL; }
    char *text = relaxed ? cowboy_doc_relaxed_json(document) : bson_as_canonical_extended_json(document, NULL);
    bson_destroy(document);
    return text;
}

// {"_id": <id>} of a document, as canonical Extended JSON; NULL when it has no _id.
static inline char *cowboy_doc_key(const char *json) {
    bson_t *document = bson_new_from_json((const uint8_t *)json, -1, NULL);
    if (!document) return NULL;
    bson_iter_t iter;
    char *text = NULL;
    if (bson_iter_init_find(&iter, document, "_id")) {
        bson_t key = BSON_INITIALIZER;
        bson_append_iter(&key, "_id", -1, &iter);
        text = bson_as_canonical_extended_json(&key, NULL);
        bson_destroy(&key);
    }
    bson_destroy(document);
    return text;
}

// Whether a document holds server-side JavaScript anywhere.
static inline bool cowboy_doc_has_code_iter(bson_iter_t *iter) {
    while (bson_iter_next(iter)) {
        bson_type_t type = bson_iter_type(iter);
        if (type == BSON_TYPE_CODE || type == BSON_TYPE_CODEWSCOPE) return true;
        bson_iter_t child;
        if ((type == BSON_TYPE_DOCUMENT || type == BSON_TYPE_ARRAY) && bson_iter_recurse(iter, &child) && cowboy_doc_has_code_iter(&child)) return true;
    }
    return false;
}

static inline bool cowboy_doc_has_code(const char *json) {
    bson_t *document = bson_new_from_json((const uint8_t *)json, -1, NULL);
    if (!document) return false;
    bson_iter_t iter;
    bool found = bson_iter_init(&iter, document) && cowboy_doc_has_code_iter(&iter);
    bson_destroy(document);
    return found;
}

// Whether two values read the same as relaxed Extended JSON.
static inline bool cowboy_doc_same(const bson_iter_t *a, const bson_iter_t *b) {
    bson_t x = BSON_INITIALIZER, y = BSON_INITIALIZER;
    bson_append_iter(&x, "v", 1, a);
    bson_append_iter(&y, "v", 1, b);
    char *p = cowboy_doc_relaxed_json(&x), *q = cowboy_doc_relaxed_json(&y);
    bool same = p && q && strcmp(p, q) == 0;
    bson_free(p); bson_free(q);
    bson_destroy(&x); bson_destroy(&y);
    return same;
}

static inline void cowboy_doc_preserve_value(bson_t *out, const char *key, const bson_iter_t *original, const bson_iter_t *edited);

// The edited children of a document or array, each kept from the original where it reads the same.
static inline void cowboy_doc_preserve_children(bson_t *out, const bson_iter_t *original, const bson_iter_t *edited, bool array) {
    bson_iter_t edits;
    if (!bson_iter_recurse(edited, &edits)) return;
    uint32_t index = 0;
    while (bson_iter_next(&edits)) {
        bson_iter_t from;
        bool found = false;
        if (bson_iter_recurse(original, &from)) {
            if (array) {
                for (uint32_t i = 0; i <= index && (found = bson_iter_next(&from)); i++) {}
            } else {
                while ((found = bson_iter_next(&from)) && strcmp(bson_iter_key(&from), bson_iter_key(&edits)) != 0) {}
            }
        }
        if (found) cowboy_doc_preserve_value(out, bson_iter_key(&edits), &from, &edits);
        else bson_append_iter(out, bson_iter_key(&edits), -1, &edits);
        index++;
    }
}

// As MongoWorkspace.Preserve on Windows: a value the user left as it was (the same relaxed Extended JSON) keeps its
// exact BSON type; a changed whole number keeps the original's numeric type when it fits.
static inline void cowboy_doc_preserve_value(bson_t *out, const char *key, const bson_iter_t *original, const bson_iter_t *edited) {
    bson_type_t from = bson_iter_type(original), to = bson_iter_type(edited);
    if (cowboy_doc_same(original, edited)) { bson_append_iter(out, key, -1, original); return; }
    if ((from == BSON_TYPE_DOCUMENT && to == BSON_TYPE_DOCUMENT) || (from == BSON_TYPE_ARRAY && to == BSON_TYPE_ARRAY)) {
        bson_t child;
        bool array = to == BSON_TYPE_ARRAY;
        if (array) bson_append_array_begin(out, key, -1, &child); else bson_append_document_begin(out, key, -1, &child);
        cowboy_doc_preserve_children(&child, original, edited, array);
        if (array) bson_append_array_end(out, &child); else bson_append_document_end(out, &child);
        return;
    }
    if (to == BSON_TYPE_INT32 || to == BSON_TYPE_INT64) {
        int64_t whole = bson_iter_as_int64(edited);
        if (from == BSON_TYPE_INT64) { bson_append_int64(out, key, -1, whole); return; }
        if (from == BSON_TYPE_DOUBLE && llabs(whole) < (1LL << 53)) { bson_append_double(out, key, -1, (double)whole); return; }
    }
    bson_append_iter(out, key, -1, edited);
}

// The edited document (Extended JSON) with every part left as it was taken from the original (canonical Extended
// JSON), as canonical Extended JSON; *unchanged says whether it is the original exactly. NULL with *error when the
// edited text isn't valid Extended JSON.
static inline char *cowboy_doc_preserve(const char *original_json, const char *edited_json, bool *unchanged, char **error) {
    bson_error_t failure;
    bson_t *original = bson_new_from_json((const uint8_t *)original_json, -1, &failure);
    if (!original) { *error = bson_strdup(failure.message); return NULL; }
    bson_t *edited = bson_new_from_json((const uint8_t *)edited_json, -1, &failure);
    if (!edited) { bson_destroy(original); *error = bson_strdup(failure.message); return NULL; }
    bson_t merged = BSON_INITIALIZER;
    bson_iter_t edits;
    if (bson_iter_init(&edits, edited)) {
        while (bson_iter_next(&edits)) {
            bson_iter_t from;
            if (bson_iter_init_find(&from, original, bson_iter_key(&edits))) cowboy_doc_preserve_value(&merged, bson_iter_key(&edits), &from, &edits);
            else bson_append_iter(&merged, bson_iter_key(&edits), -1, &edits);
        }
    }
    *unchanged = bson_equal(&merged, original);
    char *text = bson_as_canonical_extended_json(&merged, NULL);
    bson_destroy(&merged);
    bson_destroy(edited);
    bson_destroy(original);
    return text;
}

// {"_id": <id>, "$expr": {"$eq": ["$$ROOT", {"$literal": <original>}]}}: matches only the document exactly as it was.
static inline bson_t *cowboy_doc_filter_bson(const char *original_json) {
    bson_t *original = bson_new_from_json((const uint8_t *)original_json, -1, NULL);
    if (!original) return NULL;
    bson_t *filter = bson_new();
    bson_iter_t id;
    if (bson_iter_init_find(&id, original, "_id")) bson_append_iter(filter, "_id", 3, &id);
    bson_t expr, eq, literal;
    bson_append_document_begin(filter, "$expr", 5, &expr);
    bson_append_array_begin(&expr, "$eq", 3, &eq);
    bson_append_utf8(&eq, "0", 1, "$$ROOT", 6);
    bson_append_document_begin(&eq, "1", 1, &literal);
    bson_append_document(&literal, "$literal", 8, original);
    bson_append_document_end(&eq, &literal);
    bson_append_array_end(&expr, &eq);
    bson_append_document_end(filter, &expr);
    bson_destroy(original);
    return filter;
}

static inline char *cowboy_doc_filter(const char *original_json) {
    bson_t *filter = cowboy_doc_filter_bson(original_json);
    if (!filter) return NULL;
    char *text = bson_as_canonical_extended_json(filter, NULL);
    bson_destroy(filter);
    return text;
}

// The one document matching {"_id": …} (key_json), as canonical Extended JSON; NULL when there is none (or more than
// one), with *error set when the server refused.
static inline char *cowboy_doc_find(mongoc_client_t *client, const char *database, const char *collection, const char *key_json, char **error) {
    bson_t *filter = bson_new_from_json((const uint8_t *)key_json, -1, NULL);
    if (!filter) return NULL;
    mongoc_collection_t *handle = mongoc_client_get_collection(client, database, collection);
    bson_t *options = BCON_NEW("limit", BCON_INT64(2), "maxTimeMS", BCON_INT64(10000));
    mongoc_cursor_t *cursor = mongoc_collection_find_with_opts(handle, filter, options, NULL);
    const bson_t *document;
    char *text = NULL;
    int found = 0;
    while (mongoc_cursor_next(cursor, &document)) {
        found++;
        if (found == 1) text = bson_as_canonical_extended_json(document, NULL);
    }
    bson_error_t failure;
    if (mongoc_cursor_error(cursor, &failure)) *error = cowboy_doc_error(&failure);
    if (found != 1) { bson_free(text); text = NULL; }
    mongoc_cursor_destroy(cursor);
    bson_destroy(options);
    mongoc_collection_destroy(handle);
    bson_destroy(filter);
    return text;
}

// A client session with a transaction started; NULL with *error.
static inline mongoc_client_session_t *cowboy_doc_begin(mongoc_client_t *client, char **error) {
    bson_error_t failure;
    mongoc_client_session_t *session = mongoc_client_start_session(client, NULL, &failure);
    if (!session) { *error = cowboy_doc_error(&failure); return NULL; }
    if (!mongoc_client_session_start_transaction(session, NULL, &failure)) {
        *error = cowboy_doc_error(&failure);
        mongoc_client_session_destroy(session);
        return NULL;
    }
    return session;
}

static inline bool cowboy_doc_commit(mongoc_client_session_t *session, char **error, bool *transient) {
    bson_error_t failure;
    bson_t reply;
    bool ok = mongoc_client_session_commit_transaction(session, &reply, &failure);
    if (!ok) { *error = cowboy_doc_error(&failure); *transient = mongoc_error_has_label(&reply, "TransientTransactionError"); }
    bson_destroy(&reply);
    return ok;
}

static inline void cowboy_doc_end(mongoc_client_session_t *session) {
    if (mongoc_client_session_in_transaction(session)) mongoc_client_session_abort_transaction(session, NULL);
    mongoc_client_session_destroy(session);
}

// One write: kind 0 insertOne(document), 1 replaceOne(filter on original, document), 2 deleteOne(filter on original).
// *count is insertedCount, matchedCount or deletedCount. On failure *error is "code:message" and *transient says
// whether the server labelled it a transient transaction error.
static inline bool cowboy_doc_write(mongoc_client_t *client, mongoc_client_session_t *session, const char *database,
                                    const char *collection, int kind, const char *original_json, const char *document_json,
                                    int64_t *count, char **error, bool *transient) {
    bson_error_t failure;
    bson_t *document = document_json ? bson_new_from_json((const uint8_t *)document_json, -1, &failure) : NULL;
    bson_t *filter = original_json ? cowboy_doc_filter_bson(original_json) : NULL;
    if ((document_json && !document) || (original_json && !filter)) {
        *error = bson_strdup("0:The staged document could not be read.");
        if (document) bson_destroy(document);
        if (filter) bson_destroy(filter);
        return false;
    }
    bson_t options = BSON_INITIALIZER, reply;
    bool ok = !session || mongoc_client_session_append(session, &options, &failure);
    mongoc_collection_t *handle = mongoc_client_get_collection(client, database, collection);
    if (ok) {
        if (kind == 0) ok = mongoc_collection_insert_one(handle, document, &options, &reply, &failure);
        else if (kind == 1) ok = mongoc_collection_replace_one(handle, filter, document, &options, &reply, &failure);
        else ok = mongoc_collection_delete_one(handle, filter, &options, &reply, &failure);
        const char *field = kind == 0 ? "insertedCount" : kind == 1 ? "matchedCount" : "deletedCount";
        bson_iter_t iter;
        *count = bson_iter_init_find(&iter, &reply, field) ? bson_iter_as_int64(&iter) : 0;
        if (!ok) *transient = mongoc_error_has_label(&reply, "TransientTransactionError");
        bson_destroy(&reply);
    }
    if (!ok) *error = cowboy_doc_error(&failure);
    mongoc_collection_destroy(handle);
    bson_destroy(&options);
    if (document) bson_destroy(document);
    if (filter) bson_destroy(filter);
    return ok;
}
