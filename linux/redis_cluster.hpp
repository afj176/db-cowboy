#pragma once

#include "redis_figures.hpp"
#include "server_overview.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Redis Cluster (README, Redis cluster): CLUSTER INFO, the shards with their slot ranges and nodes from CLUSTER SHARDS
// (CLUSTER NODES before Redis 7), each node's role and health, and which slot a key hashes to (CLUSTER KEYSLOT) and
// which node owns it. Key browsing on a cluster lists the keys of the node connected to only.
namespace RedisCluster {
constexpr int slots = 16384;
inline const std::string denied = "Reading the cluster needs the CLUSTER INFO, CLUSTER SHARDS (or CLUSTER NODES) and CLUSTER KEYSLOT permissions (+cluster|info, +cluster|shards, +cluster|nodes, +cluster|keyslot) for this account.";

struct Node { std::string id, endpoint, role, health; long long offset = 0; };
struct Shard {
    std::vector<std::pair<int, int>> ranges;
    std::vector<Node> nodes;
    const Node* primary() const {
        for (const auto& n : nodes) if (n.role == "master" || n.role == "primary") return &n;
        return nodes.empty() ? nullptr : &nodes.front();
    }
    int slotCount() const { int total = 0; for (const auto& [a, b] : ranges) total += b - a + 1; return total; }
};

struct Reading {
    std::string server;
    bool enabled = false;
    std::map<std::string, std::string> info;
    std::vector<Shard> shards;
    std::string source, myself, note, lookupKey;
    int slot = -1;
    long long keysInSlot = -1;
};

// The hash slot of a key: CRC16 (XMODEM) of the key, or of its hash tag (the text inside the first {…} when that
// isn't empty), modulo 16,384.
inline int keySlot(std::string_view key) {
    if (const auto open = key.find('{'); open != std::string_view::npos) {
        const auto close = key.find('}', open + 1);
        if (close != std::string_view::npos && close > open + 1) key = key.substr(open + 1, close - open - 1);
    }
    unsigned crc = 0;
    for (const unsigned char b : key) {
        crc ^= static_cast<unsigned>(b) << 8;
        for (int i = 0; i < 8; ++i) crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) & 0xFFFF : (crc << 1) & 0xFFFF;
    }
    return static_cast<int>(crc % slots);
}

// The hash tag a key's slot comes from, or empty.
inline std::string hashTag(const std::string& key) {
    const auto open = key.find('{');
    if (open == std::string::npos) return "";
    const auto close = key.find('}', open + 1);
    return close != std::string::npos && close > open + 1 ? key.substr(open + 1, close - open - 1) : "";
}

// CLUSTER SHARDS (Redis 7+): each shard's slot ranges and its nodes.
inline std::vector<Shard> parseShards(const RedisNode& reply) {
    std::vector<Shard> shards;
    for (const auto& shard : reply.all()) {
        Shard s;
        const auto& bounds = shard.get("slots").all();
        for (size_t i = 0; i + 1 < bounds.size(); i += 2) s.ranges.emplace_back(static_cast<int>(bounds[i].number()), static_cast<int>(bounds[i + 1].number()));
        for (const auto& n : shard.get("nodes").all()) {
            auto host = n.get("endpoint").value();
            if (host.empty()) host = n.get("ip").value();
            const auto port = n.get("port").isNil() ? n.get("tls-port").value() : n.get("port").value();
            s.nodes.push_back({n.get("id").value(), (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + port,
                n.get("role").value(), n.get("health").value(), n.get("replication-offset").number()});
        }
        shards.push_back(std::move(s));
    }
    return shards;
}

inline std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> parts;
    size_t at = 0;
    while (true) {
        const auto next = text.find(separator, at);
        parts.push_back(text.substr(at, next == std::string::npos ? std::string::npos : next - at));
        if (next == std::string::npos) return parts;
        at = next + 1;
    }
}

