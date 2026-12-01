#pragma once

#include "redis_figures.hpp"
#include "server_overview.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// Pub/Sub (README, Redis Pub/Sub): the active channels with their subscriber counts (PUBSUB CHANNELS and NUMSUB), the
// pattern subscription count (PUBSUB NUMPAT) and shard channels, and a live view of the messages on a channel or
// pattern, received on a connection of its own with SUBSCRIBE or PSUBSCRIBE. Subscribing only reads; the view keeps
// the newest messages and stops when asked.
namespace RedisPubSub {
constexpr size_t messagesKept = 500;
constexpr size_t channelLimit = 500;
inline const std::string listDenied = "Listing channels needs the PUBSUB CHANNELS, NUMSUB and NUMPAT permissions (+pubsub|channels, +pubsub|numsub, +pubsub|numpat) for this account.";
inline const std::string listenDenied = "Listening needs the SUBSCRIBE and PSUBSCRIBE permissions and access to the channels (&* or allchannels) for this account.";

struct Message { double at = 0; std::string channel, pattern, payload; };

struct Overview {
    std::string server;
    std::vector<std::pair<std::string, long long>> channels;
    long long patterns = -1;
    std::vector<std::string> shardChannels;
    std::string note;
};

struct Targets { std::vector<std::string> channels, patterns; };

// What a listen subscribes to: words with glob characters (*, ? or [) are patterns for PSUBSCRIBE, the rest are
// channels for SUBSCRIBE.
inline Targets targets(const std::string& text) {
    Targets result;
    std::set<std::string> seen;
    size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && g_ascii_isspace(text[at])) ++at;
        size_t end = at;
        while (end < text.size() && !g_ascii_isspace(text[end])) ++end;
        if (end > at) {
            auto word = text.substr(at, end - at);
            if (seen.insert(word).second) (word.find_first_of("*?[") != std::string::npos ? result.patterns : result.channels).push_back(word);
        }
        at = end;
    }
    if (result.channels.empty() && result.patterns.empty()) throw std::invalid_argument("Enter a channel, or a pattern such as news:*.");
    if (result.channels.size() + result.patterns.size() > 20) throw std::invalid_argument("Listen to at most 20 channels and patterns at once.");
    return result;
}

// The messages a live view holds: the newest messagesKept, with a count of all received. Safe to add from the
// receiving thread while the view reads.
class Feed {
    mutable std::mutex gate;
    std::deque<Message> messages;
    long long count = 0;
    bool listening = true;
    std::string trouble;

public:
    const std::string target;
    const double started = RedisText::now();
    explicit Feed(std::string target) : target(std::move(target)) {}

    void add(Message message) {
        std::lock_guard guard(gate);
        ++count;
        messages.push_front(std::move(message));
        while (messages.size() > messagesKept) messages.pop_back();
    }
    std::vector<Message> newest() const { std::lock_guard guard(gate); return {messages.begin(), messages.end()}; }
    long long received() const { std::lock_guard guard(gate); return count; }
    bool isListening() const { std::lock_guard guard(gate); return listening; }
    void stop() { std::lock_guard guard(gate); listening = false; }
    std::string problem() const { std::lock_guard guard(gate); return trouble; }
    void fail(std::string text) { std::lock_guard guard(gate); trouble = std::move(text); listening = false; }
};

inline std::string clip(const std::string& payload) {
    return g_utf8_strlen(payload.c_str(), -1) > 400 ? std::string(payload.c_str(), g_utf8_offset_to_pointer(payload.c_str(), 400) - payload.c_str()) + "…" : payload;
}

