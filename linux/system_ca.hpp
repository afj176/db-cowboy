#pragma once

#include <glib.h>

// The system CA bundle lives in a different place on each distribution family. Probe the well-known
// locations once (honouring SSL_CERT_FILE first) so verified TLS works beyond Debian and Ubuntu.
inline const char* systemCABundle() {
    static const char* const bundle = [] () -> const char* {
        if (const auto configured = g_getenv("SSL_CERT_FILE"); configured && *configured &&
            g_file_test(configured, G_FILE_TEST_IS_REGULAR))
            return configured;
        static const char* const candidates[] = {
            "/etc/ssl/certs/ca-certificates.crt",                // Debian, Ubuntu, Arch, Gentoo
            "/etc/pki/tls/certs/ca-bundle.crt",                  // Fedora, RHEL, CentOS
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", // Fedora, RHEL (extracted)
            "/etc/ssl/ca-bundle.pem",                            // openSUSE
            "/etc/ssl/cert.pem",                                 // Alpine, Void
        };
        for (const auto path : candidates)
            if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) return path;
        return nullptr;
    }();
    return bundle;
}