// CLUSTER NODES: one line per node (ID, address, flags, primary, pings, epoch, link, slots), grouped into shards by
// primary. Returns the shards and the ID of the node that answered.
inline std::pair<std::vector<Shard>, std::string> parseNodes(const std::string& text) {
    std::string myself;
    struct Primary { std::string id; Node node; std::vector<std::pair<int, int>> ranges; };
    std::vector<Primary> primaries;
    std::vector<std::pair<std::string, Node>> replicas;
    for (auto line : split(text, '\n')) {
        while (!line.empty() && g_ascii_isspace(line.back())) line.pop_back();
        while (!line.empty() && g_ascii_isspace(line.front())) line.erase(0, 1);
        if (line.empty()) continue;
        const auto p = split(line, ' ');
        if (p.size() < 8) continue;
        const auto flags = split(p[2], ',');
        const auto flag = [&](const char* f) { return std::ranges::find(flags, f) != flags.end(); };
        if (flag("myself")) myself = p[0];
        const auto address = p[1].substr(0, p[1].find('@'));
        const auto health = flag("fail") ? std::string("failed") : flag("fail?") ? std::string("suspected failing") : p[7] == "connected" ? std::string("online") : p[7];
        if (flag("master")) {
            Primary primary{p[0], {p[0], address, "master", health, 0}, {}};
            for (size_t i = 8; i < p.size(); ++i) {
                if (p[i].empty() || p[i][0] == '[') continue;
                const auto bounds = split(p[i], '-');
                char* end = nullptr;
                const auto a = std::strtol(bounds[0].c_str(), &end, 10);
                if (end == bounds[0].c_str()) continue;
                const auto b = bounds.size() > 1 ? std::strtol(bounds[1].c_str(), nullptr, 10) : a;
                primary.ranges.emplace_back(static_cast<int>(a), static_cast<int>(b));
            }
            primaries.push_back(std::move(primary));
        } else replicas.emplace_back(p[3], Node{p[0], address, "replica", health, 0});
    }
    std::vector<Shard> shards;
    for (const auto& m : primaries) {
        Shard s{m.ranges, {m.node}};
        for (const auto& [of, node] : replicas) if (of == m.id) s.nodes.push_back(node);
        shards.push_back(std::move(s));
    }
    return {std::move(shards), myself};
}

inline std::string ranges(std::vector<std::pair<int, int>> values) {
    std::ranges::sort(values);
    std::string text;
    for (const auto& [a, b] : values) text += (text.empty() ? "" : ", ") + (a == b ? std::to_string(a) : std::to_string(a) + "-" + std::to_string(b));
    return text;
}

inline const Shard* owner(const std::vector<Shard>& shards, int slot) {
    for (const auto& s : shards)
        for (const auto& [a, b] : s.ranges) if (slot >= a && slot <= b) return &s;
    return nullptr;
}

