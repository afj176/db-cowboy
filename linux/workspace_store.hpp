#pragma once

#include "ssh_tunnel.hpp"
#include "chart_definition.hpp"
#include "relation_bookmark.hpp"
#include "vector_investigation.hpp"

#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

enum class ProfilePasswordPolicy { ask, session, keyring };
inline constexpr const char* profilePasswordPolicies[] = {"Ask when connecting", "This app session", "Save in desktop keyring", nullptr};

struct SavedConnection {
    std::string id, name, address;
    bool production = false;
    bool rememberPassword = false;
    std::optional<SshSettings> ssh;
    bool favorite = false;
    std::string tag;
    gint64 lastConnected = 0;
    std::string passwordId, sshSecretId;
    bool startsReadOnly = true;
    bool keepPasswordForSession = false;

    ProfilePasswordPolicy passwordPolicy() const {
        if (rememberPassword) return ProfilePasswordPolicy::keyring;
        return keepPasswordForSession ? ProfilePasswordPolicy::session : ProfilePasswordPolicy::ask;
    }
    void setPasswordPolicy(ProfilePasswordPolicy policy) {
        rememberPassword = policy == ProfilePasswordPolicy::keyring;
        keepPasswordForSession = policy == ProfilePasswordPolicy::session;
    }

    const std::string& passwordKey() const { return passwordId.empty() ? id : passwordId; }
    std::string sshSecretKey() const { return (sshSecretId.empty() ? id : sshSecretId) + ":ssh"; }
    std::vector<std::string> credentialKeys() const {
        std::vector<std::string> keys;
        if (rememberPassword) keys.push_back(passwordKey());
        if (ssh && ssh->rememberSecret) keys.push_back(sshSecretKey());
        return keys;
    }
    bool usesRouteOf(const SavedConnection& previous) const {
        return previous.acceptsRoute(ssh);
    }
    bool acceptsRoute(const std::optional<SshSettings>& route) const {
        return ssh ? route && route->matchesAuthentication(*ssh) : !route;
    }
    bool allowsReviewedWrites(const std::optional<SshSettings>& route) const {
        return !startsReadOnly && acceptsRoute(route);
    }

    bool matchesSessionSettings(const SavedConnection& other) const {
        return id == other.id && address == other.address && ssh == other.ssh && startsReadOnly == other.startsReadOnly &&
            passwordPolicy() == other.passwordPolicy() && passwordKey() == other.passwordKey() && sshSecretKey() == other.sshSecretKey();
    }

    std::string displayName() const {
        return (favorite ? "★ " : "") + name + (production ? " · Production" : "");
    }
};

// A saved connection for one of the six non-PostgreSQL engines (README, Saved connections).
// The address never contains a password; secrets live in the keyring or in memory, keyed by id.
struct EngineConnection {
    std::string id, engine, name, address;
    ProfilePasswordPolicy passwordPolicy = ProfilePasswordPolicy::ask;
    bool favorite = false, production = false;
    gint64 lastConnected = 0;  // Microseconds since the Unix epoch; 0 when it never connected.

    bool operator==(const EngineConnection&) const = default;

    static constexpr std::array<const char*, 6> engines{"mongodb", "redis", "sqlite", "mysql", "arango", "cql"};
    static constexpr std::array<const char*, 3> policies{"ask", "session", "system"};
};

class SessionProfilePasswords {
    struct Entry {
        std::string address;
        std::optional<SshSettings> route;
        std::string credential;
    };
    std::map<std::string, Entry> entries;

public:
    std::string password(const SavedConnection* profile, const std::string& address, const std::optional<SshSettings>& route) const {
        if (!profile || profile->passwordPolicy() != ProfilePasswordPolicy::session || profile->address != address ||
            !profile->acceptsRoute(route)) return {};
        const auto cached = entries.find(profile->id);
        if (cached == entries.end() || cached->second.address != address) return {};
        const auto& stored = cached->second.route;
        const bool sameTransport = stored ? route && route->matchesAuthentication(*stored) : !route;
        return sameTransport ? cached->second.credential : std::string{};
    }

    void remember(const std::string& credential, const SavedConnection& profile, const std::string& address,
                  const std::optional<SshSettings>& route) {
        if (profile.passwordPolicy() != ProfilePasswordPolicy::session || profile.address != address ||
            !profile.acceptsRoute(route) || credential.empty()) {
            remove(profile.id);
            return;
        }
        entries.insert_or_assign(profile.id, Entry{address, route, credential});
    }

    void remove(const std::string& id) { entries.erase(id); }
};

struct SQLDraft {
    std::string title, sql;
    bool favorite = false;
    std::vector<ResultChart::Definition> charts;
};

struct QueryLibrary {
    std::vector<SQLDraft> snippets, closed;
};

struct SQLHistoryEntry {
    std::string sql;
    bool explained = false;
    gint64 timestamp = 0;
    int rows = -1;
    std::optional<gint64> elapsedMilliseconds;
};

struct StoredQueryHistory {
    std::string profileId;
    std::vector<SQLHistoryEntry> entries;
};

enum class WorkspaceOutput { query, table, activity, vectorLab };
inline constexpr std::array workspaceOutputKeys{"query", "table", "activity", "vector-lab"};

struct SQLWorkspace {
    std::vector<SQLDraft> drafts;
    int selected = 0;
    int nextTitle = 2;
    std::vector<SQLHistoryEntry> history;
    std::optional<RelationBookmark> lastRelation;
    std::optional<WorkspaceOutput> lastOutput;

    WorkspaceOutput preferredOutput() const {
        return lastOutput.value_or(lastRelation ? WorkspaceOutput::table : WorkspaceOutput::query);
    }
};

