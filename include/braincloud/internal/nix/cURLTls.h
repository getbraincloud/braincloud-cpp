// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#pragma once

#include "curl/curl.h"
#include "braincloud/internal/TlsTrust.h"

#include <cstdlib>
#include <string>
#include <sys/stat.h>

namespace BrainCloud
{
    // Certificate verification stays on; only BC_SSL_ALLOW_SELFSIGNED builds let SSL_DISABLED turn it off.
    inline void configureCurlTls(CURL* curl)
    {
#if defined(_WIN32)
        // Use Windows trust anchors without delegating TLS negotiation to Schannel.
        curl_easy_setopt(curl, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_NATIVE_CA));
#else
        // A static curl can carry its build machine's CA path; fall back to the distro bundle when it's missing.
        static const std::string caBundle = []() {
            const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
            struct stat st;
            if (info && info->cainfo && stat(info->cainfo, &st) == 0)
                return std::string();
            return TlsTrust::systemCaBundle();
        }();
        if (!caBundle.empty())
            curl_easy_setopt(curl, CURLOPT_CAINFO, caBundle.c_str());
#endif

#if defined(BC_SSL_ALLOW_SELFSIGNED)
        if (std::getenv("SSL_DISABLED"))
        {
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, (long)0);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, (long)0);
        }
#endif
    }
}
