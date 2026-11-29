#pragma once

#include "workspace_store.hpp"

#include <libsecret/secret.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

// One libsecret schema with a single string attribute that holds the owner's id.
class KeyringSecrets {
    const SecretSchema& schema;
    const char* attribute;
    const char* itemLabel;

    static void check(GError* error) {
        if (!error) return;
        std::unique_ptr<GError, decltype(&g_error_free)> owned(error, g_error_free);
        throw std::runtime_error("The desktop keyring could not access this password. " + std::string(owned->message));
    }

public:
    KeyringSecrets(const SecretSchema& schema, const char* attribute, const char* itemLabel)
        : schema(schema), attribute(attribute), itemLabel(itemLabel) {}

    std::optional<std::string> read(const std::string& id) const {
        GError* error = nullptr;
        std::unique_ptr<char, decltype(&secret_password_free)> value(
            secret_password_lookup_sync(&schema, nullptr, &error, attribute, id.c_str(), nullptr), secret_password_free);
        check(error);
        return value ? std::optional<std::string>(value.get()) : std::nullopt;
    }

    void write(const std::string& id, const std::string& password) const {
        GError* error = nullptr;
        bool stored = secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, itemLabel,
            password.c_str(), nullptr, &error, attribute, id.c_str(), nullptr);
        check(error);
        if (!stored) throw std::runtime_error("The desktop keyring did not save the password.");
    }

    void remove(const std::string& id) const {
        std::unique_ptr<GHashTable, decltype(&g_hash_table_unref)> attributes(
            secret_attributes_build(&schema, attribute, id.c_str(), nullptr), g_hash_table_unref);
        GError* error = nullptr;
        auto release = [](GList* list) { g_list_free_full(list, g_object_unref); };
        std::unique_ptr<GList, decltype(release)> items(secret_service_search_sync(nullptr, &schema, attributes.get(),
            static_cast<SecretSearchFlags>(SECRET_SEARCH_ALL | SECRET_SEARCH_UNLOCK), nullptr, &error), release);
        check(error);
        for (auto node = items.get(); node; node = node->next)
            if (secret_item_get_locked(SECRET_ITEM(node->data)))
                throw std::runtime_error("Unlock the desktop keyring to remove this password.");
        for (auto node = items.get(); node; node = node->next) {
            bool removed = secret_item_delete_sync(SECRET_ITEM(node->data), nullptr, &error);
            check(error);
            if (!removed) throw std::runtime_error("The desktop keyring did not remove the password.");
        }
    }
};

class ProfilePasswords {
    static inline const SecretSchema schema = {
        "com.dbcowboy.App.postgresql", SECRET_SCHEMA_NONE,
        {{"profile", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}
    };
    static KeyringSecrets secrets() { return {schema, "profile", "DB Cowboy PostgreSQL password"}; }

public:
    static std::optional<std::string> read(const std::string& id) { return secrets().read(id); }
    static void write(const std::string& id, const std::string& password) { secrets().write(id, password); }
    static void remove(const std::string& id) { secrets().remove(id); }

    static bool saveProfiles(const WorkspaceStore& store, const std::vector<SavedConnection>& profiles,
                             const std::vector<std::pair<std::string, std::string>>& additions,
                             const std::vector<std::string>& retired) {
        return store.saveProfiles(profiles, additions, retired, write, remove);
    }
};

// Saved MongoDB, Redis, MySQL/MariaDB, ArangoDB and CQL connections with the "system" password policy,
// keyed by the saved connection's id.
class EngineConnectionPasswords {
    static inline const SecretSchema schema = {
        "com.dbcowboy.App.engine-connection", SECRET_SCHEMA_NONE,
        {{"connection", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}
    };
    static KeyringSecrets secrets() { return {schema, "connection", "DB Cowboy saved connection password"}; }

public:
    static std::optional<std::string> read(const std::string& id) { return secrets().read(id); }
    static void write(const std::string& id, const std::string& password) { secrets().write(id, password); }
    static void remove(const std::string& id) { secrets().remove(id); }
};
