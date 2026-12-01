#include <mongoc/mongoc.h>
#include <string.h>

// Runs one admin command (given as JSON) and returns the reply as relaxed Extended JSON, or NULL with *error set to
// "code:message". The caller frees both with bson_free.
static inline char *cowboy_admin_command(mongoc_client_t *client, const char *json, char **error) {
    bson_error_t failure;
    bson_t *command = bson_new_from_json((const uint8_t *)json, -1, &failure);
    if (!command) { *error = bson_strdup(failure.message); return NULL; }
    bson_t reply;
    bool ok = mongoc_client_command_simple(client, "admin", command, NULL, &reply, &failure);
    bson_destroy(command);
    if (!ok) {
        *error = bson_strdup_printf("%u:%s", failure.code, failure.message);
        bson_destroy(&reply);
        return NULL;
    }
    char *text = bson_as_relaxed_extended_json(&reply, NULL);
    bson_destroy(&reply);
    return text;
}

// libbson uses over-aligned structs. Keep their allocation and layout on the C side.
static inline void *cowboy_bson_parse(const char *json, size_t length) {
    return bson_new_from_json((const uint8_t *)json, length, NULL);
}

static inline void cowboy_bson_destroy(void *document) { bson_destroy(document); }
static inline uint32_t cowboy_bson_size(const void *document) { return ((const bson_t *)document)->len; }
static inline char *cowboy_bson_json(const void *document) { return bson_as_canonical_extended_json(document, NULL); }

// aligned_alloc (behind bson_aligned_alloc0) fails on macOS unless the size is a multiple of the alignment.
static inline bson_iter_t *cowboy_bson_iter_alloc(void) {
    const size_t alignment = BSON_ALIGNOF(bson_iter_t);
    const size_t size = (sizeof(bson_iter_t) + alignment - 1) / alignment * alignment;
    return bson_aligned_alloc0(alignment, size);
}

static inline void *cowboy_bson_iterator(const void *document) {
    bson_iter_t *iter = cowboy_bson_iter_alloc();
    if (bson_iter_init(iter, document)) return iter;
    bson_free(iter);
    return NULL;
}

static inline void *cowboy_bson_children(const void *parent) {
    bson_iter_t *iter = cowboy_bson_iter_alloc();
    if (bson_iter_recurse(parent, iter)) return iter;
    bson_free(iter);
    return NULL;
}

static inline bool cowboy_bson_next(void *iter) { return bson_iter_next(iter); }
static inline const char *cowboy_bson_key(const void *iter) { return bson_iter_key(iter); }
static inline bson_type_t cowboy_bson_type(const void *iter) { return bson_iter_type(iter); }

static inline void *cowboy_bson_preview_pipeline(const void *document, size_t count) {
    bson_iter_t root, stages;
    if (!bson_iter_init_find(&root, document, "pipeline") || !bson_iter_recurse(&root, &stages)) return NULL;
    bson_t *result = bson_new();
    bson_t array, limit = BSON_INITIALIZER;
    bool ok = BSON_APPEND_ARRAY_BEGIN(result, "pipeline", &array);
    for (size_t index = 0; ok && index < count; index++) {
        ok = bson_iter_next(&stages) && bson_append_iter(&array, bson_iter_key(&stages), -1, &stages);
    }
    char buffer[16];
    const char *key;
    size_t length = bson_uint32_to_string((uint32_t)count, &key, buffer, sizeof(buffer));
    if (ok) ok = BSON_APPEND_INT32(&limit, "$limit", 51) && bson_append_document(&array, key, (int)length, &limit);
    bson_destroy(&limit);
    if (ok && bson_append_array_end(result, &array)) return result;
    bson_destroy(result);
    return NULL;
}

static inline char *cowboy_bson_value(const void *iter) {
    bson_t value = BSON_INITIALIZER;
    bson_append_iter(&value, "value", -1, iter);
    char *json = bson_as_canonical_extended_json(&value, NULL);
    bson_destroy(&value);
    return json;
}

