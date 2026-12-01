#include <mongoc/mongoc.h>

// Test-harness writes for the change stream check (not app code): op 0 inserts doc, 1 updates selector with doc, 2 deletes selector.
static inline bool harness_write(const char *uri, const char *database, const char *collection, int op, const char *selector, const char *doc) {
    mongoc_client_t *client = mongoc_client_new(uri);
    if (!client) return false;
    mongoc_collection_t *handle = mongoc_client_get_collection(client, database, collection);
    bson_t *a = bson_new_from_json((const uint8_t *)selector, -1, NULL);
    bson_t *b = doc ? bson_new_from_json((const uint8_t *)doc, -1, NULL) : NULL;
    bson_error_t error;
    bool ok = op == 0 ? mongoc_collection_insert_one(handle, a, NULL, NULL, &error)
            : op == 1 ? mongoc_collection_update_one(handle, a, b, NULL, NULL, &error)
            : mongoc_collection_delete_one(handle, a, NULL, NULL, &error);
    if (a) bson_destroy(a);
    if (b) bson_destroy(b);
    mongoc_collection_destroy(handle);
    mongoc_client_destroy(client);
    return ok;
}