// the Trail Map design: System, Light and Dark. Saved choices of the retired palettes (blueprint, canyon-clay,
// midnight-transit) are not listed, so they read back as System.
enum class WorkspaceAppearance { system, light, dark };
inline constexpr std::array appearanceKeys{"system", "light", "dark"};

struct WindowPlacement {
    int width = 1150;
    int height = 760;
    bool maximized = false;

    bool operator==(const WindowPlacement&) const = default;
};

// A query run against one of the non-PostgreSQL engines. The text and parameters never include a password.
struct EngineQuery {
    std::string engine, identity, text, parameters;
    int64_t at = 0;  // microseconds since the epoch
    int64_t rows = 0, milliseconds = 0;
};

// A query saved by name for one engine. Saved queries are shared by that engine's connections.
struct EngineSavedQuery { std::string engine, name, text, parameters; int64_t at = 0; };

class WorkspaceStore {
    using KeyFile = std::unique_ptr<GKeyFile, decltype(&g_key_file_free)>;
    using String = std::unique_ptr<gchar, decltype(&g_free)>;
    std::string directory;

    static void fail(GError* error) {
        std::string message = error ? error->message : "Unable to read workspace data.";
        g_clear_error(&error);
        throw std::runtime_error(message);
    }

    KeyFile load(const std::string& key) const {
        KeyFile file(g_key_file_new(), g_key_file_free);
        GError* error = nullptr;
        if (g_key_file_load_from_file(file.get(), (directory + "/" + key + ".ini").c_str(),
                G_KEY_FILE_NONE, &error)) return file;
        if (g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_clear_error(&error);
            file.reset();
            return file;
        }
        fail(error);
        return file;
    }

    static std::string text(GKeyFile* file, const char* group, const char* key) {
        GError* error = nullptr;
        String value(g_key_file_get_string(file, group, key, &error), g_free);
        if (error) fail(error);
        return value.get();
    }

    static int integer(GKeyFile* file, const char* group, const char* key) {
        GError* error = nullptr;
        int value = g_key_file_get_integer(file, group, key, &error);
        if (error) fail(error);
        return value;
    }

    // Atomic, durable, owner-only write of one file in the settings directory.
    void writeSettingsFile(const std::string& name, const char* data, gsize size) const {
        if (g_mkdir_with_parents(directory.c_str(), 0700) != 0)
            throw std::runtime_error(g_strerror(errno));
        GError* error = nullptr;
        auto flags = static_cast<GFileSetContentsFlags>(G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE);
        if (!g_file_set_contents_full((directory + "/" + name).c_str(), data, size, flags, 0600, &error)) fail(error);
    }

    void save(GKeyFile* file, const std::string& key) const {
        gsize size = 0;
        String data(g_key_file_to_data(file, &size, nullptr), g_free);
        writeSettingsFile(key + ".ini", data.get(), size);
    }

    static std::string workspaceKey(const std::string& id) {
        if (id.empty()) return "workspace-scratch";
        if (!g_uuid_string_is_valid(id.c_str())) throw std::runtime_error("Invalid connection ID.");
        return "workspace-" + id;
    }

    static std::string investigationsKey(const std::string& id) {
        if (!g_uuid_string_is_valid(id.c_str())) throw std::runtime_error("Invalid connection ID.");
        return "vectors-" + id;
    }

    static std::optional<VectorBookmark> bookmark(GKeyFile* file, const char* group, const char* field) {
        if (!g_key_file_has_key(file, group, field, nullptr)) return {};
        GError* error = nullptr;
        gsize count = 0;
        const auto key = std::string(field) + "Columns";
        std::unique_ptr<char*, decltype(&g_strfreev)> names(g_key_file_get_string_list(file, group, key.c_str(), &count, &error), g_strfreev);
        if (error) fail(error);
        VectorBookmark result;
        for (gsize i = 0; i < count; ++i) result.columns.emplace_back(names.get()[i]);
        result.key = text(file, group, field);
        return result;
    }

    static VectorInvestigation investigation(GKeyFile* file, const char* group) {
        std::optional<VectorRankedSearch> ranked;
        if (auto seed = bookmark(file, group, "rankedSeed"))
            ranked = VectorRankedSearch{std::move(*seed), text(file, group, "rankedScope"),
                text(file, group, "rankedFilter"), integer(file, group, "rankedMetric")};
        return {text(file, group, "id"), text(file, group, "name"), text(file, group, "schema"), text(file, group, "table"),
            text(file, group, "column"), text(file, group, "scope"), text(file, group, "filter"), integer(file, group, "display"),
            integer(file, group, "metric"), bookmark(file, group, "focus"), bookmark(file, group, "pin"),
            g_key_file_get_boolean(file, group, "restoreNeighbors", nullptr) != 0, text(file, group, "label"), text(file, group, "colorBy"),
            std::move(ranked)};
    }

    static void writeInvestigation(GKeyFile* file, const char* group, const VectorInvestigation& view) {
        for (const auto& [field, value] : {std::pair{"id", &view.id}, {"name", &view.name}, {"schema", &view.schema},
            {"table", &view.table}, {"column", &view.column}, {"scope", &view.scope}, {"filter", &view.filter},
            {"label", &view.label}, {"colorBy", &view.colorBy}})
            g_key_file_set_string(file, group, field, value->c_str());
        g_key_file_set_integer(file, group, "display", view.display);
        g_key_file_set_integer(file, group, "metric", view.metric);
        g_key_file_set_boolean(file, group, "restoreNeighbors", view.restoreNeighbors);
        const auto writeBookmark = [&](const char* key, const std::optional<VectorBookmark>& selected) {
            if (!selected) return;
            std::vector<const char*> columns;
            for (const auto& name : selected->columns) columns.push_back(name.c_str());
            g_key_file_set_string(file, group, key, selected->key.c_str());
            g_key_file_set_string_list(file, group, (std::string(key) + "Columns").c_str(), columns.data(), columns.size());
        };
        writeBookmark("focus", view.focus);
        writeBookmark("pin", view.pin);
        if (view.rankedSearch) {
            writeBookmark("rankedSeed", view.rankedSearch->seed);
            g_key_file_set_string(file, group, "rankedScope", view.rankedSearch->scope.c_str());
            g_key_file_set_string(file, group, "rankedFilter", view.rankedSearch->filter.c_str());
            g_key_file_set_integer(file, group, "rankedMetric", view.rankedSearch->metric);
        }
    }

