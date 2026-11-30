#pragma once

#include "figures.hpp"

#include <optional>

// MySQL and MariaDB plugins and components, their equivalent of PostgreSQL extensions (README, MySQL plugins): every
// plugin with its type, status and licence from information_schema; on MariaDB also the plugins that are available but
// not installed (ALL_PLUGINS); storage engines; and MySQL components when the account may read them.
namespace MySqlPlugins {
struct Plugin { std::string name, version, status, type, library, author, description, license, load, maturity; };

struct Reading {
    bool mariaDb = false, listsAvailable = false;
    std::string version;
    std::vector<Plugin> plugins;
    std::optional<Result> engines, components;
    std::string engineNote, componentNote;
};

// MariaDB's ALL_PLUGINS adds the plugins a server could load; MySQL has only the installed ones.
inline std::string pluginQuery(bool allPlugins) {
    return std::string("SELECT PLUGIN_NAME, COALESCE(PLUGIN_VERSION, ''), COALESCE(PLUGIN_STATUS, ''), COALESCE(PLUGIN_TYPE, ''), COALESCE(PLUGIN_LIBRARY, ''),\n"
        "       COALESCE(PLUGIN_AUTHOR, ''), COALESCE(PLUGIN_DESCRIPTION, ''), COALESCE(PLUGIN_LICENSE, ''), COALESCE(LOAD_OPTION, ''),\n       ") +
        (allPlugins ? "COALESCE(PLUGIN_MATURITY, '')" : "''") + "\nFROM information_schema." + (allPlugins ? "ALL_PLUGINS" : "PLUGINS") +
        "\nORDER BY PLUGIN_TYPE, PLUGIN_NAME";
}

inline constexpr const char* engineQuery = R"SQL(
    SELECT ENGINE AS `Engine`, SUPPORT AS `Support`, COALESCE(TRANSACTIONS, '') AS `Transactions`, COALESCE(COMMENT, '') AS `Description`
    FROM information_schema.ENGINES ORDER BY SUPPORT = 'DEFAULT' DESC, SUPPORT = 'YES' DESC, ENGINE
)SQL";

inline constexpr const char* componentQuery = "SELECT component_id AS `Id`, component_urn AS `Component` FROM mysql.component ORDER BY component_id";

inline bool installed(const Plugin& plugin) { return g_ascii_strcasecmp(plugin.status.c_str(), "NOT INSTALLED") != 0; }

inline InsightReport report(const Reading& reading) {
    std::vector<const Plugin*> present, available;
    for (const auto& plugin : reading.plugins) (installed(plugin) ? present : available).push_back(&plugin);
    const auto active = std::ranges::count_if(present, [](const Plugin* p) { return p->status == "ACTIVE"; });
    std::string defaultEngine, authentication;
    if (reading.engines)
        for (const auto& row : reading.engines->rows) if (row[1] == "DEFAULT") { defaultEngine = row[0]; break; }
    for (const auto* p : present)
        if (p->type == "AUTHENTICATION" && p->status == "ACTIVE") authentication += (authentication.empty() ? "" : ", ") + p->name;
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Server", reading.version},
        {"Installed plugins", std::to_string(present.size()) + " (" + std::to_string(active) + " active)"},
        {"Available to install", reading.listsAvailable ? std::to_string(available.size()) : ""},
        {"Default storage engine", defaultEngine}, {"Authentication", authentication},
        {"Components", reading.components ? std::to_string(reading.components->rows.size()) : ""}});
    std::vector<std::string> types;
    for (const auto& p : reading.plugins) if (!p.type.empty() && std::ranges::find(types, p.type) == types.end()) types.push_back(p.type);
    std::ranges::sort(types);
    long most = 1;
    for (const auto& type : types) most = std::max<long>(most, std::ranges::count(reading.plugins, type, &Plugin::type));
    std::vector<Figures::BarRow> rows;
    for (const auto& type : types) {
        const auto on = std::ranges::count_if(present, [&](const Plugin* p) { return p->type == type && p->status == "ACTIVE"; });
        const auto off = std::ranges::count_if(present, [&](const Plugin* p) { return p->type == type && p->status != "ACTIVE"; });
        const auto more = std::ranges::count_if(available, [&](const Plugin* p) { return p->type == type; });
        auto label = type;
        for (auto& ch : label) ch = static_cast<char>(g_ascii_tolower(ch));
        rows.push_back({label, {{static_cast<double>(on) / most, Figures::series(0), type + ": " + std::to_string(on) + " active"},
            {static_cast<double>(off) / most, "muted", type + ": " + std::to_string(off) + " installed but not active"},
            {static_cast<double>(more) / most, "soft", type + ": " + std::to_string(more) + " available to install"}},
            std::to_string(on) + " active" + (more > 0 ? " · " + std::to_string(more) + " more" : "")});
    }
    if (!rows.empty()) result.figure = Figures::bars(rows, 860, 200, 150);
    result.caption = types.empty() ? "The server listed no plugins."
        : std::string("Plugins by type: green are active, grey are installed but not active") + (reading.listsAvailable ? ", light green are available to install." : ".") +
            (reading.listsAvailable && !available.empty()
                ? " Installing one uses INSTALL SONAME and needs INSERT on mysql.plugin; DB Cowboy is read-only, so run it from a client that writes." : "");
    auto installedTable = Figures::table({"Plugin", "Type", "Status", "Version", "Library", "Licence", "Load", "Description"});
    for (const auto* p : present)
        Figures::addRow(installedTable, {p->name, p->type, p->status, p->version, p->library.empty() ? "Built in" : p->library, p->license, p->load, p->description});
    result.sections.push_back({"Installed", "Every plugin the server has loaded or registered, by type.", std::move(installedTable)});
    if (reading.listsAvailable) {
        auto availableTable = Figures::table({"Plugin", "Type", "Library", "Maturity", "Version", "Description"});
        for (const auto* p : available) Figures::addRow(availableTable, {p->name, p->type, p->library, p->maturity, p->version, p->description});
        result.sections.push_back({"Available", available.empty() ? "Every plugin this server ships is already installed."
            : "Plugins in the server's plugin directory that aren't installed (MariaDB lists them in ALL_PLUGINS).", std::move(availableTable)});
    }
    result.sections.push_back({"Storage engines", reading.engineNote.empty() ? "Table storage engines and whether this server supports them." : reading.engineNote,
        reading.engines.value_or(Figures::table({"Engine", "Support", "Transactions", "Description"}))});
    if (!reading.mariaDb)
        result.sections.push_back({"Components", reading.componentNote.empty() ? "Components installed with INSTALL COMPONENT, from mysql.component." : reading.componentNote,
            reading.components.value_or(Figures::table({"Id", "Component"}))});
    return result;
}
}  // namespace MySqlPlugins
