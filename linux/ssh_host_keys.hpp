#pragma once

// Settles an SSH bastion's host key before DB Cowboy sends any credential (docs/engine-connections.md):
// a key in the user's ~/.ssh/known_hosts is trusted as is; otherwise the key is fetched without
// authenticating and its fingerprint is shown to the user before it is recorded.

#include <gio/gio.h>

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

struct SshHostKey {
    std::string type, key;

    // The line DB Cowboy keeps in its private known_hosts file (OpenSSH runs with HostKeyAlias=dbcowboy).
    std::string recorded() const { return "dbcowboy " + type + " " + key; }
    std::string publicKey() const { return type + " " + key; }
    bool operator==(const SshHostKey&) const = default;
};

struct SshFingerprint {
    std::string type, hash;  // "ED25519", "SHA256:…"
    std::string display() const { return type + " " + hash; }
};

struct SshHostKeyProbe {
    SshHostKey key;
    bool listedByUser = false;  // Found in ~/.ssh/known_hosts: trust without asking.
    SshFingerprint fingerprint;
};

namespace SshHostKeys {

inline bool keyToken(std::string_view value, std::string_view allowed) {
    return !value.empty() && value.find_first_not_of(allowed) == std::string_view::npos;
}

// The name OpenSSH files a host under in known_hosts: plain for port 22, "[host]:port" otherwise.
inline std::string knownHostsName(const std::string& host, int port) {
    return port == 22 ? host : "[" + host + "]:" + std::to_string(port);
}

inline int preference(std::string_view type) {
    constexpr std::array<std::string_view, 6> order{
        "ssh-ed25519", "ecdsa-sha2-nistp256", "ecdsa-sha2-nistp384", "ecdsa-sha2-nistp521", "rsa-sha2-512", "ssh-rsa"};
    for (size_t i = 0; i < order.size(); ++i) if (type == order[i]) return static_cast<int>(i);
    return static_cast<int>(order.size());
}

// Parses known_hosts-format text (ssh-keygen -F or ssh-keyscan output) and returns the strongest plain host key.
// Comments, markers (@revoked, @cert-authority) and malformed lines are ignored.
inline std::optional<SshHostKey> preferredKey(std::string_view text) {
    std::optional<SshHostKey> best;
    std::istringstream lines{std::string(text)};
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream fields(line);
        std::string host, type, key;
        if (!(fields >> host >> type >> key) || host.starts_with('#') || host.starts_with('@')) continue;
        if (!keyToken(type, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789@.-") ||
            !keyToken(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") ||
            type.find("cert") != std::string::npos) continue;
        SshHostKey candidate{type, key};
        if (!best || preference(type) < preference(best->type)) best = std::move(candidate);
    }
    return best;
}

// Parses `ssh-keygen -lf -` output: "256 SHA256:abc… comment (ED25519)".
inline std::optional<SshFingerprint> parseFingerprint(std::string_view output) {
    std::string line(output.substr(0, output.find('\n')));
    std::istringstream fields(line);
    std::string bits, hash;
    if (!(fields >> bits >> hash) || !hash.starts_with("SHA256:") || hash.size() < 8) return std::nullopt;
    const auto open = line.rfind('('), close = line.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close <= open + 1 || close + 1 != line.size()) return std::nullopt;
    auto type = line.substr(open + 1, close - open - 1);
    if (!keyToken(type, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-")) return std::nullopt;
    return SshFingerprint{std::move(type), std::move(hash)};
}

struct Output { std::string out, err; bool exited = false; int status = -1; };

inline Output run(const std::vector<std::string>& args, const std::string& input = {}) {
    std::vector<const char*> argv;
    for (const auto& arg : args) argv.push_back(arg.c_str());
    argv.push_back(nullptr);
    GError* error = nullptr;
    const auto flags = static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
        G_SUBPROCESS_FLAGS_STDERR_PIPE);
    std::unique_ptr<GSubprocess, decltype(&g_object_unref)> process(g_subprocess_newv(argv.data(), flags, &error), g_object_unref);
    if (!process) {
        std::string message = error ? error->message : "unknown error";
        g_clear_error(&error);
        throw std::runtime_error("Could not start " + args.front() + ". Verify that OpenSSH is installed. " + message);
    }
    char *out = nullptr, *err = nullptr;
    const bool done = g_subprocess_communicate_utf8(process.get(), input.empty() ? nullptr : input.c_str(), nullptr, &out, &err, &error);
    Output result{out ? out : "", err ? err : ""};
    g_free(out);
    g_free(err);
    if (!done) {
        std::string message = error ? error->message : "unknown error";
        g_clear_error(&error);
        throw std::runtime_error("OpenSSH did not finish: " + message);
    }
    result.exited = g_subprocess_get_if_exited(process.get());
    result.status = result.exited ? g_subprocess_get_exit_status(process.get()) : -1;
    return result;
}

inline SshFingerprint fingerprint(const SshHostKey& key) {
    const auto output = run({"/usr/bin/ssh-keygen", "-lf", "-"}, key.publicKey() + "\n");
    auto parsed = output.exited && output.status == 0 ? parseFingerprint(output.out) : std::nullopt;
    if (!parsed) throw std::runtime_error("Could not compute the SSH host key fingerprint.");
    return *parsed;
}

// Step 2: the user's own known_hosts already vouches for this server.
inline std::optional<SshHostKey> fromUserKnownHosts(const std::string& host, int port,
                                                    std::filesystem::path file = {}) {
    if (file.empty()) file = std::filesystem::path(g_get_home_dir()) / ".ssh" / "known_hosts";
    std::error_code missing;
    if (!std::filesystem::is_regular_file(file, missing)) return std::nullopt;
    const auto output = run({"/usr/bin/ssh-keygen", "-F", knownHostsName(host, port), "-f", file.string()});
    if (!output.exited || output.status != 0) return std::nullopt;
    return preferredKey(output.out);
}

// Step 3: fetch the key without authenticating.
inline SshHostKey scan(const std::string& host, int port) {
    const auto output = run({"/usr/bin/ssh-keyscan", "-p", std::to_string(port), "-T", "5", host});
    auto key = preferredKey(output.out);
    if (!key) throw std::runtime_error("Could not read the SSH server's host key from " + knownHostsName(host, port) +
        ". Check the bastion address and port.");
    return *key;
}

// Runs on a worker thread. Never sends a credential.
inline SshHostKeyProbe probe(const std::string& host, int port) {
    if (host.starts_with('-') || !keyToken(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-%") ||
        port < 1 || port > 65535)
        throw std::runtime_error("Enter a valid SSH host and port.");
    if (auto known = fromUserKnownHosts(host, port)) return {*known, true, fingerprint(*known)};
    auto scanned = scan(host, port);
    return {scanned, false, fingerprint(scanned)};
}

}  // namespace SshHostKeys