    static SQLDraft draft(GKeyFile* file, const std::string& group) {
        bool favorite = g_key_file_has_key(file, group.c_str(), "favorite", nullptr) &&
            integer(file, group.c_str(), "favorite") != 0;
        SQLDraft result{text(file, group.c_str(), "title"), text(file, group.c_str(), "sql"), favorite};
        if (!g_key_file_has_key(file, group.c_str(), "chartCount", nullptr)) return result;
        const auto count = integer(file, group.c_str(), "chartCount");
        if (count < 0) throw std::runtime_error("Invalid chart count.");
        for (int index = 0; index < count; ++index) {
            using namespace ResultChart;
            const auto key = group + ".chart." + std::to_string(index);
            auto bounded = [&](const char* field, int max) {
                const auto value = integer(file, key.c_str(), field);
                if (value < 0 || value > max) throw std::runtime_error("Invalid saved chart setting.");
                return value;
            };
            auto column = [&](const std::string& name) -> std::optional<ColumnRef> {
                auto columnGroup = key + "." + name;
                if (!g_key_file_has_group(file, columnGroup.c_str())) return {};
                const auto occurrence = integer(file, columnGroup.c_str(), "occurrence");
                if (occurrence < 0) throw std::runtime_error("Invalid chart column reference.");
                return ColumnRef{text(file, columnGroup.c_str(), "name"), static_cast<size_t>(occurrence)};
            };
            Definition chart;
            chart.id = text(file, key.c_str(), "id");
            if (!g_uuid_string_is_valid(chart.id.c_str())) throw std::runtime_error("Invalid chart ID.");
            chart.resultSet = bounded("resultSet", G_MAXINT);
            chart.kind = static_cast<Kind>(bounded("kind", static_cast<int>(Kind::number)));
            chart.aggregate = static_cast<Aggregate>(bounded("aggregate", static_cast<int>(Aggregate::raw)));
            chart.axis = static_cast<Axis>(bounded("axis", static_cast<int>(Axis::time)));
            chart.order = static_cast<Order>(bounded("order", static_cast<int>(Order::result)));
            chart.category = column("x");
            chart.split = column("split");
            const auto measures = bounded("measureCount", G_MAXINT);
            for (int i = 0; i < measures; ++i) {
                auto selected = column("measure." + std::to_string(i));
                if (!selected) throw std::runtime_error("Missing saved chart measure.");
                chart.measures.push_back(*selected);
            }
            chart.title = text(file, key.c_str(), "title");
            chart.unit = text(file, key.c_str(), "unit");
            chart.palette = static_cast<Palette>(bounded("palette", static_cast<int>(Palette::ocean)));
            chart.legend = bounded("legend", 1) != 0;
            result.charts.push_back(std::move(chart));
        }
        return result;
    }

    static void writeDraft(GKeyFile* file, const std::string& group, const SQLDraft& draft) {
        g_key_file_set_string(file, group.c_str(), "title", draft.title.c_str());
        g_key_file_set_string(file, group.c_str(), "sql", draft.sql.c_str());
        g_key_file_set_integer(file, group.c_str(), "favorite", draft.favorite);
        g_key_file_set_integer(file, group.c_str(), "chartCount", draft.charts.size());
        for (size_t index = 0; index < draft.charts.size(); ++index) {
            const auto key = group + ".chart." + std::to_string(index);
            const auto& chart = draft.charts[index];
            auto writeInt = [&](const char* name, auto value) {
                g_key_file_set_integer(file, key.c_str(), name, static_cast<int>(value));
            };
            auto writeColumn = [&](const std::string& name, const ResultChart::ColumnRef& column) {
                const auto columnGroup = key + "." + name;
                g_key_file_set_string(file, columnGroup.c_str(), "name", column.name.c_str());
                g_key_file_set_integer(file, columnGroup.c_str(), "occurrence", column.occurrence);
            };
            g_key_file_set_string(file, key.c_str(), "id", chart.id.c_str());
            g_key_file_set_string(file, key.c_str(), "title", chart.title.c_str());
            g_key_file_set_string(file, key.c_str(), "unit", chart.unit.c_str());
            writeInt("resultSet", chart.resultSet);
            writeInt("kind", chart.kind);
            writeInt("aggregate", chart.aggregate);
            writeInt("axis", chart.axis);
            writeInt("order", chart.order);
            writeInt("palette", chart.palette);
            writeInt("legend", chart.legend);
            if (chart.category) writeColumn("x", *chart.category);
            if (chart.split) writeColumn("split", *chart.split);
            writeInt("measureCount", chart.measures.size());
            for (size_t measure = 0; measure < chart.measures.size(); ++measure)
                writeColumn("measure." + std::to_string(measure), chart.measures[measure]);
        }
    }

public:
    explicit WorkspaceStore(std::string path = std::string(g_get_user_config_dir()) + "/db-cowboy")
        : directory(std::move(path)) {}

    WorkspaceAppearance appearance() const {
        auto file = load("appearance");
        if (!file) return WorkspaceAppearance::system;
        const auto name = text(file.get(), "Appearance", "mode");
        const auto match = std::ranges::find(appearanceKeys, name);
        return match == appearanceKeys.end() ? WorkspaceAppearance::system :
            static_cast<WorkspaceAppearance>(match - appearanceKeys.begin());
    }

