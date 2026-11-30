#pragma once

#include "engine_uri.hpp"
#include "server_overview.hpp"

#include <gio/gio.h>
#include <hiredis/hiredis.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <limits>
#include <memory>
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
        }
        return result;
    }
};
