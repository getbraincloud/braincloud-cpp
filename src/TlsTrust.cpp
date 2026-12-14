// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "braincloud/internal/TlsTrust.h"

// wincrypt.h defines X509_NAME and friends; OpenSSL's headers undo that, so they come after.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")
#endif

#include <openssl/err.h>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <cstdlib>
#include <iostream>
#include <sys/stat.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <Security/Security.h>
#endif
#endif

#if defined(__ANDROID__)
#include <openssl/pem.h>
#include <cstdio>
#include <dirent.h>
#include <string>
#endif

namespace BrainCloud
{
    namespace TlsTrust
    {
        static bool addDer(X509_STORE* store, const unsigned char* der, long len)
        {
            X509* cert = d2i_X509(NULL, &der, len);
            if (!cert) return false;
            // A duplicate of a root already in the store isn't an error.
            bool added = X509_STORE_add_cert(store, cert) == 1;
            X509_free(cert);
            ERR_clear_error();
            return added;
        }

#if defined(_WIN32)
        static int addWindowsRoots(SSL_CTX* ctx)
        {
            // OpenSSL 3.2+ reads the Windows ROOT store directly.
#if OPENSSL_VERSION_NUMBER >= 0x30200000L
            if (SSL_CTX_load_verify_store(ctx, "org.openssl.winstore:") == 1)
                return -1;
            ERR_clear_error();
#endif

            HCERTSTORE hStore = CertOpenSystemStoreW(0, L"ROOT");
            if (!hStore) return 0;
            X509_STORE* store = SSL_CTX_get_cert_store(ctx);
            int count = 0;
            PCCERT_CONTEXT pCert = NULL;
            while ((pCert = CertEnumCertificatesInStore(hStore, pCert)) != NULL)
            {
                if (addDer(store, pCert->pbCertEncoded, (long)pCert->cbCertEncoded)) ++count;
            }
            CertCloseStore(hStore, 0);
            return count;
        }
#endif

#if defined(__APPLE__) && TARGET_OS_OSX
        // A root in the admin/user trust settings counts only if it's trusted for TLS and not denied.
        static bool trustedForTls(SecCertificateRef cert, SecTrustSettingsDomain domain)
        {
            CFArrayRef settings = NULL;
            if (SecTrustSettingsCopyTrustSettings(cert, domain, &settings) != errSecSuccess || !settings)
                return false;

            // No entries means "always trust".
            bool trusted = CFArrayGetCount(settings) == 0;
            for (CFIndex i = 0; i < CFArrayGetCount(settings); ++i)
            {
                CFDictionaryRef entry = (CFDictionaryRef)CFArrayGetValueAtIndex(settings, i);

                SecPolicyRef policy = (SecPolicyRef)CFDictionaryGetValue(entry, kSecTrustSettingsPolicy);
                if (policy)
                {
                    CFDictionaryRef props = SecPolicyCopyProperties(policy);
                    bool isSsl = props && CFEqual(CFDictionaryGetValue(props, kSecPolicyOid), kSecPolicyAppleSSL);
                    if (props) CFRelease(props);
                    if (!isSsl) continue;
                }

                SInt32 result = kSecTrustSettingsResultTrustRoot;
                CFNumberRef resultRef = (CFNumberRef)CFDictionaryGetValue(entry, kSecTrustSettingsResult);
                if (resultRef) CFNumberGetValue(resultRef, kCFNumberSInt32Type, &result);

                if (result == kSecTrustSettingsResultDeny)
                {
                    trusted = false;
                    break;
                }
                if (result == kSecTrustSettingsResultTrustRoot || result == kSecTrustSettingsResultTrustAsRoot)
                    trusted = true;
            }
            CFRelease(settings);
            return trusted;
        }

        static int addCerts(X509_STORE* store, CFArrayRef certs, SecTrustSettingsDomain* domain)
        {
            int count = 0;
            for (CFIndex i = 0; i < CFArrayGetCount(certs); ++i)
            {
                SecCertificateRef cert = (SecCertificateRef)CFArrayGetValueAtIndex(certs, i);
                if (domain && !trustedForTls(cert, *domain)) continue;
                CFDataRef der = SecCertificateCopyData(cert);
                if (!der) continue;
                if (addDer(store, CFDataGetBytePtr(der), (long)CFDataGetLength(der))) ++count;
                CFRelease(der);
            }
            return count;
        }