    void saveAppearance(WorkspaceAppearance appearance) const {
        KeyFile file(g_key_file_new(), g_key_file_free);
        g_key_file_set_string(file.get(), "Appearance", "mode", appearanceKeys.at(static_cast<size_t>(appearance)));
        save(file.get(), "appearance");
    }

    WindowPlacement windowPlacement() const {
        auto file = load("window");
        if (!file) return {};
        const auto width = integer(file.get(), "Window", "width");
        const auto height = integer(file.get(), "Window", "height");
        if (width <= 0 || height <= 0) return {};
        GError* error = nullptr;
        const auto maximized = g_key_file_get_boolean(file.get(), "Window", "maximized", &error);
        if (error) fail(error);
        return {width, height, maximized != FALSE};
    }

    void saveWindowPlacement(const WindowPlacement& placement) const {
        if (placement.width <= 0 || placement.height <= 0) return;
        KeyFile file(g_key_file_new(), g_key_file_free);
        g_key_file_set_integer(file.get(), "Window", "width", placement.width);
        g_key_file_set_integer(file.get(), "Window", "height", placement.height);
        g_key_file_set_boolean(file.get(), "Window", "maximized", placement.maximized);
        save(file.get(), "window");
    }

    VectorInvestigations vectorInvestigations(const std::string& id) const {
        VectorInvestigations views;
        auto file = load(investigationsKey(id));
        if (!file) return views;
        int count = integer(file.get(), "Investigations", "count");
        if (count < 0) throw std::runtime_error("Invalid vector investigation count.");
        if (g_key_file_has_group(file.get(), "last")) views.last = investigation(file.get(), "last");
        for (int i = 0; i < count; ++i) views.saved.push_back(investigation(file.get(), std::to_string(i).c_str()));
        return views;
    }

    void saveVectorInvestigations(const std::string& id, const VectorInvestigations& views) const {
        KeyFile file(g_key_file_new(), g_key_file_free);
        g_key_file_set_integer(file.get(), "Investigations", "count", views.saved.size());
        if (views.last) writeInvestigation(file.get(), "last", *views.last);
        for (size_t i = 0; i < views.saved.size(); ++i) writeInvestigation(file.get(), std::to_string(i).c_str(), views.saved[i]);
        save(file.get(), investigationsKey(id));
    }

    std::vector<SavedConnection> profiles() const {
        std::vector<SavedConnection> result;
        auto file = load("connections");
        if (!file) return result;
        int count = integer(file.get(), "Connections", "count");
        if (count < 0) throw std::runtime_error("Invalid saved connection count.");
        for (int i = 0; i < count; ++i) {
            auto group = std::to_string(i);
            auto id = text(file.get(), group.c_str(), "id");
            if (!g_uuid_string_is_valid(id.c_str())) throw std::runtime_error("Invalid connection ID.");
            result.push_back({id, text(file.get(), group.c_str(), "name"),
                              text(file.get(), group.c_str(), "address"),
                              g_key_file_get_boolean(file.get(), group.c_str(), "production", nullptr) != 0,
                              g_key_file_get_boolean(file.get(), group.c_str(), "rememberPassword", nullptr) != 0});
            result.back().favorite = g_key_file_get_boolean(file.get(), group.c_str(), "favorite", nullptr) != 0;
            result.back().keepPasswordForSession = g_key_file_get_boolean(file.get(), group.c_str(), "keepPasswordForSession", nullptr) != 0;
            if (g_key_file_has_key(file.get(), group.c_str(), "tag", nullptr))
                result.back().tag = text(file.get(), group.c_str(), "tag");
            result.back().lastConnected = g_key_file_get_int64(file.get(), group.c_str(), "lastConnected", nullptr);
            if (g_key_file_has_key(file.get(), group.c_str(), "startsReadOnly", nullptr)) {
                GError* error = nullptr;
                result.back().startsReadOnly = g_key_file_get_boolean(file.get(), group.c_str(), "startsReadOnly", &error);
                if (error) fail(error);
            }
            if (g_key_file_has_key(file.get(), group.c_str(), "passwordId", nullptr)) {
                auto key = text(file.get(), group.c_str(), "passwordId");
                if (!g_uuid_string_is_valid(key.c_str())) throw std::runtime_error("Invalid connection credential ID.");
                result.back().passwordId = std::move(key);
            }
            if (g_key_file_has_key(file.get(), group.c_str(), "sshHost", nullptr)) {
                result.back().ssh = SshSettings{text(file.get(), group.c_str(), "sshHost"),
                    text(file.get(), group.c_str(), "sshUser"), text(file.get(), group.c_str(), "sshKeyFile"),
                    text(file.get(), group.c_str(), "sshHostKey"), integer(file.get(), group.c_str(), "sshPort"),
                    g_key_file_get_boolean(file.get(), group.c_str(), "rememberSshSecret", nullptr) != 0};
                if (g_key_file_has_key(file.get(), group.c_str(), "sshSecretId", nullptr)) {
                    auto key = text(file.get(), group.c_str(), "sshSecretId");
                    if (!g_uuid_string_is_valid(key.c_str())) throw std::runtime_error("Invalid SSH credential ID.");
                    result.back().sshSecretId = std::move(key);
                }
            }
        }
        return result;
    }

