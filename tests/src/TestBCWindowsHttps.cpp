// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#if defined(_WIN32) && !defined(BC_UWP)
#include "braincloud/internal/nix/cURLLoader.h"
#include "gtest/gtest.h"
#include <memory>
#include <string>

// This check needs no server credentials. A successful HTTPS request alone
// could hide a regression to Schannel on a newer Windows build agent.
TEST(TestBCWindowsHttps, usesOpenSslCurl)
{
    std::unique_ptr<BrainCloud::URLLoader> loader(BrainCloud::URLLoader::create());
    ASSERT_TRUE(dynamic_cast<BrainCloud::cURLLoader*>(loader.get()) != nullptr);

    const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
    ASSERT_TRUE(info != nullptr);
    ASSERT_TRUE(info->ssl_version != nullptr);
    EXPECT_EQ(0u, std::string(info->ssl_version).find("OpenSSL/")) << info->ssl_version;
}
#endif
