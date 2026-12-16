// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#pragma once

#include <string>

typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_st SSL;

namespace BrainCloud
{
    namespace TlsTrust
    {
        // Adds the OS trusted root certificates to ctx, so OpenSSL verifies the server like the platform does.
        void addSystemRoots(SSL_CTX* ctx);

        // The distro's CA bundle file (SSL_CERT_FILE first), or empty when none is found. Linux only.
        std::string systemCaBundle();

        // Negotiated protocol and key exchange group, e.g. "TLSv1.3 X25519MLKEM768".
        std::string describe(const SSL* ssl);
    }
}
