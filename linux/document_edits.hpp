#pragma once

// Reviewed document edits for the document engines (README, MongoDB and ArangoDB): the engine-neutral part. A
// workspace's engine says whether a collection may be edited and why not, re-reads a document when a change is staged,
// checks an edited document, states the exact operation each change runs, and applies a batch (in one transaction
// where the server can). Both engines edit documents as JSON text (MongoDB as relaxed Extended JSON), so the field
// diff the review shows is computed here, the same way for both. document_edits_view.hpp is the toggle, the document
// dialog and the review window; engine_changes.hpp (row edits) is separate and unchanged.

#include <glib.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace DocumentEdits {

// At most this many changes in one batch.
constexpr size_t batchLimit = 1000;

enum class Kind { insert, edit, remove };

inline const char* kindName(Kind kind) { return kind == Kind::insert ? "Insert" : kind == Kind::edit ? "Edit" : "Delete"; }

// What document edits may do in one collection: readOnly is empty when it is editable.
struct Collection {
    std::string name, readOnly;
    bool edge = false;
    bool editable() const { return readOnly.empty(); }
};

using Node = std::unique_ptr<JsonNode, decltype(&json_node_unref)>;

// JSON text, parsed; throws std::invalid_argument with json-glib's reason.
inline Node parse(const std::string& text) {
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    GError* raw = nullptr;
    if (!json_parser_load_from_data(parser.get(), text.data(), static_cast<gssize>(text.size()), &raw)) {
        std::unique_ptr<GError, decltype(&g_error_free)> error(raw, g_error_free);
        throw std::invalid_argument(error ? error->message : "The JSON could not be read.");
    }
    auto root = json_parser_get_root(parser.get());
    if (!root) throw std::invalid_argument("The JSON is empty.");
    return Node(json_node_copy(root), json_node_unref);
}

inline void escape(std::string& out, const char* text) {
    out += '"';
    for (auto p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        switch (*p) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (*p < 0x20) { char code[8]; g_snprintf(code, sizeof code, "\\u%04x", *p); out += code; }
                else out += static_cast<char>(*p);
        }
    }
    out += '"';
}

// A double as short as reads back the same; whole numbers keep ".0" so they stay doubles.
inline std::string number(double value) {
    char text[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(text, sizeof text, "%.15g", value);
    if (g_ascii_strtod(text, nullptr) != value) g_ascii_formatd(text, sizeof text, "%.17g", value);
    std::string result = text;
    if (result.find_first_of(".eEni") == std::string::npos) result += ".0";
    return result;
}

// JSON text of a node: compact (no spaces), or indented two spaces as the editor shows documents.
inline void write(std::string& out, JsonNode* node, bool indent, int depth) {
    const auto newline = [&](int level) { if (indent) { out += '\n'; out.append(static_cast<size_t>(level) * 2, ' '); } };
    if (!node || JSON_NODE_HOLDS_NULL(node)) { out += "null"; return; }
    if (JSON_NODE_HOLDS_OBJECT(node)) {
        auto object = json_node_get_object(node);
        std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(object), g_list_free);
        if (!members) { out += "{}"; return; }
        out += '{';
        bool first = true;
        for (auto item = members.get(); item; item = item->next) {
            const auto name = static_cast<const char*>(item->data);
            if (!first) out += ',';
            first = false;
            newline(depth + 1);
            escape(out, name);
            out += indent ? ": " : ":";
            write(out, json_object_get_member(object, name), indent, depth + 1);
        }
        newline(depth);
        out += '}';
        return;
    }
    if (JSON_NODE_HOLDS_ARRAY(node)) {
        auto array = json_node_get_array(node);
        const auto length = json_array_get_length(array);
        if (length == 0) { out += "[]"; return; }
        out += '[';
        for (guint i = 0; i < length; ++i) {
            if (i) out += ',';
            newline(depth + 1);
            write(out, json_array_get_element(array, i), indent, depth + 1);
        }
        newline(depth);
        out += ']';
        return;
    }
    switch (json_node_get_value_type(node)) {
        case G_TYPE_STRING: escape(out, json_node_get_string(node)); break;
        case G_TYPE_INT64: out += std::to_string(json_node_get_int(node)); break;
        case G_TYPE_DOUBLE: out += number(json_node_get_double(node)); break;
        case G_TYPE_BOOLEAN: out += json_node_get_boolean(node) ? "true" : "false"; break;
        default: out += "null";
    }
}

inline std::string text(JsonNode* node, bool indent = false) {
    std::string out;
    write(out, node, indent, 0);
    return out;
}

// JSON text indented two spaces, as the editor shows documents.
inline std::string indented(const std::string& json) { return text(parse(json).get(), true); }
inline std::string compact(const std::string& json) { return text(parse(json).get(), false); }

enum class DiffKind { added, removed, changed };

