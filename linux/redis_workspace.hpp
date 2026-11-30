#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"
#include "redis_memory.hpp"
#include "redis_modules.hpp"
#include "redis_search.hpp"

#include <gio/gio.h>
#include <hiredis/hiredis.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class RedisWorkspace {
public:
    struct KeyPage {
        std::vector<std::string> keys;
        std::string cursor;
        bool limited = false;
    };
    struct KeyGroup { std::string label; std::vector<size_t> indexes; };
    struct Entry { std::string name, value; };
    struct ClipboardKey { std::string text; bool escaped; };
    struct Inspection {
        std::string type, cursor;
        int64_t ttl = -2, count = -1;
        std::vector<Entry> entries;
        bool limited = false;
    };

    static std::string_view scanPattern(std::string_view pattern) { return pattern.empty() ? "*" : pattern; }

private:
    struct WrongType : std::runtime_error { WrongType() : std::runtime_error("The key changed type. Refresh the selection.") {} };
    static constexpr size_t readLimit = 16 * 1024 * 1024;
    static constexpr size_t entryLimit = 2048;
    static constexpr int64_t entryPageSize = 100;
    static constexpr std::string_view hashScan = "HSCAN";
    static constexpr std::string_view scanCount = "100";

    static std::string commandArgument(std::string_view value, size_t limit = 128) {
        constexpr auto hex = "0123456789ABCDEF";
        std::string output = "\"";
        output.reserve(std::min(value.size(), limit) + 2);
        for (unsigned char byte : value.substr(0, limit)) {
            if (byte == '"' || byte == '\\') {
                output += '\\';
                output += static_cast<char>(byte);
            } else if (byte >= 32 && byte < 127) {
                output += static_cast<char>(byte);
            } else {
                output += "\\x";
                output += hex[byte >> 4];
                output += hex[byte & 15];
            }
        }
        output += '"';
        if (value.size() > limit) output += "…";
        return output;
    }
    struct Unref { void operator()(gpointer object) const { g_object_unref(object); } };
    using Reply = std::unique_ptr<redisReply, decltype(&freeReplyObject)>;

    bool tls = false;
    std::string host, user, password, database = "0";
    unsigned port = 6379;
    bool authenticates = false;

    static std::string_view bytes(const redisReply& reply) {
        if ((reply.type != REDIS_REPLY_STRING && reply.type != REDIS_REPLY_STATUS) || !reply.str)
            throw std::runtime_error("Redis returned an unexpected text value.");
        return {reply.str, reply.len};
    }

    static int64_t integer(const redisReply& reply) {
        if (reply.type != REDIS_REPLY_INTEGER) throw std::runtime_error("Redis returned an unexpected numeric value.");
        return reply.integer;
    }

    static const redisReply& array(const redisReply& reply) {
        if (reply.type != REDIS_REPLY_ARRAY) throw std::runtime_error("Redis returned an unexpected collection.");
        return reply;
    }

    class Connection {
        GCancellable* cancel;
        std::unique_ptr<GSocketConnection, Unref> stream;
        std::unique_ptr<redisReader, decltype(&redisReaderFree)> reader{redisReaderCreate(), redisReaderFree};

    public:
        explicit Connection(const RedisWorkspace& settings, GCancellable* cancellation, bool verifyStandalone = false)
            : cancel(cancellation) {
            std::unique_ptr<GSocketClient, Unref> client(g_socket_client_new());
            std::unique_ptr<GSocketConnectable, Unref> endpoint(g_network_address_new(settings.host.c_str(), settings.port));
            g_socket_client_set_enable_proxy(client.get(), false);
            g_socket_client_set_timeout(client.get(), 6);
            g_socket_client_set_tls(client.get(), settings.tls);
            stream.reset(g_socket_client_connect(client.get(), endpoint.get(), cancel, nullptr));
            if (!stream) throw std::runtime_error("Could not connect to Redis. Check the endpoint, TLS and network.");
            if (!reader) throw std::runtime_error("Could not initialize the Redis protocol reader.");
            reader->maxelements = 8192;
            if (settings.authenticates) {
                if (settings.user.empty()) call({"AUTH", settings.password});
                else call({"AUTH", settings.user, settings.password});
            }
            if (verifyStandalone) {
                auto info = call({"INFO", "server"}, true);
                if (info) {
                    auto fields = bytes(*info);
                    while (!fields.empty()) {
                        auto end = fields.find('\n');
                        auto line = fields.substr(0, end);
                        if (line.ends_with('\r')) line.remove_suffix(1);
                        if (line == "redis_mode:cluster" || line == "redis_mode:sentinel")
                            throw std::invalid_argument("Choose a standalone Redis endpoint for key browsing.");
                        if (end == std::string_view::npos) break;
                        fields.remove_prefix(end + 1);
                    }
                }
            }
            if (settings.database != "0") call({"SELECT", settings.database});
        }

        // Sends several commands at once and reads their replies in order; error replies are returned as they are,
        // for the caller to treat as unavailable. The reply budget covers the whole batch.
        std::vector<Reply> pipeline(const std::vector<std::vector<std::string>>& commands) {
            std::string batch;
            for (const auto& arguments : commands) {
                std::vector<const char*> values;
                std::vector<size_t> sizes;
                for (const auto& argument : arguments) { values.push_back(argument.data()); sizes.push_back(argument.size()); }
                char* output = nullptr;
                const auto length = redisFormatCommandArgv(&output, values.size(), values.data(), sizes.data());
                std::unique_ptr<char, decltype(&redisFreeCommand)> command(output, redisFreeCommand);
                if (length < 0) throw std::runtime_error("Could not prepare the Redis request.");
                batch.append(command.get(), static_cast<size_t>(length));
            }
            auto writer = g_io_stream_get_output_stream(G_IO_STREAM(stream.get()));
            if (!g_output_stream_write_all(writer, batch.data(), batch.size(), nullptr, cancel, nullptr))
                throw std::runtime_error("Could not send the Redis request.");
            auto input = g_io_stream_get_input_stream(G_IO_STREAM(stream.get()));
            std::array<char, 8192> buffer;
            size_t received = 0;
            std::vector<Reply> replies;
            while (replies.size() < commands.size()) {
                void* result = nullptr;
                if (redisReaderGetReply(reader.get(), &result) != REDIS_OK)
                    throw std::runtime_error("Redis returned an invalid or oversized response.");
                if (result) { replies.emplace_back(static_cast<redisReply*>(result), freeReplyObject); continue; }
                const auto size = g_input_stream_read(input, buffer.data(), buffer.size(), cancel, nullptr);
                if (size <= 0) throw std::runtime_error("Redis stopped responding.");
                received += static_cast<size_t>(size);
                if (received > readLimit || redisReaderFeed(reader.get(), buffer.data(), size) != REDIS_OK)
                    throw std::runtime_error("The Redis response exceeded the preview limit.");
            }
            return replies;
        }

        Reply call(std::initializer_list<std::string_view> arguments, bool allowUnavailable = false) {
            std::vector<const char*> values;
            std::vector<size_t> sizes;
            for (auto argument : arguments) {
                values.push_back(argument.data());
                sizes.push_back(argument.size());
            }
            char* output = nullptr;
            auto length = redisFormatCommandArgv(&output, values.size(), values.data(), sizes.data());
            std::unique_ptr<char, decltype(&redisFreeCommand)> command(output, redisFreeCommand);
            if (length < 0) throw std::runtime_error("Could not prepare the Redis request.");
            auto writer = g_io_stream_get_output_stream(G_IO_STREAM(stream.get()));
            if (!g_output_stream_write_all(writer, command.get(), length, nullptr, cancel, nullptr))
                throw std::runtime_error("Could not send the Redis request.");

            auto input = g_io_stream_get_input_stream(G_IO_STREAM(stream.get()));
            std::array<char, 8192> buffer;
            size_t received = 0;
            void* result = nullptr;
            while (!result) {
                if (redisReaderGetReply(reader.get(), &result) != REDIS_OK)
                    throw std::runtime_error("Redis returned an invalid or oversized response.");
                if (result) break;
                const auto size = g_input_stream_read(input, buffer.data(), buffer.size(), cancel, nullptr);
                if (size <= 0) throw std::runtime_error("Redis stopped responding.");
                received += size;
                if (received > readLimit || redisReaderFeed(reader.get(), buffer.data(), size) != REDIS_OK)
                    throw std::runtime_error("The Redis response exceeded the preview limit.");
            }
            Reply reply(static_cast<redisReply*>(result), freeReplyObject);
            if (reply->type == REDIS_REPLY_ERROR) {
                const std::string_view detail(reply->str, reply->len);
                if (allowUnavailable && (detail.starts_with("NOPERM ") || detail.starts_with("ERR unknown command ")))
                    return Reply(nullptr, freeReplyObject);
                if (detail.starts_with("WRONGTYPE")) throw WrongType();
                if (detail.starts_with("MOVED") || detail.starts_with("ASK"))
                    throw std::runtime_error("The key belongs to another Redis cluster node.");
                if (*arguments.begin() == "AUTH") throw std::runtime_error("Redis rejected the credentials.");
                throw std::runtime_error("Redis declined the read. Check the account’s permissions and database number.");
            }
            return reply;
        }
    };

    // A reply as text: bulk and simple strings shown safely, numbers, and nested replies as their parts joined.
    static std::string text(const redisReply* reply) {
        if (!reply) return "";
        switch (reply->type) {
            case REDIS_REPLY_STRING: case REDIS_REPLY_STATUS: case REDIS_REPLY_VERB: return display(std::string_view(reply->str, reply->len));
            case REDIS_REPLY_INTEGER: return std::to_string(reply->integer);
            case REDIS_REPLY_DOUBLE: return reply->str ? std::string(reply->str, reply->len) : "";
            case REDIS_REPLY_ARRAY: case REDIS_REPLY_SET: case REDIS_REPLY_MAP: {
                std::string joined = "[";
                for (size_t i = 0; i < reply->elements; ++i) joined += (i ? ", " : "") + text(reply->element[i]);
                return joined + "]";
            }
            default: return "";
        }
    }

    // The name and value pairs of a flat INFO-style reply (BF.INFO, TS.INFO, FT.INFO and the like).
    static std::vector<std::pair<std::string, std::string>> pairs(const redisReply* reply) {
        std::vector<std::pair<std::string, std::string>> result;
        if (!reply || (reply->type != REDIS_REPLY_ARRAY && reply->type != REDIS_REPLY_MAP)) return result;
        for (size_t i = 0; i + 1 < reply->elements; i += 2) result.emplace_back(text(reply->element[i]), text(reply->element[i + 1]));
        return result;
    }

    // Strings in a JSON reply are raw; display() would quote them.
    static std::string raw(const redisReply* reply) {
        return reply && (reply->type == REDIS_REPLY_STRING || reply->type == REDIS_REPLY_STATUS) ? std::string(reply->str, reply->len) : text(reply);
    }

    static bool validCursor(std::string_view cursor) {
        if (cursor.empty()) return false;
        uint64_t value;
        const auto result = std::from_chars(cursor.data(), cursor.data() + cursor.size(), value);
        return result.ec == std::errc{} && result.ptr == cursor.data() + cursor.size();
    }

    static std::string_view entryContinuation(std::string_view type, std::string_view cursor) {
        const auto separator = cursor.find(':');
        if (separator == std::string_view::npos) {
            if (!validCursor(cursor)) throw std::invalid_argument("The Redis scan cursor is invalid.");
            return type == "hash" || type == "set" ? cursor : "0";
        }
        if (cursor.substr(0, separator) != type) return "0";
        const auto value = cursor.substr(separator + 1);
        if (type == "stream") {
            const auto dash = value.find('-');
            if (dash == std::string_view::npos || !validCursor(value.substr(0, dash)) || !validCursor(value.substr(dash + 1)))
                throw std::invalid_argument("The Redis stream entry ID is invalid.");
        } else if (!validCursor(value)) {
            throw std::invalid_argument("The Redis entry cursor is invalid.");
        }
        return value;
    }

    static const redisReply& scanResponse(const redisReply& reply, std::string& cursor) {
        if (array(reply).elements != 2) throw std::runtime_error("Redis returned an unexpected scan response.");
        const auto next = bytes(*reply.element[0]);
        if (!validCursor(next)) throw std::runtime_error("Redis returned an invalid scan cursor.");
        cursor = next;
        return array(*reply.element[1]);
    }

    static void entries(Inspection& result, const redisReply& values, bool pairs, int64_t offset = 0) {
        const auto length = array(values).elements;
        if (pairs && length % 2 != 0) throw std::runtime_error("Redis returned an incomplete field or score.");
        const size_t count = pairs ? length / 2 : length;
        result.limited = result.limited || count > entryLimit;
        for (size_t index = 0; index < std::min(entryLimit, count); ++index) {
            auto name = pairs ? display(bytes(*values.element[index * 2])) : std::to_string(offset + static_cast<int64_t>(index) + 1);
            auto value = display(bytes(*values.element[pairs ? index * 2 + 1 : index]));
            result.entries.push_back({std::move(name), std::move(value)});
        }
    }

