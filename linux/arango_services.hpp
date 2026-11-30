#pragma once

#include "figures.hpp"

#include <json-glib/json-glib.h>

// ArangoDB's extension points (README, ArangoDB services): the Foxx microservices mounted in the database, with their
// version, development mode and manifest, and the user-defined AQL functions with their code. The lists only read.
namespace ArangoServices {
struct Service { std::string mount, name, version; bool development = false, legacy = false; std::string description, author, license; };
struct Function { std::string name; bool deterministic = false; std::string code; };
struct Reading { std::vector<Service> services; std::string serviceNote; std::vector<Function> functions; std::string functionNote; };

inline std::string text(JsonObject* object, const char* name) {
    if (!object || !json_object_has_member(object, name)) return "";
    auto node = json_object_get_member(object, name);
    if (JSON_NODE_HOLDS_NULL(node)) return "";
    if (JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING) return json_node_get_string(node);
    std::unique_ptr<char, decltype(&g_free)> raw(json_to_string(node, false), g_free);
    return raw.get();
}

inline bool flag(JsonObject* object, const char* name) {
    return object && json_object_has_member(object, name) && JSON_NODE_HOLDS_VALUE(json_object_get_member(object, name)) &&
        json_node_get_value_type(json_object_get_member(object, name)) == G_TYPE_BOOLEAN && json_object_get_boolean_member(object, name);
}

inline Service readService(JsonObject* item, JsonObject* details) {
    JsonObject* manifest = details && json_object_has_member(details, "manifest") && JSON_NODE_HOLDS_OBJECT(json_object_get_member(details, "manifest"))
        ? json_object_get_object_member(details, "manifest") : nullptr;
    return {text(item, "mount"), text(item, "name"), text(item, "version"), flag(item, "development"), flag(item, "legacy"),
        text(manifest, "description"), text(manifest, "author"), text(manifest, "license")};
}

inline Function readFunction(JsonObject* item) { return {text(item, "name"), flag(item, "isDeterministic"), text(item, "code")}; }

inline InsightReport report(const Reading& reading) {
    std::vector<std::string> namespaces;
    for (const auto& f : reading.functions) {
        const auto at = f.name.rfind("::");
        const auto space = at == std::string::npos ? "" : f.name.substr(0, at);
        if (!space.empty() && std::ranges::find(namespaces, space) == namespaces.end()) namespaces.push_back(space);
    }
    std::ranges::sort(namespaces);
    std::string spaces;
    for (const auto& n : namespaces) spaces += (spaces.empty() ? "" : ", ") + n;
    const auto development = std::ranges::count_if(reading.services, [](const auto& s) { return s.development; });
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Foxx services", reading.serviceNote.empty() ? std::to_string(reading.services.size()) : ""},
        {"In development mode", development > 0 ? std::to_string(development) : ""},
        {"AQL functions", reading.functionNote.empty() ? std::to_string(reading.functions.size()) : ""},
        {"Function namespaces", spaces}});
    auto services = reading.services;
    std::ranges::sort(services, {}, &Service::mount);
    auto serviceTable = Figures::table({"Mount", "Service", "Version", "Mode", "Description", "Author", "Licence"});
    for (const auto& s : services)
        Figures::addRow(serviceTable, {s.mount, s.name, s.version, s.development ? "Development" : s.legacy ? "Legacy" : "Production", s.description, s.author, s.license});
    auto functions = reading.functions;
    std::ranges::sort(functions, {}, &Function::name);
    auto functionTable = Figures::table({"Function", "Deterministic", "Code"});
    for (const auto& f : functions) {
        std::string code;
        bool space = false;
        for (const char ch : f.code) {
            if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') { space = !code.empty(); continue; }
            if (space) { code += ' '; space = false; }
            code += ch;
        }
        if (g_utf8_strlen(code.c_str(), -1) > 300) code = code.substr(0, g_utf8_offset_to_pointer(code.c_str(), 300) - code.c_str()) + "…";
        Figures::addRow(functionTable, {f.name, f.deterministic ? "Yes" : "No", code});
    }
    result.caption = reading.services.empty() && reading.functions.empty() ? "This database has no Foxx services or user-defined AQL functions."
        : "Foxx services run JavaScript inside ArangoDB under their own URL; user-defined AQL functions extend AQL. Both are listed here and never changed.";
    result.sections.push_back({"Foxx services", !reading.serviceNote.empty() ? reading.serviceNote : reading.services.empty()
        ? "No Foxx services are mounted in this database (system services aside)." : "Services mounted in this database, from /_api/foxx.", std::move(serviceTable)});
    result.sections.push_back({"AQL functions", !reading.functionNote.empty() ? reading.functionNote : reading.functions.empty()
        ? "No user-defined AQL functions are registered." : "User-defined AQL functions, from /_api/aqlfunction.", std::move(functionTable)});
    return result;
}
}  // namespace ArangoServices