    void saveProfiles(const std::vector<SavedConnection>& profiles) const {
        KeyFile file(g_key_file_new(), g_key_file_free);
        g_key_file_set_integer(file.get(), "Connections", "count", profiles.size());
        for (size_t i = 0; i < profiles.size(); ++i) {
            auto group = std::to_string(i);
            const auto& profile = profiles[i];
            g_key_file_set_string(file.get(), group.c_str(), "id", profile.id.c_str());
            g_key_file_set_string(file.get(), group.c_str(), "name", profile.name.c_str());
            g_key_file_set_string(file.get(), group.c_str(), "address", profile.address.c_str());
            g_key_file_set_boolean(file.get(), group.c_str(), "production", profile.production);
            g_key_file_set_boolean(file.get(), group.c_str(), "rememberPassword", profile.rememberPassword);
            g_key_file_set_boolean(file.get(), group.c_str(), "keepPasswordForSession", profile.keepPasswordForSession);
            g_key_file_set_boolean(file.get(), group.c_str(), "startsReadOnly", profile.startsReadOnly);
            g_key_file_set_boolean(file.get(), group.c_str(), "favorite", profile.favorite);
            g_key_file_set_string(file.get(), group.c_str(), "tag", profile.tag.c_str());
            g_key_file_set_int64(file.get(), group.c_str(), "lastConnected", profile.lastConnected);
            if (!profile.passwordId.empty())
                g_key_file_set_string(file.get(), group.c_str(), "passwordId", profile.passwordId.c_str());
            if (profile.ssh) {
                if (!profile.sshSecretId.empty())
                    g_key_file_set_string(file.get(), group.c_str(), "sshSecretId", profile.sshSecretId.c_str());
                g_key_file_set_string(file.get(), group.c_str(), "sshHost", profile.ssh->host.c_str());
                g_key_file_set_string(file.get(), group.c_str(), "sshUser", profile.ssh->user.c_str());
                g_key_file_set_string(file.get(), group.c_str(), "sshKeyFile", profile.ssh->keyFile.c_str());
                g_key_file_set_string(file.get(), group.c_str(), "sshHostKey", profile.ssh->hostKey.c_str());
                g_key_file_set_integer(file.get(), group.c_str(), "sshPort", profile.ssh->port);
                g_key_file_set_boolean(file.get(), group.c_str(), "rememberSshSecret", profile.ssh->rememberSecret);
            }
        }
        save(file.get(), "connections");
    }

    // Stage fresh credentials before publishing their IDs, then retire unreferenced credentials.
    bool saveProfiles(const std::vector<SavedConnection>& profiles,
                      const std::vector<std::pair<std::string, std::string>>& additions,
                      const std::vector<std::string>& retired, auto writeCredential, auto removeCredential) const {
        size_t attempted = 0;
        try {
            for (const auto& [key, secret] : additions) {
                ++attempted;
                writeCredential(key, secret);
            }
            saveProfiles(profiles);
        } catch (...) {
            for (size_t i = 0; i < attempted; ++i) {
                try { removeCredential(additions[i].first); } catch (...) {}
            }
            throw;
        }
        bool removed = true;
        for (const auto& key : retired) {
            const auto referenced = std::ranges::any_of(profiles, [&](const auto& profile) {
                return (profile.rememberPassword && key == profile.passwordKey()) ||
                    (profile.ssh && profile.ssh->rememberSecret && key == profile.sshSecretKey());
            });
            if (!referenced) {
                try { removeCredential(key); } catch (...) { removed = false; }
            }
        }
        return removed;
    }

    std::optional<SQLWorkspace> workspace(const std::string& id) const {
        auto file = load(workspaceKey(id));
        if (!file) return std::nullopt;
        SQLWorkspace workspace;
        workspace.selected = integer(file.get(), "Workspace", "selected");
        workspace.nextTitle = integer(file.get(), "Workspace", "nextTitle");
        int count = integer(file.get(), "Workspace", "count");
        if (count < 0) throw std::runtime_error("Invalid SQL draft count.");
        for (int i = 0; i < count; ++i) {
            workspace.drafts.push_back(draft(file.get(), std::to_string(i)));
        }
        if (g_key_file_has_key(file.get(), "Workspace", "historyCount", nullptr)) {
            int historyCount = integer(file.get(), "Workspace", "historyCount");
            if (historyCount < 0 || historyCount > 100) throw std::runtime_error("Invalid query history count.");
            for (int i = 0; i < historyCount; ++i) {
                auto group = "history-" + std::to_string(i);
                workspace.history.push_back({text(file.get(), group.c_str(), "sql"),
                    integer(file.get(), group.c_str(), "explained") != 0,
                    g_key_file_get_int64(file.get(), group.c_str(), "timestamp", nullptr),
                    g_key_file_has_key(file.get(), group.c_str(), "rows", nullptr) ?
                        integer(file.get(), group.c_str(), "rows") : -1,
                    g_key_file_has_key(file.get(), group.c_str(), "elapsedMilliseconds", nullptr) ?
                        std::optional{g_key_file_get_int64(file.get(), group.c_str(), "elapsedMilliseconds", nullptr)} : std::nullopt});
            }
        }
        if (!id.empty() && g_key_file_has_group(file.get(), "LastRelation")) {
            auto section = integer(file.get(), "LastRelation", "section");
            if (section < 0 || section > static_cast<int>(RelationSection::overview))
                throw std::runtime_error("Invalid saved table view.");
            workspace.lastRelation = RelationBookmark{text(file.get(), "LastRelation", "schema"),
                text(file.get(), "LastRelation", "name"), static_cast<RelationSection>(section)};
        }
        if (!id.empty() && g_key_file_has_key(file.get(), "Workspace", "lastOutput", nullptr)) {
            const auto output = text(file.get(), "Workspace", "lastOutput");
            const auto match = std::ranges::find(workspaceOutputKeys, output);
            if (match != workspaceOutputKeys.end())
                workspace.lastOutput = static_cast<WorkspaceOutput>(match - workspaceOutputKeys.begin());
        }
        return workspace;
    }