// One path of a document that a change adds, removes or changes, with the values as JSON text.
struct DiffLine {
    std::string path;
    DiffKind kind;
    std::string before, after;
    std::string text() const {
        return kind == DiffKind::added ? "+ " + path + ": " + after : kind == DiffKind::removed ? "− " + path + ": " + before :
            "~ " + path + ": " + before + " → " + after;
    }
};

// An Extended JSON wrapper such as {"$oid": …} or {"$date": …}: an object whose keys all start with $. The diff
// compares it as one value rather than descending into it.
inline bool wrapper(JsonObject* object) {
    std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(object), g_list_free);
    if (!members) return false;
    for (auto item = members.get(); item; item = item->next)
        if (static_cast<const char*>(item->data)[0] != '$') return false;
    return true;
}

inline std::string join(const std::string& path, const std::string& member) { return path.empty() ? member : path + "." + member; }

inline void walk(const std::string& path, JsonNode* old, JsonNode* now, std::vector<DiffLine>& lines) {
    if (old && now && JSON_NODE_HOLDS_OBJECT(old) && JSON_NODE_HOLDS_OBJECT(now) &&
        !wrapper(json_node_get_object(old)) && !wrapper(json_node_get_object(now))) {
        auto a = json_node_get_object(old), b = json_node_get_object(now);
        std::unique_ptr<GList, decltype(&g_list_free)> before(json_object_get_members(a), g_list_free), after(json_object_get_members(b), g_list_free);
        for (auto item = before.get(); item; item = item->next) {
            const auto name = static_cast<const char*>(item->data);
            if (!json_object_has_member(b, name)) lines.push_back({join(path, name), DiffKind::removed, text(json_object_get_member(a, name)), {}});
            else walk(join(path, name), json_object_get_member(a, name), json_object_get_member(b, name), lines);
        }
        for (auto item = after.get(); item; item = item->next) {
            const auto name = static_cast<const char*>(item->data);
            if (!json_object_has_member(a, name)) lines.push_back({join(path, name), DiffKind::added, {}, text(json_object_get_member(b, name))});
        }
        return;
    }
    if (old && now && JSON_NODE_HOLDS_ARRAY(old) && JSON_NODE_HOLDS_ARRAY(now)) {
        auto x = json_node_get_array(old), y = json_node_get_array(now);
        const auto lengthX = json_array_get_length(x), lengthY = json_array_get_length(y);
        for (guint i = 0; i < std::max(lengthX, lengthY); ++i) {
            const auto item = path + "[" + std::to_string(i) + "]";
            if (i >= lengthY) lines.push_back({item, DiffKind::removed, text(json_array_get_element(x, i)), {}});
            else if (i >= lengthX) lines.push_back({item, DiffKind::added, {}, text(json_array_get_element(y, i))});
            else walk(item, json_array_get_element(x, i), json_array_get_element(y, i), lines);
        }
        return;
    }
    const auto before = text(old), after = text(now);
    if (before != after) lines.push_back({path.empty() ? "(document)" : path, DiffKind::changed, before, after});
}

// The field-level diff of two JSON documents: every path added, removed or changed (no "before" is an insert, which
// adds every field; no "after" a delete, which removes them).
inline std::vector<DiffLine> compare(const std::optional<std::string>& before, const std::optional<std::string>& after) {
    std::vector<DiffLine> lines;
    Node old(nullptr, json_node_unref), now(nullptr, json_node_unref);
    if (before) old = parse(*before);
    if (after) now = parse(*after);
    if (old && !now && JSON_NODE_HOLDS_OBJECT(old.get())) {
        auto object = json_node_get_object(old.get());
        std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(object), g_list_free);
        for (auto item = members.get(); item; item = item->next)
            lines.push_back({static_cast<const char*>(item->data), DiffKind::removed, text(json_object_get_member(object, static_cast<const char*>(item->data))), {}});
    } else if (!old && now && JSON_NODE_HOLDS_OBJECT(now.get())) {
        auto object = json_node_get_object(now.get());
        std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(object), g_list_free);
        for (auto item = members.get(); item; item = item->next)
            lines.push_back({static_cast<const char*>(item->data), DiffKind::added, {}, text(json_object_get_member(object, static_cast<const char*>(item->data)))});
    } else walk("", old.get(), now.get(), lines);
    return lines;
}

// A document's top-level fields with each value's JSON text, for the field-by-field editor.
inline std::vector<std::pair<std::string, std::string>> fields(const std::string& document) {
    auto root = parse(document);
    if (!JSON_NODE_HOLDS_OBJECT(root.get())) throw std::invalid_argument("A document must be a JSON object.");
    std::vector<std::pair<std::string, std::string>> result;
    auto object = json_node_get_object(root.get());
    std::unique_ptr<GList, decltype(&g_list_free)> members(json_object_get_members(object), g_list_free);
    for (auto item = members.get(); item; item = item->next) {
        const auto name = static_cast<const char*>(item->data);
        result.emplace_back(name, text(json_object_get_member(object, name)));
    }
    return result;
}