static inline mongoc_cursor_t *cowboy_mongo_collections(mongoc_client_t *client, const char *name) {
    mongoc_database_t *database = mongoc_client_get_database(client, name);
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_BOOL(&options, "authorizedCollections", true);
    BSON_APPEND_BOOL(&options, "nameOnly", true);
    mongoc_cursor_t *sources = mongoc_database_find_collections_with_opts(database, &options);
    bson_destroy(&options);
    mongoc_database_destroy(database);
    return sources;
}

static inline const char *cowboy_mongo_source(const void *document, bool *is_view) {
    bson_iter_t name, type;
    if (!bson_iter_init_find(&name, document, "name") || !BSON_ITER_HOLDS_UTF8(&name) ||
        !bson_iter_init_find(&type, document, "type") || !BSON_ITER_HOLDS_UTF8(&type)) return NULL;
    *is_view = strcmp(bson_iter_utf8(&type, NULL), "view") == 0;
    return bson_iter_utf8(&name, NULL);
}

static inline mongoc_cursor_t *cowboy_mongo_read(mongoc_collection_t *collection, const void *query, bool aggregate, int order, int32_t offset) {
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
    BSON_APPEND_INT32(&options, "batchSize", 16);
    if (!aggregate) {
        BSON_APPEND_INT32(&options, "limit", 51);
        if (offset > 0) BSON_APPEND_INT32(&options, "skip", offset);
        if (order != 0) {
            bson_t sort;
            BSON_APPEND_DOCUMENT_BEGIN(&options, "sort", &sort);
            BSON_APPEND_INT32(&sort, "_id", order);
            bson_append_document_end(&options, &sort);
        }
    }
    mongoc_cursor_t *cursor = aggregate
        ? mongoc_collection_aggregate(collection, MONGOC_QUERY_NONE, query, &options, NULL)
        : mongoc_collection_find_with_opts(collection, query, &options, NULL);
    bson_destroy(&options);
    return cursor;
}

// A random sample of documents for the schema map: aggregate [{$sample: {size}}], reading only.
static inline mongoc_cursor_t *cowboy_mongo_sample(mongoc_collection_t *collection, int32_t size) {
    bson_t pipeline = BSON_INITIALIZER, stages, stage, sample;
    BSON_APPEND_ARRAY_BEGIN(&pipeline, "pipeline", &stages);
    BSON_APPEND_DOCUMENT_BEGIN(&stages, "0", &stage);
    BSON_APPEND_DOCUMENT_BEGIN(&stage, "$sample", &sample);
    BSON_APPEND_INT32(&sample, "size", size);
    bson_append_document_end(&stage, &sample);
    bson_append_document_end(&stages, &stage);
    bson_append_array_end(&pipeline, &stages);
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_INT32(&options, "maxTimeMS", 30000);
    BSON_APPEND_INT32(&options, "batchSize", 200);
    mongoc_cursor_t *cursor = mongoc_collection_aggregate(collection, MONGOC_QUERY_NONE, &pipeline, &options, NULL);
    bson_destroy(&options);
    bson_destroy(&pipeline);
    return cursor;
}

// The collection's estimated document count from its metadata, or -1.
static inline int64_t cowboy_mongo_estimated(mongoc_collection_t *collection) {
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
    int64_t count = mongoc_collection_estimated_document_count(collection, &options, NULL, NULL, NULL);
    bson_destroy(&options);
    return count;
}

static inline mongoc_cursor_t *cowboy_mongo_indexes(mongoc_collection_t *collection) {
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
    mongoc_cursor_t *cursor = mongoc_collection_find_indexes_with_opts(collection, &options);
    bson_destroy(&options);
    return cursor;
}

static inline const char *cowboy_bson_utf8(const void *iter) {
    return bson_iter_utf8(iter, NULL);
}