    void saveWorkspace(const std::string& id, const SQLWorkspace& workspace) const {
        KeyFile file(g_key_file_new(), g_key_file_free);
        g_key_file_set_integer(file.get(), "Workspace", "selected", workspace.selected);
        g_key_file_set_integer(file.get(), "Workspace", "nextTitle", workspace.nextTitle);
        g_key_file_set_integer(file.get(), "Workspace", "count", workspace.drafts.size());
        for (size_t i = 0; i < workspace.drafts.size(); ++i) {
            writeDraft(file.get(), std::to_string(i), workspace.drafts[i]);
        }
        g_key_file_set_integer(file.get(), "Workspace", "historyCount", workspace.history.size());
        for (size_t i = 0; i < workspace.history.size(); ++i) {
            auto group = "history-" + std::to_string(i);
            g_key_file_set_string(file.get(), group.c_str(), "sql", workspace.history[i].sql.c_str());
            g_key_file_set_integer(file.get(), group.c_str(), "explained", workspace.history[i].explained);
            if (workspace.history[i].timestamp)
                g_key_file_set_int64(file.get(), group.c_str(), "timestamp", workspace.history[i].timestamp);
            if (workspace.history[i].rows >= 0)
                g_key_file_set_integer(file.get(), group.c_str(), "rows", workspace.history[i].rows);
            if (workspace.history[i].elapsedMilliseconds)
                g_key_file_set_int64(file.get(), group.c_str(), "elapsedMilliseconds", *workspace.history[i].elapsedMilliseconds);
        }
        if (!id.empty() && workspace.lastRelation) {
            const auto& table = *workspace.lastRelation;
            g_key_file_set_string(file.get(), "LastRelation", "schema", table.schema.c_str());
            g_key_file_set_string(file.get(), "LastRelation", "name", table.name.c_str());
            g_key_file_set_integer(file.get(), "LastRelation", "section", static_cast<int>(table.section));
        }
        if (!id.empty() && workspace.lastOutput)
            g_key_file_set_string(file.get(), "Workspace", "lastOutput", workspaceOutputKeys.at(static_cast<size_t>(*workspace.lastOutput)));
        save(file.get(), workspaceKey(id));
    }

