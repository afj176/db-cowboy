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

// Test-harness commands for the document edit checks (not app code): runs one database command given as Extended JSON
// (delete, insert or update) through the writer and returns whether the server accepted it without write errors.
static inline bool harness_command(const char *uri, const char *database, const char *json) {
    mongoc_client_t *client = mongoc_client_new(uri);
    if (!client) return false;
    bson_t *command = bson_new_from_json((const uint8_t *)json, -1, NULL);
    bson_t reply;
    bson_error_t error;
    bool ok = command && mongoc_client_command_simple(client, database, command, NULL, &reply, &error);
    if (command) {
        bson_iter_t iter;
        if (ok && bson_iter_init_find(&iter, &reply, "writeErrors")) ok = false;
        bson_destroy(&reply);
        bson_destroy(command);
    }
    mongoc_client_destroy(client);
    return ok;
}