static inline void *cowboy_mongo_validation(mongoc_client_t *client, const char *database_name,
                                            const char *collection_name, uint32_t *code) {
    mongoc_database_t *database = mongoc_client_get_database(client, database_name);
    bson_t options = BSON_INITIALIZER, filter;
    BSON_APPEND_DOCUMENT_BEGIN(&options, "filter", &filter);
    BSON_APPEND_UTF8(&filter, "name", collection_name);
    bson_append_document_end(&options, &filter);
    BSON_APPEND_INT32(&options, "maxTimeMS", 10000);
    mongoc_cursor_t *cursor = mongoc_database_find_collections_with_opts(database, &options);
    bson_destroy(&options);
    const bson_t *collection = NULL;
    bson_t *settings = NULL;
    if (mongoc_cursor_next(cursor, &collection)) {
        settings = bson_new();
        bson_iter_t configuration, field;
        if (bson_iter_init_find(&configuration, collection, "options") && BSON_ITER_HOLDS_DOCUMENT(&configuration) &&
            bson_iter_recurse(&configuration, &field)) {
            while (bson_iter_next(&field)) {
                const char *key = bson_iter_key(&field);
                bson_iter_t rules;
                if (strcmp(key, "validationLevel") == 0 || strcmp(key, "validationAction") == 0 ||
                    (strcmp(key, "validator") == 0 && BSON_ITER_HOLDS_DOCUMENT(&field) && bson_iter_recurse(&field, &rules) && bson_iter_next(&rules)))
                    bson_append_iter(settings, key, -1, &field);
            }
        }
    }
    bson_error_t error;
    *code = mongoc_cursor_error(cursor, &error) ? error.code : 0;
    mongoc_cursor_destroy(cursor);
    mongoc_database_destroy(database);
    return settings;
}

static inline bool cowboy_bson_empty(const void *document) {
    return bson_empty((const bson_t *)document);
}

static inline bool cowboy_mongo_next(mongoc_cursor_t *cursor, const void **document) {
    const bson_t *value = NULL;
    if (!mongoc_cursor_next(cursor, &value)) return false;
    *document = value;
    return true;
}

// The Search view's aggregation (README, MongoDB search): a pipeline DB Cowboy builds, given as {"pipeline": [...]} JSON.
static inline mongoc_cursor_t *cowboy_mongo_pipeline(mongoc_collection_t *collection, const char *json, int32_t max_ms, int32_t batch) {
    bson_t *pipeline = bson_new_from_json((const uint8_t *)json, -1, NULL);
    if (!pipeline) return NULL;
    bson_t options = BSON_INITIALIZER;
    BSON_APPEND_INT32(&options, "maxTimeMS", max_ms);
    BSON_APPEND_INT32(&options, "batchSize", batch);
    mongoc_cursor_t *cursor = mongoc_collection_aggregate(collection, MONGOC_QUERY_NONE, pipeline, &options, NULL);
    bson_destroy(&options);
    bson_destroy(pipeline);
    return cursor;
}

// The cursor's error as "code:message", or NULL when it has none. Free with bson_free.
static inline char *cowboy_mongo_error_text(mongoc_cursor_t *cursor) {
    bson_error_t error;
    if (!mongoc_cursor_error(cursor, &error)) return NULL;
    return bson_strdup_printf("%u:%s", error.code, error.message);
}

static inline char *cowboy_bson_relaxed_json(const void *document) { return bson_as_relaxed_extended_json(document, NULL); }

static inline char *cowboy_bson_relaxed_value(const void *iter) {
    bson_t value = BSON_INITIALIZER;
    bson_append_iter(&value, "value", -1, iter);
    char *json = bson_as_relaxed_extended_json(&value, NULL);
    bson_destroy(&value);
    return json;
}

static inline double cowboy_bson_as_double(const void *iter) { return bson_iter_as_double(iter); }

static inline uint32_t cowboy_mongo_error_code(mongoc_cursor_t *cursor) {
    bson_error_t error;
    return mongoc_cursor_error(cursor, &error) ? error.code : 0;
}

// ---- The change stream, time series, validation, GridFS and index health views (MongoExtras.swift). All read. ----

static inline int64_t cowboy_bson_int64(const void *iter) { return bson_iter_as_int64(iter); }
static inline bool cowboy_bson_bool(const void *iter) { return bson_iter_bool(iter); }
static inline int64_t cowboy_bson_date(const void *iter) { return bson_iter_date_time(iter); }