inline InsightReport report(const Overview& overview, const Feed* feed) {
    const auto messages = feed ? feed->newest() : std::vector<Message>{};
    const auto received = feed ? feed->received() : 0;
    std::string listening = "Nothing yet";
    if (feed) listening = feed->target + " · " + (feed->isListening() ? "since " : "stopped, started ") + RedisText::clock(feed->started, "%H:%M:%S");
    auto facts = ServerFacts::kept({
        {"Server", overview.server},
        {"Active channels", !overview.note.empty() ? "" : overview.channels.size() >= channelLimit ? RedisText::grouped(channelLimit) + " or more"
            : RedisText::grouped(static_cast<long long>(overview.channels.size()))},
        {"Pattern subscriptions", overview.patterns < 0 ? "" : RedisText::grouped(overview.patterns)},
        {"Shard channels", overview.shardChannels.empty() ? "" : RedisText::grouped(static_cast<long long>(overview.shardChannels.size()))},
        {"Listening to", listening},
        {"Messages received", !feed ? "" : received > static_cast<long long>(messages.size())
            ? RedisText::grouped(received) + " · newest " + RedisText::grouped(static_cast<long long>(messages.size())) + " kept" : RedisText::grouped(received)}});
    std::optional<Figure> figure;
    std::string caption;
    if (!messages.empty()) {
        std::map<std::string, long long> counts;
        for (const auto& m : messages) ++counts[m.channel];
        std::vector<std::pair<std::string, long long>> top(counts.begin(), counts.end());
        std::ranges::stable_sort(top, [](const auto& a, const auto& b) { return a.second > b.second; });
        if (top.size() > 15) top.resize(15);
        std::vector<Figures::BarRow> rows;
        for (const auto& [channel, n] : top)
            rows.push_back({channel, {{static_cast<double>(n) / top[0].second, "teal", ""}}, RedisText::grouped(n) + " messages", channel,
                channel + " · " + RedisText::grouped(n) + " of the kept messages"});
        figure = Figures::bars(rows, 860, 220);
        caption = "Messages per channel among the ones kept.";
    } else if (!overview.channels.empty()) {
        auto top = overview.channels;
        std::ranges::stable_sort(top, [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
        if (top.size() > 15) top.resize(15);
        const double most = std::max(1.0, static_cast<double>(top[0].second));
        std::vector<Figures::BarRow> rows;
        for (const auto& [channel, n] : top)
            rows.push_back({channel, {{n / most, "series:1", ""}}, RedisText::grouped(n) + " subscribers", channel, channel + " · " + RedisText::grouped(n) + " subscribers"});
        figure = Figures::bars(rows, 860, 220);
        caption = "Channels with the most subscribers, from PUBSUB NUMSUB. Pattern subscriptions aren't counted per channel.";
    } else caption = !overview.note.empty() ? overview.note : "No channel has a subscriber right now.";
    if (feed && !feed->problem().empty()) caption = feed->problem() + " " + caption;
    caption += " Listen opens a connection of its own with SUBSCRIBE (or PSUBSCRIBE for a pattern); it only receives, and keeps the newest " +
        RedisText::grouped(messagesKept) + " messages until Stop.";
    auto table = Figures::table({"Received", "Channel", "Pattern", "Message"});
    for (const auto& m : messages) {
        const auto millis = static_cast<long long>(m.at * 1000) % 1000;
        char fraction[8];
        g_snprintf(fraction, sizeof fraction, ".%03lld", millis);
        Figures::addRow(table, {RedisText::clock(m.at, "%H:%M:%S") + fraction, m.channel, m.pattern, clip(m.payload)});
    }
    auto channels = Figures::table({"Channel", "Subscribers"});
    for (const auto& [channel, n] : overview.channels) Figures::addRow(channels, {channel, RedisText::grouped(n)});
    for (const auto& shard : overview.shardChannels) Figures::addRow(channels, {shard + " (shard channel)", ""});
    std::vector<InsightSection> sections;
    sections.push_back({"Messages", !feed ? "Enter a channel or pattern and choose Listen." : messages.empty() ? "No messages yet." : "Newest first.", std::move(table)});
    sections.push_back({"Channels", !overview.note.empty() ? overview.note : "Channels with at least one subscriber, from PUBSUB CHANNELS and NUMSUB.", std::move(channels)});
    return {std::move(facts), std::move(figure), caption, std::move(sections)};
}
}  // namespace RedisPubSub