public:
    explicit RedisWorkspace(const std::string& address) {
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(address.c_str(), G_URI_FLAGS_HAS_PASSWORD, nullptr), g_uri_unref);
        if (address.find('\0') != std::string::npos || !uri || !g_uri_get_scheme(uri.get())
            || (std::string_view(g_uri_get_scheme(uri.get())) != "redis" && std::string_view(g_uri_get_scheme(uri.get())) != "rediss")
            || !g_uri_get_host(uri.get()) || !*g_uri_get_host(uri.get()) || g_uri_get_port(uri.get()) == 0
            || g_uri_get_query(uri.get()) || g_uri_get_fragment(uri.get()))
            throw std::invalid_argument("Enter a redis:// or rediss:// URI with an optional database number.");
        tls = std::string_view(g_uri_get_scheme(uri.get())) == "rediss";
        host = g_uri_get_host(uri.get());
        if (const auto declared = g_uri_get_port(uri.get()); declared > 0) port = declared;
        if (const auto name = g_uri_get_user(uri.get())) user = name;
        if (const auto secret = g_uri_get_password(uri.get())) {
            authenticates = true;
            password = secret;
        }
        if (!user.empty() && !authenticates) throw std::invalid_argument("Include a password after the colon in the Redis URI.");
        // AUTH over plain TCP sends the password in clear text; only allow that on this machine.
        std::unique_ptr<GInetAddress, decltype(&g_object_unref)> ip(g_inet_address_new_from_string(host.c_str()), g_object_unref);
        const bool local = g_ascii_strcasecmp(host.c_str(), "localhost") == 0 || (ip && g_inet_address_get_is_loopback(ip.get()));
        if (authenticates && !tls && !local)
            throw std::invalid_argument("Use rediss:// to send a Redis password to a remote server.");
        const std::string_view path = g_uri_get_path(uri.get());
        if (!path.empty() && path != "/") {
            unsigned index;
            const auto number = path.substr(1);
            const auto parsed = std::from_chars(number.data(), number.data() + number.size(), index);
            if (path[0] != '/' || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()
                || index > 2147483647u)
                throw std::invalid_argument("The Redis database must be a nonnegative number.");
            database = std::to_string(index);
        }
    }

    // Saved connections (README, Saved connections): split with this class's own URI parser.
    static SplitAddress splitPassword(const std::string& address) {
        const RedisWorkspace parsed(address);
        return EngineUri::split(address);
    }
    static std::string withPassword(const std::string& address, const std::string& password) {
        return EngineUri::withPassword(address, password);
    }
    static bool signsIn(const std::string& address) { return EngineUri::signsIn(address); }

    std::string identity() const {
        return (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + std::to_string(port) + " · DB " + database;
    }

    std::string databaseName() const { return "db" + database; }

    static std::string describeExpiration(int64_t milliseconds) {
        if (milliseconds == -2) return "Key unavailable";
        if (milliseconds == -1) return "No expiration";
        const auto seconds = milliseconds / 1000;
        if (seconds >= 86400) return std::to_string(seconds / 86400) + " d " + std::to_string(seconds / 3600 % 24) + " h";
        if (seconds >= 3600) return std::to_string(seconds / 3600) + " h " + std::to_string(seconds / 60 % 60) + " m";
        if (seconds >= 60) return std::to_string(seconds / 60) + " m " + std::to_string(seconds % 60) + " s";
        if (seconds > 0) return std::to_string(seconds) + " s";
        return "Less than 1 s";
    }

    static std::string hashCommandPreview(std::string_view key, std::string_view pattern, std::string_view cursor) {
        if (cursor.starts_with("hash:")) cursor.remove_prefix(5);
        return std::string(hashScan) + " " + commandArgument(key) + " " + std::string(cursor) +
            " MATCH " + commandArgument(scanPattern(pattern)) + " COUNT " + std::string(scanCount);
    }

    static ClipboardKey clipboardKey(std::string_view key) {
        if (!key.empty() && g_utf8_validate(key.data(), key.size(), nullptr)) {
            const auto end = key.data() + key.size();
            auto current = key.data();
            while (current < end && !g_unichar_iscntrl(g_utf8_get_char(current))) current = g_utf8_next_char(current);
            if (current == end) return {std::string(key), false};
        }
        return {commandArgument(key, key.size()), true};
    }

    static std::string display(std::string_view value) {
        if (value.empty()) return "\"\"";
        size_t limit = std::min<size_t>(value.size(), 240);
        while (limit < value.size() && limit > 0 && (static_cast<unsigned char>(value[limit]) & 0xc0) == 0x80)
            --limit;
        auto prefix = value.substr(0, limit);
        if (g_utf8_validate(prefix.data(), prefix.size(), nullptr)
            && std::ranges::none_of(prefix, [](unsigned char c) { return c < 32 || c == 127; }))
            return std::string(prefix) + (value.size() > limit ? "…" : "");
        const char hex[] = "0123456789ABCDEF";
        std::string result = "0x";
        for (unsigned char byte : value.substr(0, 120)) {
            result += hex[byte >> 4];
            result += hex[byte & 15];
        }
        return result + (value.size() > 120 ? "…" : "");
    }

    static std::vector<KeyGroup> groupKeys(const std::vector<std::string>& keys) {
        std::vector<KeyGroup> groups;
        std::unordered_map<std::string_view, size_t> positions;
        for (size_t index = 0; index < keys.size(); ++index) {
            const auto key = std::string_view(keys[index]);
            const auto separator = key.find(':');
            const auto prefix = separator == std::string_view::npos ? std::string_view{} : key.substr(0, separator);
            const auto [position, added] = positions.try_emplace(prefix, groups.size());
            if (added) groups.push_back({prefix.empty() ? "Other keys" : display(prefix) + ":*", {}});
            groups[position->second].indexes.push_back(index);
        }
        return groups;
    }

    // Version, uptime, memory, throughput, cache hit rate and persistence from INFO, and the connected clients from
    // CLIENT LIST when the account may run it.
    ServerOverview serverStatus(GCancellable* cancellation) const {
        Connection connection(*this, cancellation);
        const auto info = ServerFacts::parseInfo(std::string(bytes(*connection.call({"INFO"}))));
        const auto get = [&](const char* key) { const auto found = info.find(key); return found == info.end() ? std::string{} : found->second; };
        std::string product = get("redis_version").empty() ? "" : "Redis";
        if (const auto name = get("server_name"); !name.empty()) product = std::string(1, g_ascii_toupper(name[0])) + name.substr(1);
        const auto version = get("valkey_version").empty() ? get("redis_version") : get("valkey_version");
        std::string lastSave;
        if (const auto seconds = ServerFacts::number(get("rdb_last_save_time")); seconds && *seconds > 0) {
            std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> time(g_date_time_new_from_unix_local(static_cast<gint64>(*seconds)), g_date_time_unref);
            std::unique_ptr<char, decltype(&g_free)> text(time ? g_date_time_format(time.get(), "%x %X") : g_strdup(""), g_free);
            lastSave = text.get();
        }
        std::string memory;
        if (!get("used_memory_human").empty()) {
            memory = get("used_memory_human") + " · peak " + get("used_memory_peak_human");
            if (!get("maxmemory_human").empty() && get("maxmemory_human") != "0B") memory += " · limit " + get("maxmemory_human");
        }
        ServerOverview overview;
        overview.facts = ServerFacts::kept({
            {"Version", product.empty() ? version : product + " " + version}, {"Mode", get("redis_mode")}, {"Role", get("role")},
            {"Up for", ServerFacts::uptime(ServerFacts::number(get("uptime_in_seconds")))},
            {"Clients", get("connected_clients")}, {"Memory in use", memory}, {"Eviction policy", get("maxmemory_policy")},
            {"Operations per second", get("instantaneous_ops_per_sec")},
            {"Cache hit rate", ServerFacts::hitRate(ServerFacts::number(get("keyspace_hits")), ServerFacts::number(get("keyspace_misses")))},
            {"Last snapshot", lastSave},
            {"Append-only file", get("aof_enabled") == "1" ? "On" : get("aof_enabled") == "0" ? "Off" : ""}});
        if (const auto clients = connection.call({"CLIENT", "LIST"}, true)) {
            overview.activity = ServerFacts::parseClients(std::string(bytes(*clients)));
            overview.note = "Connected clients. The connection DB Cowboy is using is included.";
        } else {
            overview.activity = ServerFacts::parseClients("");
            overview.note = "Listing clients needs the CLIENT LIST permission for this account.";
        }
        return overview;
    }

    // A sample of up to RedisMemory::sampleSize keys from SCAN, each measured with MEMORY USAGE and described by TYPE,
    // OBJECT ENCODING, OBJECT IDLETIME (OBJECT FREQ under an LFU policy) and PTTL, sent in batches so the sample costs
    // few round trips. Keys that vanish while being read are left out (README, Redis memory).
    RedisMemory::Sample memory(GCancellable* cancellation) const {
        Connection connection(*this, cancellation);
        RedisMemory::Sample sample;
        sample.info = ServerFacts::parseInfo(std::string(bytes(*connection.call({"INFO"}))));
        sample.lfu = sample.info.contains("maxmemory_policy") && sample.info["maxmemory_policy"].find("lfu") != std::string::npos;
        sample.databaseSize = integer(*connection.call({"DBSIZE"}));
        std::set<std::string> seen;
        std::vector<std::string> keys;
        std::string cursor = "0";
        int rounds = 0;
        do {
            const auto reply = connection.call({"SCAN", cursor, "COUNT", "1000"});
            const auto& page = scanResponse(*reply, cursor);
            for (size_t i = 0; i < page.elements; ++i) {
                const std::string key(bytes(*page.element[i]));
                if (keys.size() < RedisMemory::sampleSize && seen.insert(key).second) keys.push_back(key);
            }
        } while (cursor != "0" && keys.size() < RedisMemory::sampleSize && ++rounds < 200);
        const bool scanned = cursor == "0";
        for (size_t start = 0; start < keys.size(); start += 200) {
            if (cancellation && g_cancellable_is_cancelled(cancellation)) throw std::runtime_error("Redis read canceled.");
            std::vector<std::vector<std::string>> commands;
            const auto end = std::min(keys.size(), start + 200);
            for (size_t i = start; i < end; ++i) {
                const auto& key = keys[i];
                commands.push_back({"MEMORY", "USAGE", key, "SAMPLES", "5"});
                commands.push_back({"TYPE", key});
                commands.push_back({"OBJECT", "ENCODING", key});
                commands.push_back({"OBJECT", sample.lfu ? "FREQ" : "IDLETIME", key});
                commands.push_back({"PTTL", key});
            }
            const auto replies = connection.pipeline(commands);
            auto number = [](const Reply& reply) { return reply && reply->type == REDIS_REPLY_INTEGER ? static_cast<long long>(reply->integer) : -1LL; };
            auto text = [](const Reply& reply) {
                return reply && (reply->type == REDIS_REPLY_STRING || reply->type == REDIS_REPLY_STATUS) && reply->str ? std::string(reply->str, reply->len) : std::string{};
            };
            for (size_t i = start; i < end; ++i) {
                const auto at = (i - start) * 5;
                const auto usage = number(replies[at]);
                if (usage < 0) continue;
                const auto shown = display(keys[i]);
                const auto age = number(replies[at + 3]);
                sample.keys.push_back({shown, RedisMemory::prefixOf(shown), text(replies[at + 1]).empty() ? "none" : text(replies[at + 1]),
                    text(replies[at + 2]), usage, sample.lfu ? -1 : age, sample.lfu ? age : -1, number(replies[at + 4])});
            }
        }
        sample.complete = scanned && sample.keys.size() == keys.size();
        return sample;
    }

    // The loaded modules, Search indexes and the module keys in a sample of up to 2,000 keys (README, Redis modules).
    // FT._LIST and FT.INFO need their own permissions; without them the indexes say so.
    RedisModules::Reading modules(GCancellable* cancellation) const {
        Connection connection(*this, cancellation);
        RedisModules::Reading reading;
        const auto info = ServerFacts::parseInfo(std::string(bytes(*connection.call({"INFO", "server"}))));
        if (info.contains("redis_version")) reading.server = "Redis " + info.at("redis_version");
        reading.modules = RedisModules::parseModules(std::string(bytes(*connection.call({"INFO", "modules"}))));
        if (std::ranges::any_of(reading.modules, [](const auto& m) { return m.name == "search"; })) {
            if (const auto list = connection.call({"FT._LIST"}, true)) {
                std::vector<std::string> names;
                for (size_t i = 0; i < list->elements; ++i) names.push_back(raw(list->element[i]));
                std::ranges::sort(names);
                if (names.size() > 100) names.resize(100);
                reading.indexes.emplace();
                for (const auto& name : names) {
                    const auto details = connection.call({"FT.INFO", name}, true);
                    if (!details) { reading.indexes.reset(); break; }
                    RedisModules::SearchIndex index{name, "", "", 0, ""};
                    for (size_t i = 0; i + 1 < details->elements; i += 2) {
                        const auto field = raw(details->element[i]);
                        const auto value = details->element[i + 1];
                        if (field == "index_definition") {
                            for (const auto& [key, item] : pairs(value)) {
                                if (key == "key_type") index.on = item;
                                else if (key == "prefixes") index.prefixes = item.size() >= 2 ? item.substr(1, item.size() - 2) : item;
                            }
                        } else if (field == "attributes") {
                            for (size_t a = 0; a < value->elements; ++a) {
                                const auto parts = pairs(value->element[a]);
                                std::string attribute, type;
                                for (const auto& [key, item] : parts) { if (key == "attribute") attribute = item; else if (key == "type") type = item; }
                                index.fields += (index.fields.empty() ? "" : ", ") + attribute + " " + type;
                            }
                        } else if (field == "num_docs") index.documents = std::atoll(text(value).c_str());
                    }
                    reading.indexes->push_back(index);
                }
            }
            if (!reading.indexes) reading.indexNote = "Listing Search indexes needs the FT._LIST and FT.INFO permissions for this account.";
        } else reading.indexNote = "The Search module isn't loaded.";
        reading.databaseSize = integer(*connection.call({"DBSIZE"}));
        std::set<std::string> seen;
        std::vector<std::string> keys;
        std::string cursor = "0";
        int rounds = 0;
        do {
            const auto reply = connection.call({"SCAN", cursor, "COUNT", "1000"});
            const auto& page = scanResponse(*reply, cursor);
            for (size_t i = 0; i < page.elements; ++i) {
                const std::string key(bytes(*page.element[i]));
                if (keys.size() < RedisMemory::sampleSize && seen.insert(key).second) keys.push_back(key);
            }
        } while (cursor != "0" && keys.size() < RedisMemory::sampleSize && ++rounds < 200);
        reading.sampled = keys.size();
        std::vector<std::vector<std::string>> typeCommands;
        for (const auto& key : keys) typeCommands.push_back({"TYPE", key});
        const auto types = keys.empty() ? std::vector<Reply>{} : connection.pipeline(typeCommands);
        for (size_t i = 0; i < keys.size() && reading.keys.size() < 200; ++i) {
            const auto type = raw(types[i].get());
            if (!RedisModules::keyTypes().contains(type)) continue;
            std::string summary;
            if (const auto command = RedisModules::summaryCommand(type)) {
                const auto reply = connection.pipeline({{command->first, keys[i]}});
                if (reply[0] && reply[0]->type == REDIS_REPLY_ERROR) summary = "Summarising needs " + command->first + ".";
                else if (command->second.empty()) {
                    auto root = text(reply[0].get());
                    if (root.size() >= 2 && root.front() == '[') root = root.substr(1, root.size() - 2);
                    summary = "Root " + root;
                } else summary = RedisModules::summarize(pairs(reply[0].get()), command->second);
            }
            reading.keys.push_back({display(keys[i]), type, summary});
        }
        return reading;
    }

    static bool denied(const redisReply* reply) {
        if (!reply || reply->type != REDIS_REPLY_ERROR) return false;
        const std::string_view detail(reply->str, reply->len);
        return detail.starts_with("NOPERM") || detail.find("permission") != std::string_view::npos;
    }

    static bool failed(const redisReply* reply) { return reply && reply->type == REDIS_REPLY_ERROR; }

    // Search indexes with their fields and vector fields, and the vector sets among a sample of up to 2,000 keys
    // (README, Redis search). Vector set commands need their own permissions; without them the sets say so.
    RedisSearch::Reading searchTargets(GCancellable* cancellation) const {
        Connection connection(*this, cancellation);
        RedisSearch::Reading reading;
        const auto info = ServerFacts::parseInfo(std::string(bytes(*connection.call({"INFO", "server"}))));
        if (info.contains("redis_version")) reading.server = "Redis " + info.at("redis_version");
        const auto modules = RedisModules::parseModules(std::string(bytes(*connection.call({"INFO", "modules"}))));
        if (std::ranges::any_of(modules, [](const auto& m) { return m.name == "search"; })) {
            const auto list = std::move(connection.pipeline({{"FT._LIST"}})[0]);
            if (denied(list.get())) reading.indexNote = "Listing Search indexes needs the FT._LIST and FT.INFO permissions for this account.";
            else {
                if (failed(list.get())) throw std::runtime_error("Redis couldn't list its Search indexes.");
                std::vector<std::string> names;
                for (size_t i = 0; i < list->elements; ++i) names.push_back(raw(list->element[i]));
                std::ranges::sort(names);
                if (names.size() > 100) names.resize(100);
                for (const auto& name : names) {
                    const auto details = std::move(connection.pipeline({{"FT.INFO", name}})[0]);
                    if (denied(details.get())) {
                        reading.indexes.clear();
                        reading.indexNote = "Listing Search indexes needs the FT._LIST and FT.INFO permissions for this account.";
                        break;
                    }
                    if (failed(details.get())) continue;
                    RedisSearch::Index index{name, "", "", 0, "", {}};
                    for (size_t i = 0; i + 1 < details->elements; i += 2) {
                        const auto field = raw(details->element[i]);
                        const auto value = details->element[i + 1];
                        if (field == "index_definition") {
                            for (const auto& [key, item] : pairs(value)) {
                                if (key == "key_type") index.on = item;
                                else if (key == "prefixes") index.prefixes = item.size() >= 2 && item.front() == '[' ? item.substr(1, item.size() - 2) : item;
                            }
                        } else if (field == "attributes" && value->type == REDIS_REPLY_ARRAY) {
                            std::vector<std::vector<std::string>> attributes;
                            for (size_t a = 0; a < value->elements; ++a) {
                                std::vector<std::string> parts;
                                const auto item = value->element[a];
                                for (size_t p = 0; item && p < item->elements; ++p) parts.push_back(text(item->element[p]));
                                attributes.push_back(std::move(parts));
                            }
                            std::tie(index.fields, index.vectors) = RedisSearch::readAttributes(attributes);
                        } else if (field == "num_docs") index.documents = std::atoll(text(value).c_str());
                    }
                    reading.indexes.push_back(std::move(index));
                }
            }
        } else reading.indexNote = "The Search module isn't loaded, so this server has no Search indexes.";
        std::set<std::string> seen;
        std::vector<std::string> keys;
        std::string cursor = "0";
        int rounds = 0;
        do {
            const auto reply = connection.call({"SCAN", cursor, "COUNT", "1000"});
            const auto& page = scanResponse(*reply, cursor);
            for (size_t i = 0; i < page.elements; ++i) {
                const std::string key(bytes(*page.element[i]));
                if (keys.size() < RedisMemory::sampleSize && seen.insert(key).second) keys.push_back(key);
            }
        } while (cursor != "0" && keys.size() < RedisMemory::sampleSize && ++rounds < 200);
        reading.sampled = keys.size();
        std::vector<std::vector<std::string>> typeCommands;
        for (const auto& key : keys) typeCommands.push_back({"TYPE", key});
        const auto types = keys.empty() ? std::vector<Reply>{} : connection.pipeline(typeCommands);
        for (size_t i = 0; i < keys.size() && reading.sets.size() < 100; ++i) {
            if (raw(types[i].get()) != "vectorset") continue;
            const auto replies = connection.pipeline({{"VCARD", keys[i]}, {"VDIM", keys[i]}, {"VINFO", keys[i]}});
            if (std::ranges::any_of(replies, [](const auto& r) { return denied(r.get()); })) {
                reading.sets.clear();
                reading.setNote = "Reading vector sets needs the VCARD, VDIM, VINFO and VSIM permissions for this account.";
                break;
            }
            if (std::ranges::any_of(replies, [](const auto& r) { return failed(r.get()); })) throw std::runtime_error("Redis couldn't describe the vector set " + display(keys[i]) + ".");
            std::string quantization;
            for (const auto& [name, value] : pairs(replies[2].get())) if (name == "quant-type") quantization = value;
            reading.sets.push_back({display(keys[i]), integer(*replies[0]), integer(*replies[1]), quantization, keys[i]});
        }
        std::ranges::sort(reading.sets, {}, &RedisSearch::VectorSet::key);
        return reading;
    }

    // FT.SEARCH on a Search index (README, Redis search). Text is a Search query ranked by relevance; a vector in
    // brackets finds the nearest documents by the index's first VECTOR field, closest first.
    SearchHits::Search searchIndex(const RedisSearch::Index& index, const std::string& input, int limit, GCancellable* cancellation) const {
        const auto first = input.find_first_not_of(" \t\r\n"), last = input.find_last_not_of(" \t\r\n");
        const auto query = first == std::string::npos ? "" : input.substr(first, last - first + 1);
        if (query.empty()) throw std::invalid_argument("Enter a Search query, or a vector like [0.1, 0.2].");
        limit = std::clamp(limit, 1, 100);
        const bool vector = query.front() == '[';
        const RedisSearch::VectorField* field = nullptr;
        std::vector<std::string> command;
        if (vector) {
            if (index.vectors.empty()) throw std::invalid_argument(index.name + " has no vector field; search it with words instead.");
            field = &index.vectors.front();
            command = {"FT.SEARCH", index.name, RedisSearch::knn(*field, limit), "PARAMS", "2", "vector", RedisSearch::blob(*field, SearchHits::parseVector(query)),
                "SORTBY", "__distance", "ASC", "LIMIT", "0", std::to_string(limit), "DIALECT", "2"};
        } else command = {"FT.SEARCH", index.name, query, "WITHSCORES", "LIMIT", "0", std::to_string(limit), "DIALECT", "2"};
        // Search indexes cover database 0, and FT.SEARCH run from another database looks its documents up there,
        // misses them and leaves the index returning them without fields afterwards. So it always runs on a connection
        // of its own that never leaves database 0.
        auto indexed = *this;
        indexed.database = "0";
        Connection connection(indexed, cancellation);
        const auto started = g_get_monotonic_time();
        const auto reply = std::move(connection.pipeline({command})[0]);
        if (denied(reply.get())) throw std::runtime_error("Redis declined the read. Check the account’s permissions and database number.");
        if (failed(reply.get())) throw std::invalid_argument("Redis couldn't run that search: " + std::string(reply->str, reply->len));
        std::set<std::string> hidden;
        for (const auto& v : index.vectors) hidden.insert(v.name);
        SearchHits::Search search{vector ? "Vector" : "Text", index.name, query, vector ? RedisSearch::measure(field->metric) : "relevance", vector, {}, 0};
        const auto& items = array(*reply);
        for (size_t i = 1; i < items.elements;) {
            SearchHits::Hit hit;
            hit.label = hit.key = display(raw(items.element[i++]));
            if (!vector && i < items.elements) hit.score = g_ascii_strtod(text(items.element[i++]).c_str(), nullptr);
            if (i < items.elements && items.element[i]->type == REDIS_REPLY_ARRAY) {
                for (const auto& [name, value] : pairs(items.element[i++])) {
                    if (name == "__distance") hit.score = g_ascii_strtod(value.c_str(), nullptr);
                    else if (!hidden.contains(name)) hit.fields.emplace_back(name, SearchHits::clip(value, 160));
                }
            }
            search.hits.push_back(std::move(hit));
        }
        search.milliseconds = SearchHits::since(started);
        return search;
    }

    // VSIM on a vector set (README, Redis search): the elements most similar to a vector in brackets, or to one of the
    // set's own elements by name, with their attributes when they have any.
    SearchHits::Search searchVectorSet(const RedisSearch::VectorSet& set, const std::string& input, int limit, GCancellable* cancellation) const {
        const auto first = input.find_first_not_of(" \t\r\n"), last = input.find_last_not_of(" \t\r\n");
        const auto query = first == std::string::npos ? "" : input.substr(first, last - first + 1);
        if (query.empty()) throw std::invalid_argument("Enter a vector like [0.1, 0.2], or the name of an element in the set.");
        limit = std::clamp(limit, 1, 100);
        std::vector<std::string> command{"VSIM", set.raw};
        if (query.front() == '[') {
            const auto values = SearchHits::parseVector(query);
            if (set.dimensions > 0 && static_cast<long long>(values.size()) != set.dimensions)
                throw std::invalid_argument(set.key + " holds vectors of " + std::to_string(set.dimensions) + " numbers; this one has " + std::to_string(values.size()) + ".");
            command.insert(command.end(), {"VALUES", std::to_string(values.size())});
            for (const auto value : values) command.push_back(SearchHits::roundTrip(value));
        } else command.insert(command.end(), {"ELE", query});
        command.insert(command.end(), {"WITHSCORES", "COUNT", std::to_string(limit)});
        Connection connection(*this, cancellation);
        const auto started = g_get_monotonic_time();
        const auto reply = std::move(connection.pipeline({command})[0]);
        if (denied(reply.get())) throw std::runtime_error("Redis declined the read. Check the account’s permissions and database number.");
        if (failed(reply.get())) throw std::invalid_argument("Redis couldn't run that search: " + std::string(reply->str, reply->len));
        SearchHits::Search search{"Vector", set.key, query, "similarity", false, {}, 0};
        const auto elements = pairs(reply.get());
        std::vector<std::vector<std::string>> lookups;
        for (size_t i = 0; i < reply->elements; i += 2) lookups.push_back({"VGETATTR", set.raw, raw(reply->element[i])});
        const auto attributes = lookups.empty() ? std::vector<Reply>{} : connection.pipeline(lookups);
        for (size_t i = 0; i < elements.size(); ++i) {
            SearchHits::Hit hit;
            hit.label = hit.key = elements[i].first;
            hit.score = g_ascii_strtod(elements[i].second.c_str(), nullptr);
            if (i < attributes.size() && attributes[i] && !failed(attributes[i].get()) && attributes[i]->type != REDIS_REPLY_NIL)
                hit.fields.emplace_back("attributes", text(attributes[i].get()));
            search.hits.push_back(std::move(hit));
        }
        search.milliseconds = SearchHits::since(started);
        return search;
    }

    KeyPage scan(std::string_view pattern, std::string_view cursor, GCancellable* cancellation, bool verifyStandalone = false) const {
        if (!validCursor(cursor)) throw std::invalid_argument("The Redis scan cursor is invalid.");
        Connection connection(*this, cancellation, verifyStandalone);
        const auto reply = connection.call({"SCAN", cursor, "MATCH", scanPattern(pattern), "COUNT", "100"});
        KeyPage result;
        const auto& page = scanResponse(*reply, result.cursor);
        result.limited = page.elements > entryLimit;
        for (size_t i = 0; i < std::min(entryLimit, page.elements); ++i) result.keys.emplace_back(bytes(*page.element[i]));
        return result;
    }

    Inspection inspect(std::string_view key, std::string_view pattern, std::string_view cursor, GCancellable* cancellation) const {
        Connection connection(*this, cancellation);
        const Inspection missing{"none", "0"};
        for (int attempt = 0; attempt < 2; ++attempt) {
            const std::string type(bytes(*connection.call({"TYPE", key})));
            if (type == "none") return missing;
            Inspection preview;
            try { preview = readEntries(connection, key, type, pattern, attempt == 0 ? cursor : "0"); }
            catch (const WrongType&) { continue; }
            const std::string observedType(bytes(*connection.call({"TYPE", key})));
            if (observedType == "none") return missing;
            if (observedType != type) continue;
            preview.ttl = integer(*connection.call({"PTTL", key}));
            if (preview.ttl == -2) return missing;
            return preview;
        }
        throw std::runtime_error("The Redis key changed while it was being read. Refresh the key.");
    }

private:
    static Inspection readEntries(Connection& connection, std::string_view key, const std::string& type,
                                  std::string_view pattern, std::string_view cursor) {
        Inspection result;
        result.cursor = "0";
        result.type = type;
        const auto continuation = entryContinuation(result.type, cursor);
        if (result.type == "hash" || result.type == "set") {
            const bool hash = result.type == "hash";
            result.count = integer(*connection.call({hash ? "HLEN" : "SCARD", key}));
            auto values = hash ? connection.call({hashScan, key, continuation, "MATCH", scanPattern(pattern), "COUNT", scanCount})
                : connection.call({"SSCAN", key, continuation, "COUNT", "100"});
            entries(result, scanResponse(*values, result.cursor), hash);
            if (result.cursor != "0") result.cursor = result.type + ':' + result.cursor;
            return result;
        }
        if (result.type == "string") {
            result.count = integer(*connection.call({"STRLEN", key}));
            auto content = connection.call({"GETRANGE", key, "0", "4095"});
            result.entries.push_back({"Value", display(bytes(*content))});
            result.limited = result.count > 4096;
        } else if (result.type == "list" || result.type == "zset") {
            int64_t offset;
            const auto parsed = std::from_chars(continuation.data(), continuation.data() + continuation.size(), offset);
            if (parsed.ec != std::errc{} || offset > std::numeric_limits<int64_t>::max() - entryPageSize)
                throw std::invalid_argument("The Redis entry offset is invalid.");
            const bool sorted = result.type == "zset";
            result.count = integer(*connection.call({sorted ? "ZCARD" : "LLEN", key}));
            const auto first = std::to_string(offset), last = std::to_string(offset + entryPageSize - 1);
            auto values = sorted ? connection.call({"ZRANGE", key, first, last, "WITHSCORES"}) : connection.call({"LRANGE", key, first, last});
            entries(result, *values, sorted, offset);
            const auto displayed = static_cast<int64_t>(result.entries.size());
            if (displayed > 0 && result.count - offset > displayed)
                result.cursor = result.type + ':' + std::to_string(offset + displayed);
        } else if (result.type == "stream") {
            result.count = integer(*connection.call({"XLEN", key}));
            const auto first = continuation == "0" ? std::string_view("-") : continuation;
            const auto count = std::to_string(entryPageSize + 1);
            auto values = connection.call({"XRANGE", key, first, "+", "COUNT", count});
            for (size_t i = 0; i < std::min<size_t>(entryPageSize, array(*values).elements); ++i) {
                const auto& message = array(*values->element[i]);
                if (message.elements != 2) throw std::runtime_error("Redis returned an incomplete stream entry.");
                const auto& fields = array(*message.element[1]);
                if (fields.elements % 2 != 0) throw std::runtime_error("Redis returned an incomplete stream field.");
                std::string preview;
                for (size_t index = 0; index + 1 < std::min<size_t>(fields.elements, 16); index += 2) {
                    if (index != 0) preview += " · ";
                    preview += display(bytes(*fields.element[index])) + " = " + display(bytes(*fields.element[index + 1]));
                }
                result.entries.push_back({display(bytes(*message.element[0])), std::move(preview)});
                result.limited = result.limited || fields.elements > 16;
            }
            if (values->elements > entryPageSize) {
                const auto& unread = array(*values->element[entryPageSize]);
                if (unread.elements != 2) throw std::runtime_error("Redis returned an incomplete stream entry.");
                result.cursor = "stream:" + display(bytes(*unread.element[0]));
            }
        } else if (result.type == "ReJSON-RL") {
            // A JSON document, one entry per leaf by its path.
            const auto document = raw(connection.call({"JSON.GET", key, "$"}).get());
            auto [leaves, cut] = RedisModules::flattenJson(document.empty() ? "null" : document, entryLimit);
            result.count = static_cast<int64_t>(leaves.size());
            for (auto& [path, value] : leaves) result.entries.push_back({std::move(path), std::move(value)});
            result.limited = cut;
        } else if (result.type == "TSDB-TYPE") {
            // A time series: its newest samples, newest first.
            for (const auto& [name, value] : pairs(connection.call({"TS.INFO", key}).get())) if (name == "totalSamples") result.count = std::atoll(value.c_str());
            const auto points = connection.call({"TS.REVRANGE", key, "-", "+", "COUNT", std::to_string(entryPageSize)});
            for (size_t i = 0; i < points->elements; ++i) {
                const auto* point = points->element[i];
                std::string stamp;
                if (point->elements > 0) {
                    const auto ms = std::atoll(text(point->element[0]).c_str());
                    std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> when(g_date_time_new_from_unix_utc(ms / 1000), g_date_time_unref);
                    std::unique_ptr<char, decltype(&g_free)> formatted(when ? g_date_time_format(when.get(), "%Y-%m-%d %H:%M:%S") : g_strdup(""), g_free);
                    char milliseconds[8];
                    g_snprintf(milliseconds, sizeof milliseconds, ".%03lldZ", ms % 1000);
                    stamp = std::string(formatted.get()) + milliseconds;
                }
                result.entries.push_back({stamp, point->elements > 1 ? text(point->element[1]) : ""});
            }
            result.limited = result.count > static_cast<int64_t>(result.entries.size());
        } else if (result.type == "TopK-TYPE") {
            for (auto& [name, value] : pairs(connection.call({"TOPK.LIST", key, "WITHCOUNT"}).get())) result.entries.push_back({name, value});
            result.count = static_cast<int64_t>(result.entries.size());
        } else if (const auto summary = RedisModules::summaryCommand(result.type); summary && !summary->second.empty()) {
            // Other module types show their INFO reply.
            for (auto& [name, value] : pairs(connection.call({summary->first, key}).get())) result.entries.push_back({name, value});
        }
        return result;
    }
};