static inline int64_t cowboy_bson_timestamp_seconds(const void *iter) {
    uint32_t seconds = 0, increment = 0;
    bson_iter_timestamp(iter, &seconds, &increment);
    return seconds;
}

// An ObjectId as 24 hex characters; text holds 25 bytes.
static inline void cowboy_bson_oid_hex(const void *iter, char *text) { bson_oid_to_string(bson_iter_oid(iter), text); }

// A Decimal128 as text; text holds BSON_DECIMAL128_STRING (43) bytes.
static inline void cowboy_bson_decimal_text(const void *iter, char *text) {
    bson_decimal128_t value;
    bson_iter_decimal128(iter, &value);
    bson_decimal128_to_string(&value, text);
}

static inline const char *cowboy_bson_utf8_length(const void *iter, uint32_t *length) { return bson_iter_utf8(iter, length); }

static inline const uint8_t *cowboy_bson_binary(const void *iter, uint32_t *length) {
    bson_subtype_t subtype;
    const uint8_t *data = NULL;
    *length = 0;
    bson_iter_binary(iter, &subtype, length, &data);
    return data;
}

// {"files_id": <the value at iter>} as canonical Extended JSON, to read a GridFS file's chunks. Free with bson_free.
static inline char *cowboy_bson_files_filter(const void *iter) {
    bson_t filter = BSON_INITIALIZER;
    bson_append_iter(&filter, "files_id", -1, iter);
    char *json = bson_as_canonical_extended_json(&filter, NULL);
    bson_destroy(&filter);
    return json;
}

// find with a filter and options given as JSON.
static inline mongoc_cursor_t *cowboy_mongo_find(mongoc_collection_t *collection, const char *filter_json, const char *options_json) {
    bson_t *filter = bson_new_from_json((const uint8_t *)filter_json, -1, NULL);
    bson_t *options = bson_new_from_json((const uint8_t *)options_json, -1, NULL);
    mongoc_cursor_t *cursor = filter && options ? mongoc_collection_find_with_opts(collection, filter, options, NULL) : NULL;
    if (filter) bson_destroy(filter);
    if (options) bson_destroy(options);
    return cursor;
}

// listCollections with options (such as a filter) given as JSON.
static inline mongoc_cursor_t *cowboy_mongo_catalog(mongoc_client_t *client, const char *name, const char *options_json) {
    bson_t *options = bson_new_from_json((const uint8_t *)options_json, -1, NULL);
    if (!options) return NULL;
    mongoc_database_t *database = mongoc_client_get_database(client, name);
    mongoc_cursor_t *cursor = mongoc_database_find_collections_with_opts(database, options);
    mongoc_database_destroy(database);
    bson_destroy(options);
    return cursor;
}

// A change stream on one collection from now on, waiting up to a second for each batch.
static inline mongoc_change_stream_t *cowboy_mongo_watch(mongoc_collection_t *collection) {
    bson_t pipeline = BSON_INITIALIZER, options = BSON_INITIALIZER;
    BSON_APPEND_INT64(&options, "maxAwaitTimeMS", 1000);
    BSON_APPEND_INT32(&options, "batchSize", 100);
    mongoc_change_stream_t *stream = mongoc_collection_watch(collection, &pipeline, &options);
    bson_destroy(&pipeline);
    bson_destroy(&options);
    return stream;
}

static inline bool cowboy_change_next(mongoc_change_stream_t *stream, const void **document) {
    const bson_t *change = NULL;
    if (!mongoc_change_stream_next(stream, &change)) return false;
    *document = change;
    return true;
}

// The change stream's error as "code:message", or NULL when it has none. Free with bson_free.
static inline char *cowboy_change_error(mongoc_change_stream_t *stream) {
    bson_error_t error;
    const bson_t *reply = NULL;
    if (!mongoc_change_stream_error_document(stream, &error, &reply)) return NULL;
    return bson_strdup_printf("%u:%s", error.code, error.message);
}