// A document from its fields; each value must be JSON (a string in quotes).
inline std::string compose(const std::vector<std::pair<std::string, std::string>>& members) {
    std::string out = "{";
    std::set<std::string> names;
    bool first = true;
    for (const auto& [name, value] : members) {
        if (name.empty()) throw std::invalid_argument("Every field needs a name.");
        if (!names.insert(name).second) throw std::invalid_argument("The field " + name + " appears twice.");
        try { parse(value); }
        catch (const std::invalid_argument&) {
            throw std::invalid_argument("The value of " + name + " isn't valid JSON. Put text in double quotes, like \"brown\".");
        }
        out += first ? "\n  " : ",\n  ";
        escape(out, name.c_str());
        auto trimmed = value;
        trimmed.erase(0, trimmed.find_first_not_of(" \t\r\n"));
        trimmed.erase(trimmed.find_last_not_of(" \t\r\n") + 1);
        out += ": " + trimmed;
        first = false;
    }
    return out + (first ? "}" : "\n}");
}

// One staged change. original and edited are what the engine compares and writes, exactly (MongoDB: canonical
// Extended JSON; ArangoDB: JSON); originalShown and editedShown are the same documents as they are edited and diffed
// (MongoDB: relaxed Extended JSON). key finds the document again (MongoDB: its _id as canonical Extended JSON in a
// document; ArangoDB: its _key); label names it.
struct Change {
    Kind kind = Kind::insert;
    Collection collection;
    std::optional<std::string> key;
    std::string label;
    std::optional<std::string> original, originalShown, edited, editedShown, revision;

    // The document this change touches, by collection and key, so a document is staged at most once.
    std::optional<std::string> identity() const {
        if (kind == Kind::insert || !key) return std::nullopt;
        return collection.name + "\x01" + *key;
    }
    std::string title() const { return std::string(kindName(kind)) + " · " + collection.name + (label.empty() ? "" : " · " + label); }
    std::string caption(size_t number) const { return std::to_string(number) + ". " + title(); }
    std::vector<DiffLine> diff() const {
        return compare(kind == Kind::insert ? std::nullopt : originalShown, kind == Kind::remove ? std::nullopt : editedShown);
    }
    std::string reviewDiff(const std::string& engine) const {
        if (kind == Kind::remove) return engine + " will delete the document shown below.";
        const auto lines = diff();
        if (lines.empty()) return "No field changes.";
        std::string out;
        for (const auto& line : lines) out += (out.empty() ? "" : "\n") + line.text();
        return out;
    }
};

// A batch that did not apply (whole or in part). written is how many changes, from the start of the batch, are in
// the database (0 when the batch was atomic); the rest stay staged.
struct ApplyError : std::runtime_error {
    size_t written;
    explicit ApplyError(const std::string& message, size_t written = 0) : std::runtime_error(message), written(written) {}
};

inline bool alreadyStaged(const std::vector<Change>& batch, const std::optional<std::string>& identity) {
    return identity && std::ranges::any_of(batch, [&](const Change& change) { return change.identity() == identity; });
}

// Adds the change, or says why it can't be staged.
inline std::optional<std::string> add(std::vector<Change>& batch, Change change) {
    if (batch.size() >= batchLimit) return "A batch holds at most 1,000 changes. Review and apply or discard the staged changes first.";
    if (alreadyStaged(batch, change.identity())) return "This document already has a pending edit or deletion. Apply or discard that batch first.";
    batch.push_back(std::move(change));
    return std::nullopt;
}

inline std::string count(size_t n) {
    auto text = std::to_string(n);
    for (int at = static_cast<int>(text.size()) - 3; at > 0; at -= 3) text.insert(static_cast<size_t>(at), ",");
    return text;
}

// "3 pending changes · 1 insert · 1 edit · 1 delete · nothing has been written yet", naming only the kinds staged.
inline std::string summary(const std::vector<Change>& batch) {
    if (batch.empty()) return "No pending changes";
    const auto part = [&](Kind kind, const char* noun) {
        const auto n = static_cast<size_t>(std::ranges::count(batch, kind, &Change::kind));
        return n == 0 ? std::string() : " · " + count(n) + " " + noun + (n == 1 ? "" : "s");
    };
    return count(batch.size()) + " pending change" + (batch.size() == 1 ? "" : "s") + part(Kind::insert, "insert") +
        part(Kind::edit, "edit") + part(Kind::remove, "delete") + " · nothing has been written yet";
}

// "Change 3 (Edit · items · Saddle)".
inline std::string name(const Change& change, size_t index) { return "Change " + std::to_string(index + 1) + " (" + change.title() + ")"; }

// What a one-by-one batch that stopped at change index wrote and didn't.
inline std::string written(size_t index, size_t total) {
    std::string out = index == 0 ? "Nothing was written" : index == 1 ? "Change 1 was written" : "Changes 1–" + std::to_string(index) + " were written";
    return out + (index == total - 1 ? "; change " + std::to_string(index + 1) + " was not." :
        "; changes " + std::to_string(index + 1) + "–" + std::to_string(total) + " were not.");
}

}  // namespace DocumentEdits