        static int addMacRoots(SSL_CTX* ctx)
        {
            X509_STORE* store = SSL_CTX_get_cert_store(ctx);
            int count = 0;

            CFArrayRef anchors = NULL;
            if (SecTrustCopyAnchorCertificates(&anchors) == errSecSuccess && anchors)
            {
                count += addCerts(store, anchors, NULL);
                CFRelease(anchors);
            }

            // Roots added by an admin or MDM (corporate CAs) and by the user.
            SecTrustSettingsDomain domains[] = { kSecTrustSettingsDomainAdmin, kSecTrustSettingsDomainUser };
            for (SecTrustSettingsDomain& domain : domains)
            {
                CFArrayRef certs = NULL;
                if (SecTrustSettingsCopyCertificates(domain, &certs) == errSecSuccess && certs)
                {
                    count += addCerts(store, certs, &domain);
                    CFRelease(certs);
                }
            }
            return count;
        }
#endif

#if defined(__ANDROID__)
        // Loads each file rather than using it as a CApath: Android names them by OpenSSL's old subject hash.
        static int addAndroidRoots(SSL_CTX* ctx)
        {
            // Android 14+ updates roots through the Conscrypt APEX; older versions only have /system.
            static const char* const dirs[] = {
                "/apex/com.android.conscrypt/cacerts",
                "/system/etc/security/cacerts",
            };
            X509_STORE* store = SSL_CTX_get_cert_store(ctx);
            for (const char* dir : dirs)
            {
                DIR* d = opendir(dir);
                if (!d) continue;
                int count = 0;
                while (struct dirent* entry = readdir(d))
                {
                    if (entry->d_name[0] == '.') continue;
                    std::string path = std::string(dir) + "/" + entry->d_name;
                    FILE* f = std::fopen(path.c_str(), "r");
                    if (!f) continue;
                    X509* cert = PEM_read_X509(f, NULL, NULL, NULL);
                    std::fclose(f);
                    if (!cert) continue;
                    if (X509_STORE_add_cert(store, cert) == 1) ++count;
                    X509_free(cert);
                }
                closedir(d);
                ERR_clear_error();
                if (count > 0) return count;
            }
            return 0;
        }
#endif

#if defined(__linux__) && !defined(__ANDROID__)
        static bool isFile(const char* path)
        {
            struct stat st;
            return path && *path && stat(path, &st) == 0 && (st.st_mode & S_IFREG);
        }
#endif

        std::string systemCaBundle()
        {
#if defined(__linux__) && !defined(__ANDROID__)
            const char* env = std::getenv("SSL_CERT_FILE");
            if (isFile(env)) return env;

            static const char* const bundles[] = {
                "/etc/ssl/certs/ca-certificates.crt",                // Debian, Ubuntu, Arch, Gentoo
                "/etc/pki/tls/certs/ca-bundle.crt",                  // Fedora, RHEL
                "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", // CentOS, RHEL 7+
                "/etc/ssl/ca-bundle.pem",                            // openSUSE
                "/etc/pki/tls/cacert.pem",                           // OpenELEC
                "/etc/ssl/cert.pem",                                 // Alpine
            };
            for (const char* bundle : bundles)
            {
                if (isFile(bundle)) return bundle;
            }
#endif
            return "";
        }

        void addSystemRoots(SSL_CTX* ctx)
        {
            if (!ctx) return;
            int count = 0;
#if defined(_WIN32)
            count = addWindowsRoots(ctx);
#elif defined(__APPLE__) && TARGET_OS_OSX
            count = addMacRoots(ctx);
#elif defined(__ANDROID__)
            count = addAndroidRoots(ctx);
#elif defined(__linux__)
            std::string bundle = systemCaBundle();
            if (!bundle.empty())
            {
                count = SSL_CTX_load_verify_locations(ctx, bundle.c_str(), NULL) == 1 ? -1 : 0;
                ERR_clear_error();
            }
#else
            // No system store to read here (e.g. iOS CMake builds); OpenSSL's default paths are the build machine's.
            if (SSL_CTX_set_default_verify_paths(ctx) != 1) ERR_clear_error();
#endif
            if (count == 0)
                std::cout << "TLS: no system root certificates found; secure connections will fail to verify" << std::endl;
        }

        std::string describe(const SSL* ssl)
        {
            if (!ssl) return "";
            std::string result = SSL_get_version(ssl);
#if OPENSSL_VERSION_NUMBER >= 0x30200000L
            const char* group = SSL_get0_group_name(const_cast<SSL*>(ssl));
            if (group)
            {
                result += " ";
                result += group;
            }
#endif
            return result;
        }
    }
}