    std::vector<StoredQueryHistory> otherQueryHistories(const std::string& active) const {
        GError* error = nullptr;
        std::unique_ptr<GDir, decltype(&g_dir_close)> files(g_dir_open(directory.c_str(), 0, &error), g_dir_close);
        if (!files) {
            if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) fail(error);
            g_clear_error(&error);
            return {};
        }
        constexpr std::string_view prefix = "workspace-", suffix = ".ini";
        std::vector<StoredQueryHistory> result;
        while (const auto filename = g_dir_read_name(files.get())) {
            const std::string_view name(filename);
            if (!name.starts_with(prefix) || !name.ends_with(suffix)) continue;
            auto id = std::string(name.substr(prefix.size(), name.size() - prefix.size() - suffix.size()));
            if (id == "scratch") id.clear();
            else if (!g_uuid_string_is_valid(id.c_str())) continue;
            if (id == active) continue;
            if (auto saved = workspace(id); saved && !saved->history.empty())
                result.push_back({std::move(id), std::move(saved->history)});
        }
        return result;
    }

    void clearStoredQueryHistory(const std::string& id) const {
        if (auto saved = workspace(id); saved && !saved->history.empty()) {
            saved->history.clear();
            saveWorkspace(id, *saved);
        }
    }

    QueryLibrary queryLibrary() const {
        QueryLibrary library;
        auto file = load("query-library");
        if (!file) return library;
        auto read = [&](const char* key, std::vector<SQLDraft>& entries) {
            auto count = integer(file.get(), "Library", key);
            if (count < 0) throw std::runtime_error("Invalid query library count.");
            for (int i = 0; i < count; ++i)
                entries.push_back(draft(file.get(), std::string(key) + "-" + std::to_string(i)));
        };
        read("snippets", library.snippets);
        read("closed", library.closed);
        return library;
    }

    static constexpr const char* engineConnectionsFile = "engine-connections.json";

    static std::string engineConnectionsJson(const std::vector<EngineConnection>& connections) {
        std::unique_ptr<JsonBuilder, decltype(&g_object_unref)> builder(json_builder_new(), g_object_unref);
        auto b = builder.get();
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "version");
        json_builder_add_int_value(b, 1);
        json_builder_set_member_name(b, "connections");
        json_builder_begin_array(b);
        for (const auto& item : connections) {
            json_builder_begin_object(b);
            auto string = [b](const char* name, const std::string& value) {
                json_builder_set_member_name(b, name);
                json_builder_add_string_value(b, value.c_str());
            };
            auto boolean = [b](const char* name, bool value) {
                json_builder_set_member_name(b, name);
                json_builder_add_boolean_value(b, value);
            };
            string("id", item.id);
            string("engine", item.engine);
            string("name", item.name);
            string("address", item.address);
            string("passwordPolicy", EngineConnection::policies.at(static_cast<size_t>(item.passwordPolicy)));
            boolean("favorite", item.favorite);
            boolean("production", item.production);
            json_builder_set_member_name(b, "lastConnected");
            std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> time(item.lastConnected > 0 ?
                g_date_time_new_from_unix_utc(item.lastConnected / G_USEC_PER_SEC) : nullptr, g_date_time_unref);
            String text(time ? g_date_time_format_iso8601(time.get()) : nullptr, g_free);
            if (text) json_builder_add_string_value(b, text.get());
            else json_builder_add_null_value(b);
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        json_builder_end_object(b);
        std::unique_ptr<JsonGenerator, decltype(&g_object_unref)> generator(json_generator_new(), g_object_unref);
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_builder_get_root(b), json_node_unref);
        json_generator_set_root(generator.get(), root.get());
        json_generator_set_pretty(generator.get(), true);
        String text(json_generator_to_data(generator.get(), nullptr), g_free);
        return std::string(text.get()) + "\n";
    }

    static std::vector<EngineConnection> parseEngineConnections(const std::string& text) {
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        GError* error = nullptr;
        if (!json_parser_load_from_data(parser.get(), text.data(), static_cast<gssize>(text.size()), &error)) fail(error);
        auto root = json_parser_get_root(parser.get());
        auto object = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : nullptr;
        auto listNode = object ? json_object_get_member(object, "connections") : nullptr;
        if (!listNode || !JSON_NODE_HOLDS_ARRAY(listNode)) throw std::runtime_error("Invalid saved engine connections file.");
        auto list = json_node_get_array(listNode);
        std::vector<EngineConnection> result;
        for (guint i = 0; i < json_array_get_length(list); ++i) {
            auto node = json_array_get_element(list, i);
            if (!JSON_NODE_HOLDS_OBJECT(node)) throw std::runtime_error("Invalid saved engine connection.");
            auto item = json_node_get_object(node);
            auto string = [item](const char* name) -> std::string {
                auto member = json_object_get_member(item, name);
                if (!member || json_node_get_value_type(member) != G_TYPE_STRING)
                    throw std::runtime_error(std::string("A saved engine connection is missing ") + name + ".");
                return json_node_get_string(member);
            };
            auto boolean = [item](const char* name) {
                auto member = json_object_get_member(item, name);
                return member && json_node_get_value_type(member) == G_TYPE_BOOLEAN && json_node_get_boolean(member);
            };
            EngineConnection connection;
            connection.id = string("id");
            if (!g_uuid_string_is_valid(connection.id.c_str())) throw std::runtime_error("Invalid engine connection ID.");
            connection.engine = string("engine");
            if (std::ranges::find(EngineConnection::engines, connection.engine) == EngineConnection::engines.end())
                throw std::runtime_error("Unknown engine in saved connections: " + connection.engine);
            connection.name = string("name");
            connection.address = string("address");
            const auto policy = std::ranges::find(EngineConnection::policies, string("passwordPolicy"));
            if (policy == EngineConnection::policies.end()) throw std::runtime_error("Invalid saved password policy.");
            connection.passwordPolicy = static_cast<ProfilePasswordPolicy>(policy - EngineConnection::policies.begin());
            connection.favorite = boolean("favorite");
            connection.production = boolean("production");
            if (auto last = json_object_get_member(item, "lastConnected"); last && json_node_get_value_type(last) == G_TYPE_STRING) {
                std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> time(
                    g_date_time_new_from_iso8601(json_node_get_string(last), nullptr), g_date_time_unref);
                if (time) connection.lastConnected = g_date_time_to_unix(time.get()) * G_USEC_PER_SEC;
            }
            result.push_back(std::move(connection));
        }
        return result;
    }

    std::vector<EngineConnection> engineConnections() const {
        gchar* contents = nullptr;
        gsize size = 0;
        GError* error = nullptr;
        if (!g_file_get_contents((directory + "/" + engineConnectionsFile).c_str(), &contents, &size, &error)) {
            if (g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
                g_clear_error(&error);
                return {};
            }
            fail(error);
        }
        String owned(contents, g_free);
        return parseEngineConnections(std::string(contents, size));
    }

    void saveEngineConnections(const std::vector<EngineConnection>& connections) const {
        const auto text = engineConnectionsJson(connections);
        writeSettingsFile(engineConnectionsFile, text.data(), text.size());
    }

    // A settings file's text, or nothing when there is none yet. A file that can't be read throws, so it is never replaced.
    std::optional<std::string> settingsText(const std::string& name) const {
        gchar* contents = nullptr;
        gsize size = 0;
        GError* error = nullptr;
        if (!g_file_get_contents((directory + "/" + name).c_str(), &contents, &size, &error)) {
            if (g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
                g_clear_error(&error);
                return std::nullopt;
            }
            fail(error);
        }
        String owned(contents, g_free);
        return std::string(contents, size);
    }

    void saveSettingsText(const std::string& name, const std::string& text) const { writeSettingsFile(name, text.data(), text.size()); }

    static constexpr const char* engineSavedQueriesFile = "engine-saved-queries.json";

    std::vector<EngineSavedQuery> engineSavedQueries() const {
        gchar* contents = nullptr;
        gsize size = 0;
        GError* error = nullptr;
        if (!g_file_get_contents((directory + "/" + engineSavedQueriesFile).c_str(), &contents, &size, &error)) {
            if (g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
                g_clear_error(&error);
                return {};
            }
            fail(error);
        }
        String owned(contents, g_free);
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), contents, static_cast<gssize>(size), &error)) fail(error);
        auto root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_ARRAY(root)) throw std::runtime_error("Invalid saved engine queries file.");
        std::vector<EngineSavedQuery> result;
        auto list = json_node_get_array(root);
        for (guint i = 0; i < json_array_get_length(list); ++i) {
            auto node = json_array_get_element(list, i);
            if (!JSON_NODE_HOLDS_OBJECT(node)) throw std::runtime_error("Invalid saved engine query.");
            auto item = json_node_get_object(node);
            auto text = [item](const char* name) -> std::string {
                auto member = json_object_get_member(item, name);
                if (!member || json_node_get_value_type(member) != G_TYPE_STRING) throw std::runtime_error("Invalid saved engine query.");
                return json_node_get_string(member);
            };
            auto at = json_object_get_member(item, "at");
            result.push_back({text("engine"), text("name"), text("text"), text("parameters"),
                at && json_node_get_value_type(at) == G_TYPE_INT64 ? json_node_get_int(at) : 0});
        }
        return result;
    }

    void writeEngineSavedQueries(const std::vector<EngineSavedQuery>& list) const {
        std::unique_ptr<JsonBuilder, decltype(&g_object_unref)> builder(json_builder_new(), g_object_unref);
        auto b = builder.get();
        json_builder_begin_array(b);
        for (const auto& item : list) {
            json_builder_begin_object(b);
            for (const auto& [name, value] : {std::pair{"engine", &item.engine}, std::pair{"name", &item.name},
                                              std::pair{"text", &item.text}, std::pair{"parameters", &item.parameters}}) {
                json_builder_set_member_name(b, name);
                json_builder_add_string_value(b, value->c_str());
            }
            json_builder_set_member_name(b, "at");
            json_builder_add_int_value(b, item.at);
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        std::unique_ptr<JsonGenerator, decltype(&g_object_unref)> generator(json_generator_new(), g_object_unref);
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_builder_get_root(b), json_node_unref);
        json_generator_set_root(generator.get(), root.get());
        json_generator_set_pretty(generator.get(), true);
        String text(json_generator_to_data(generator.get(), nullptr), g_free);
        const std::string data = std::string(text.get()) + "\n";
        writeSettingsFile(engineSavedQueriesFile, data.data(), data.size());
    }

    // Saves a query under a name, replacing one of the same name (ignoring case) for that engine.
    void saveEngineQuery(const EngineSavedQuery& query) const {
        auto list = engineSavedQueries();
        std::erase_if(list, [&](const EngineSavedQuery& item) {
            return item.engine == query.engine && g_ascii_strcasecmp(item.name.c_str(), query.name.c_str()) == 0;
        });
        list.push_back(query);
        writeEngineSavedQueries(list);
    }

    void deleteEngineQuery(const std::string& engine, const std::string& name) const {
        auto list = engineSavedQueries();
        std::erase_if(list, [&](const EngineSavedQuery& item) { return item.engine == engine && item.name == name; });
        writeEngineSavedQueries(list);
    }

    static constexpr const char* engineHistoryFile = "engine-history.json";

    // Recent engine queries, newest first. A file that can't be read throws, so it is never replaced.
    std::vector<EngineQuery> engineHistory() const {
        gchar* contents = nullptr;
        gsize size = 0;
        GError* error = nullptr;
        if (!g_file_get_contents((directory + "/" + engineHistoryFile).c_str(), &contents, &size, &error)) {
            if (g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
                g_clear_error(&error);
                return {};
            }
            fail(error);
        }
        String owned(contents, g_free);
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), contents, static_cast<gssize>(size), &error)) fail(error);
        auto root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_ARRAY(root)) throw std::runtime_error("Invalid engine query history file.");
        std::vector<EngineQuery> result;
        auto list = json_node_get_array(root);
        for (guint i = 0; i < json_array_get_length(list); ++i) {
            auto node = json_array_get_element(list, i);
            if (!JSON_NODE_HOLDS_OBJECT(node)) throw std::runtime_error("Invalid engine query history entry.");
            auto item = json_node_get_object(node);
            auto text = [item](const char* name) -> std::string {
                auto member = json_object_get_member(item, name);
                if (!member || json_node_get_value_type(member) != G_TYPE_STRING) throw std::runtime_error("Invalid engine query history entry.");
                return json_node_get_string(member);
            };
            auto number = [item](const char* name) -> int64_t {
                auto member = json_object_get_member(item, name);
                return member && json_node_get_value_type(member) == G_TYPE_INT64 ? json_node_get_int(member) : 0;
            };
            result.push_back({text("engine"), text("identity"), text("text"), text("parameters"), number("at"), number("rows"), number("milliseconds")});
        }
        return result;
    }

    // Adds a query and keeps the 50 newest per engine and connection. Running the same text again moves it to the top.
    std::vector<EngineQuery> addEngineQuery(const EngineQuery& query) const {
        auto list = engineHistory();
        std::erase_if(list, [&](const EngineQuery& item) {
            return item.engine == query.engine && item.identity == query.identity && item.text == query.text && item.parameters == query.parameters;
        });
        list.insert(list.begin(), query);
        std::map<std::string, int> counts;
        std::erase_if(list, [&](const EngineQuery& item) { return ++counts[item.engine + '\x01' + item.identity] > 50; });
        if (list.size() > 500) list.resize(500);
        std::unique_ptr<JsonBuilder, decltype(&g_object_unref)> builder(json_builder_new(), g_object_unref);
        auto b = builder.get();
        json_builder_begin_array(b);
        for (const auto& item : list) {
            json_builder_begin_object(b);
            for (const auto& [name, value] : {std::pair{"engine", &item.engine}, std::pair{"identity", &item.identity},
                                              std::pair{"text", &item.text}, std::pair{"parameters", &item.parameters}}) {
                json_builder_set_member_name(b, name);
                json_builder_add_string_value(b, value->c_str());
            }
            for (const auto& [name, value] : {std::pair{"at", item.at}, std::pair{"rows", item.rows}, std::pair{"milliseconds", item.milliseconds}}) {
                json_builder_set_member_name(b, name);
                json_builder_add_int_value(b, value);
            }
            json_builder_end_object(b);
        }
        json_builder_end_array(b);
        std::unique_ptr<JsonGenerator, decltype(&g_object_unref)> generator(json_generator_new(), g_object_unref);
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_builder_get_root(b), json_node_unref);
        json_generator_set_root(generator.get(), root.get());
        json_generator_set_pretty(generator.get(), true);
        String text(json_generator_to_data(generator.get(), nullptr), g_free);
        const std::string data = std::string(text.get()) + "\n";
        writeSettingsFile(engineHistoryFile, data.data(), data.size());
        return list;
    }

    void saveQueryLibrary(const QueryLibrary& library) const {
        KeyFile file(g_key_file_new(), g_key_file_free);
        auto write = [&](const char* key, const std::vector<SQLDraft>& entries) {
            g_key_file_set_integer(file.get(), "Library", key, entries.size());
            for (size_t i = 0; i < entries.size(); ++i)
                writeDraft(file.get(), std::string(key) + "-" + std::to_string(i), entries[i]);
        };
        write("snippets", library.snippets);
        write("closed", library.closed);
        save(file.get(), "query-library");
    }
};