inline InsightReport report(const Reading& reading) {
    const auto info = [&](const char* name) { const auto found = reading.info.find(name); return found == reading.info.end() ? std::string{} : found->second; };
    const auto* own = reading.slot >= 0 ? owner(reading.shards, reading.slot) : nullptr;
    std::vector<Node> nodes;
    for (const auto& s : reading.shards) nodes.insert(nodes.end(), s.nodes.begin(), s.nodes.end());
    std::string lookup;
    if (!reading.lookupKey.empty()) {
        lookup = "slot " + RedisText::grouped(reading.slot);
        if (own && own->primary()) lookup += " · owned by " + own->primary()->endpoint;
        else if (reading.enabled) lookup += " · no node owns it";
        if (reading.keysInSlot >= 0) lookup += " · " + RedisText::grouped(reading.keysInSlot) + " keys in that slot on this node";
    }
    const auto keyFact = "Key " + reading.lookupKey;
    if (!reading.enabled) {
        std::vector<ServerFact> facts = ServerFacts::kept({{"Server", reading.server}, {"Cluster mode", "Off (cluster_enabled is 0)"}});
        if (!reading.lookupKey.empty()) facts.push_back({keyFact, "would hash to slot " + RedisText::grouped(reading.slot) + " in a cluster"});
        return {std::move(facts), std::nullopt, !reading.note.empty() ? reading.note
            : "This server runs standalone: one keyspace with numbered databases, no hash slots or shards. Connect to a Redis Cluster node to see its shards.", {}};
    }
    std::string me;
    for (const auto& n : nodes) if (n.id == reading.myself) me = n.endpoint + " (" + n.role + ")";
    if (me.empty()) me = reading.myself.size() > 8 ? reading.myself.substr(0, 8) : reading.myself;
    const auto count = [&](const char* name) { return RedisText::grouped(static_cast<long long>(ServerFacts::number(info(name)).value_or(0))); };
    auto facts = ServerFacts::kept({
        {"Server", reading.server}, {"Cluster state", info("cluster_state")},
        {"Slots assigned", info("cluster_slots_assigned").empty() ? "" : count("cluster_slots_assigned") + " of " + RedisText::grouped(slots)},
        {"Slots", info("cluster_slots_ok").empty() ? "" : count("cluster_slots_ok") + " ok · " + info("cluster_slots_pfail") + " possibly failing · " + info("cluster_slots_fail") + " failing"},
        {"Shards", reading.shards.empty() ? "" : RedisText::grouped(static_cast<long long>(reading.shards.size()))},
        {"Nodes", info("cluster_known_nodes")}, {"This node", me}});
    if (!lookup.empty()) facts.push_back({keyFact, lookup});
    std::vector<RedisFigures::SlotRange> slotRanges;
    for (size_t i = 0; i < reading.shards.size(); ++i) {
        const auto label = reading.shards[i].primary() ? reading.shards[i].primary()->endpoint : "Shard " + std::to_string(i + 1);
        for (const auto& [a, b] : reading.shards[i].ranges) slotRanges.push_back({a, b, Figures::series(static_cast<int>(i)), label, label});
    }
    if (reading.slot >= 0) slotRanges.push_back({reading.slot, reading.slot, "accent", reading.lookupKey + " (slot " + RedisText::grouped(reading.slot) + ")", ""});
    const auto caption = (reading.note.empty() ? "" : reading.note + " ") + "The 16,384 hash slots, coloured by the shard that owns them (" + reading.source +
        "). Key browsing lists the keys of the node connected to; connect to another node to browse its slots.";
    auto shards = Figures::table({"Shard", "Slots", "Slot ranges", "Primary", "Replicas", "Health"});
    for (size_t i = 0; i < reading.shards.size(); ++i) {
        const auto& s = reading.shards[i];
        const auto* primary = s.primary();
        std::string replicas, health;
        std::vector<std::string> seen;
        for (const auto& n : s.nodes) {
            if (&n != primary) replicas += (replicas.empty() ? "" : ", ") + n.endpoint;
            if (std::ranges::find(seen, n.health) == seen.end()) { seen.push_back(n.health); health += (health.empty() ? "" : ", ") + n.health; }
        }
        Figures::addRow(shards, {std::to_string(i + 1), RedisText::grouped(s.slotCount()), ranges(s.ranges), primary ? primary->endpoint : "", replicas, health});
    }
    auto table = Figures::table({"Node", "Endpoint", "Role", "Health", "Replication offset", "This node"});
    for (const auto& n : nodes)
        Figures::addRow(table, {n.id.size() > 12 ? n.id.substr(0, 12) : n.id, n.endpoint, n.role, n.health, RedisText::grouped(n.offset), n.id == reading.myself ? "Yes" : ""});
    auto slotRows = Figures::table({"Key", "Hash tag", "Slot", "Owner"});
    if (!reading.lookupKey.empty())
        Figures::addRow(slotRows, {reading.lookupKey, hashTag(reading.lookupKey), std::to_string(reading.slot), own && own->primary() ? own->primary()->endpoint : ""});
    std::vector<InsightSection> sections;
    sections.push_back({"Shards", reading.shards.empty() ? "No shard owns any slot yet." : "From " + reading.source + ".", std::move(shards)});
    sections.push_back({"Nodes", "Every node the answering node knows, with its role and health.", std::move(table)});
    sections.push_back({"Key slot", "Enter a key to find its hash slot with CLUSTER KEYSLOT and the node that owns it. Keys sharing a {hash tag} share a slot.", std::move(slotRows)});
    std::optional<Figure> figure;
    if (!slotRanges.empty()) figure = RedisFigures::slotMap(slotRanges, 860);
    return {std::move(facts), std::move(figure), caption, std::move(sections)};
}
}  // namespace RedisCluster
