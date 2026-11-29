#pragma once

#include "workspace_store.hpp"

#include <libsecret/secret.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

class ProfilePasswords {
    static inline const SecretSchema schema = {
        "com.dbcowboy.App.postgresql", SECRET_SCHEMA_NONE,
        {{"profile", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}}
    };

    static void check(GError* error) {
        if (!error) return;
        std::unique_ptr<GError, decltype(&g_error_free)> owned(error, g_error_free);
        throw std::runtime_error("The desktop keyring could not access this password. " + std::string(owned->message));
    }

public:
    static std::optional<std::string> read(const std::string& id) {
        GError* error = nullptr;
        std::unique_ptr<char, decltype(&secret_password_free)> value(
            secret_password_lookup_sync(&schema, nullptr, &error, "profile", id.c_str(), nullptr), secret_password_free);
        check(error);
        return value ? std::optional<std::string>(value.get()) : std::nullopt;
    }

    static void write(const std::string& id, const std::string& password) {
        GError* error = nullptr;
        bool stored = secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, "DB Cowboy PostgreSQL password",
            password.c_str(), nullptr, &error, "profile", id.c_str(), nullptr);
        check(error);
        if (!stored) throw std::runtime_error("The desktop keyring did not save the password.");
    }

    static void remove(const std::string& id) {
        std::unique_ptr<GHashTable, decltype(&g_hash_table_unref)> attributes(
            secret_attributes_build(&schema, "profile", id.c_str(), nullptr), g_hash_table_unref);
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

    static bool saveProfiles(const WorkspaceStore& store, const std::vector<SavedConnection>& profiles,
                             const std::vector<std::pair<std::string, std::string>>& additions,
                             const std::vector<std::string>& retired) {
        return store.saveProfiles(profiles, additions, retired, write, remove);
    }
};
