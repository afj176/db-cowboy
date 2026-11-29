#pragma once

// Password splitting for saved engine connections (docs/engine-connections.md). The engine workspaces parse their
// URIs with GUri (Redis, MySQL/MariaDB, ArangoDB, CQL); these helpers use the same parser in encoded mode, so the
// stored address is exactly what the workspace would connect to, minus the secret.

#include <glib.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

struct SplitAddress {
    std::string address, password;
    bool operator==(const SplitAddress&) const = default;
};

namespace EngineUri {

inline constexpr auto flags = static_cast<GUriFlags>(G_URI_FLAGS_HAS_PASSWORD | G_URI_FLAGS_ENCODED);
using Uri = std::unique_ptr<GUri, decltype(&g_uri_unref)>;
using Text = std::unique_ptr<char, decltype(&g_free)>;

inline Uri parse(const std::string& address) {
    Uri uri(g_uri_parse(address.c_str(), flags, nullptr), g_uri_unref);
    if (!uri || address.find('\0') != std::string::npos) throw std::invalid_argument("Check the connection URI.");
    return uri;
}

inline std::string join(GUri* uri, const char* user, const char* password) {
    Text joined(g_uri_join_with_user(flags, g_uri_get_scheme(uri), user, password, g_uri_get_auth_params(uri), g_uri_get_host(uri),
        g_uri_get_port(uri), g_uri_get_path(uri), g_uri_get_query(uri), g_uri_get_fragment(uri)), g_free);
    return joined.get();
}

// "redis://user:secret@host:6379/0" -> {"redis://user@host:6379/0", "secret"}. A URI without a password is unchanged.
inline SplitAddress split(const std::string& address) {
    auto uri = parse(address);
    const auto encoded = g_uri_get_password(uri.get());
    if (!encoded) return {address, {}};
    Text password(g_uri_unescape_string(encoded, nullptr), g_free);
    if (!password) throw std::invalid_argument("The password in this URI is not valid percent-encoding.");
    // Keep an empty user ("redis://:secret@host") as "redis://@host" so the address still says it signs in.
    const auto user = g_uri_get_user(uri.get());
    return {join(uri.get(), user ? user : "", nullptr), password.get()};
}

inline bool signsIn(const std::string& address) {
    return g_uri_get_user(parse(address).get()) != nullptr;
}

inline std::string withPassword(const std::string& address, const std::string& password) {
    if (password.empty()) return address;
    auto uri = parse(address);
    Text encoded(g_uri_escape_string(password.c_str(), nullptr, false), g_free);
    const auto user = g_uri_get_user(uri.get());
    return join(uri.get(), user ? user : "", encoded.get());
}

}  // namespace EngineUri
