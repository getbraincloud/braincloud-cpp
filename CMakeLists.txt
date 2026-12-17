project(brainCloud)

if (CMAKE_SYSTEM_NAME STREQUAL WindowsStore)
    set(UWP 1)
endif()

if (CMAKE_SYSTEM_NAME STREQUAL Android)
    set(ANDROID 1)
endif()

if (CMAKE_GENERATOR STREQUAL Xcode)
    set(XCODE 1)
endif()

if (UWP)
    # We require 3.4.0 for UWP generation
    cmake_minimum_required(VERSION 3.4.0)
else()
    cmake_minimum_required(VERSION 3.0.0)
endif()

if(COMMAND cmake_policy)
    cmake_policy(SET CMP0022 NEW)
    cmake_policy(SET CMP0079 NEW)
    cmake_policy(SET CMP0003 NEW)
endif()


# Setup modules path
set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH}
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/")

# Usefull flags
if (UNIX AND NOT APPLE AND NOT ANDROID)
    set(LINUX 1)
endif()

#=============================================================================
# CMake options
#=============================================================================
option(BUILD_TESTS "brainCloud Unit Tests" OFF)
# Development only: RTT accepts self-signed certificates. Never ship with this on.
option(SSL_ALLOW_SELFSIGNED "Accept self-signed certificates for RTT (development only)" OFF)
option(BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION "Enable Direct Connect ChaCha20-Poly1305" OFF)

#=============================================================================
# Definitions
#=============================================================================
add_definitions(-DUSE_IMMEDIATE_RETRY)
add_definitions(-DGAMECLIENT_DEBUGLEVEL=1)
if (UWP)
    add_definitions(-DBC_UWP)
    add_definitions(-D_CRT_SECURE_NO_WARNINGS) # sprintf instead of sprintf_s
    if (BUILD_TESTS)
        # add_definitions(-Dgtest_force_shared_crt=ON)
        option(
                gtest_force_shared_crt
                "Use shared (DLL) run-time lib even when Google Test is built as static lib."
                ON)
    endif()
endif()

if (SSL_ALLOW_SELFSIGNED)
    message(WARNING "brainCloud SSL_ALLOW_SELFSIGNED is on: RTT accepts self-signed certificates")
    add_definitions(-DBC_SSL_ALLOW_SELFSIGNED)
else()
    message("brainCloud Building with certificate verification for RTT")
endif()

# lets use libwebsockets by default
if (NOT UWP)
    set(USE_LIBWEBSOCKETS 1)
else()
    add_definitions(-DLIBWEBSOCKETS_OFF)
endif()

#=============================================================================
# Compiler flags
#=============================================================================
# We want to use C++11 flag on the compiler
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_C_STANDARD 99)

#=============================================================================
# Unit Tests
#=============================================================================
if (DEFINED(${BUILD_TESTS}) OR ${BUILD_TESTS})
    message("brainCloud Building with BUILD_TESTS ON")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/tests")
endif()

#=============================================================================
# Braincloud client
#=============================================================================
set (BC_DIR "${PROJECT_SOURCE_DIR}")
set (OS_SPECIFIC_SRCS "")
set (OS_SPECIFIC_INCS "")
set (ZLIB_INCLUDE_DIR "${BC_DIR}/include/zlib")

file(GLOB_RECURSE JSONCPP_INCS_FILES "${BC_DIR}/lib/jsoncpp-1.0.0/*.h")
file(GLOB_RECURSE JSONCPP_SRCS_FILES "${BC_DIR}/lib/jsoncpp-1.0.0/*.cpp")

# HTTP related files
if (APPLE)
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/apple/nsFileUploader.h"
            "include/braincloud/internal/apple/nsPinger.h"
            "include/braincloud/internal/apple/nsURLLoader.h")
    list(APPEND OS_SPECIFIC_SRCS
            "src/apple/nsFileUploader.mm"
            "src/apple/nsPinger.mm"
            "src/apple/nsURLLoader.mm")
elseif (UWP)
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/win/XMLHTTPRequestCallback.h"
            "include/braincloud/internal/win/XMLHTTPRequestFileUploader.h"
            "include/braincloud/internal/win/XMLHTTPRequestLoader.h"
            "include/braincloud/internal/win/XMLHTTPRequestPinger.h")
    list(APPEND OS_SPECIFIC_SRCS
            "src/win/XMLHTTPRequestCallback.cpp"
            "src/win/XMLHTTPRequestFileUploader.cpp"
            "src/win/XMLHTTPRequestLoader.cpp"
            "src/win/XMLHTTPRequestPinger.cpp")
else()
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/nix/cURLFileUploader.h"
            "include/braincloud/internal/nix/cURLLoader.h"
            "include/braincloud/internal/nix/cURLPinger.h")
    list(APPEND OS_SPECIFIC_SRCS
            "src/nix/cURLFileUploader.cpp"
            "src/nix/cURLLoader.cpp"
            "src/nix/cURLPinger.cpp")
endif()

# Sockets
if (USE_LIBWEBSOCKETS)
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/DefaultWebSocket.h"
            "include/braincloud/internal/IRelayWSSocket.h"
            "include/braincloud/internal/DefaultRelayWSSocket.h"
            "include/braincloud/internal/TlsTrust.h")
    list(APPEND OS_SPECIFIC_SRCS
            "src/DefaultWebSocket.cpp"
            "src/DefaultRelayWSSocket.cpp"
            "src/TlsTrust.cpp")
endif()
if (WIN32)
    list(APPEND OS_SPECIFIC_SRCS "src/win/Win32TCPSocket.cpp")
    list(APPEND OS_SPECIFIC_SRCS "src/win/Win32RelayTCPSocket.cpp")
    list(APPEND OS_SPECIFIC_SRCS "src/win/Win32RelayUDPSocket.cpp")
    if (UWP)
        list(APPEND OS_SPECIFIC_INCS
                "include/braincloud/internal/win/UWPWebSocket.h")
        list(APPEND OS_SPECIFIC_SRCS "src/win/UWPWebSocket.cpp")
    endif()
else()
    list(APPEND OS_SPECIFIC_SRCS "src/DefaultTCPSocket.cpp")
    list(APPEND OS_SPECIFIC_SRCS "src/DefaultRelayTCPSocket.cpp")
    list(APPEND OS_SPECIFIC_SRCS "src/DefaultRelayUDPSocket.cpp")
endif()

# Guid
if (APPLE)
    list(APPEND OS_SPECIFIC_SRCS "src/apple/GUID.mm")
elseif (WIN32)
    list(APPEND OS_SPECIFIC_SRCS "src/win/WindowsGUID.cpp")
elseif (LINUX)
    list(APPEND OS_SPECIFIC_SRCS "src/nix/LinuxGUID.cpp")
else()
    list(APPEND OS_SPECIFIC_SRCS "src/DefaultGUID.cpp")
endif()

# Save data helper
if (APPLE)
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/apple/AppleSaveDataHelper.h")
    list(APPEND OS_SPECIFIC_SRCS "src/apple/AppleSaveDataHelper.mm")
elseif (ANDROID)
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/android/AndroidSaveDataHelper.h")
    list(APPEND OS_SPECIFIC_SRCS "src/android/AndroidSaveDataHelper.cpp")
elseif (WIN32)
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/win/WindowsSaveDataHelper.h")
    list(APPEND OS_SPECIFIC_SRCS "src/win/WindowsSaveDataHelper.cpp")
else()
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/DefaultSaveDataHelper.h")
    list(APPEND OS_SPECIFIC_SRCS "src/DefaultSaveDataHelper.cpp")
endif()

# Device
if (APPLE)
    list(APPEND OS_SPECIFIC_SRCS "src/apple/AppleDevice.cpp")
elseif (WIN32)
    list(APPEND OS_SPECIFIC_SRCS "src/win/WindowsDevice.cpp")
elseif (LINUX)
    list(APPEND OS_SPECIFIC_SRCS "src/nix/LinuxDevice.cpp")
elseif (ANDROID)
    list(APPEND OS_SPECIFIC_SRCS "src/android/AndroidDevice.cpp")
endif()

# other platform specific srcs/includes
if (APPLE)
    list(APPEND OS_SPECIFIC_SRCS
            "src/apple/SAMKeychain.m"
            "src/apple/SAMKeychainQuery.m")
    list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/apple/SAMKeychain.h"
            "include/braincloud/internal/apple/SAMKeychainQuery.h")
    # for memory management in obj-c files
    set_source_files_properties(
            "src/apple/SAMKeychain.m"
            "src/apple/SAMKeychainQuery.m"
            PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    list(APPEND includes PUBLIC "include/braincloud/internal/apple")
elseif (WIN32)
    if (UWP)
        list(APPEND OS_SPECIFIC_INCS
                "include/braincloud/internal/win/MD5.h")
        list(APPEND OS_SPECIFIC_SRCS "src/win/MD5.cpp")
    endif()
elseif (ANDROID)
            list(APPEND OS_SPECIFIC_INCS
            "include/braincloud/internal/android/com_bitheads_braincloud_AndroidBridge.h"
            "include/braincloud/internal/android/AndroidGlobals.h")
            list(APPEND OS_SPECIFIC_SRCS
                    "src/android/com_bitheads_braincloud_AndroidBridge.cpp")
endif()

if (NOT UWP)
    list(APPEND OS_SPECIFIC_SRCS "src/md5x.c") # UWP doesn't like c files
endif()

list(APPEND includes PUBLIC "include")
list(APPEND includes PUBLIC "lib/jsoncpp-1.0.0")

add_library(brainCloud STATIC
        # public headers
        include/braincloud/AuthenticationIds.h
        include/braincloud/AuthenticationType.h
        include/braincloud/BrainCloudAppStore.h
        include/braincloud/BrainCloudAsyncMatch.h
        include/braincloud/BrainCloudAuthentication.h
        include/braincloud/BrainCloudBlockchain.h
        include/braincloud/BrainCloudCampaign.h
        include/braincloud/BrainCloudChat.h
        include/braincloud/BrainCloudClient.h
        include/braincloud/BrainCloudCustomEntity.h
        include/braincloud/BrainCloudDataStream.h
        include/braincloud/BrainCloudEntity.h
        include/braincloud/BrainCloudEvent.h
        include/braincloud/BrainCloudFile.h
        include/braincloud/BrainCloudFriend.h
        include/braincloud/BrainCloudGamification.h
        include/braincloud/BrainCloudGlobalApp.h
        include/braincloud/BrainCloudGlobalEntity.h
        include/braincloud/BrainCloudGlobalFile.h
        include/braincloud/BrainCloudGlobalStatistics.h
        include/braincloud/BrainCloudGroup.h
        include/braincloud/BrainCloudGroupFile.h
        include/braincloud/BrainCloudIdentity.h
        include/braincloud/BrainCloudItemCatalog.h
        include/braincloud/BrainCloudLobby.h
        include/braincloud/BrainCloudMail.h
        include/braincloud/BrainCloudMatchmaking.h
        include/braincloud/BrainCloudMessaging.h
        include/braincloud/BrainCloudOneWayMatch.h
        include/braincloud/BrainCloudPlaybackStream.h
        include/braincloud/BrainCloudPlayerState.h
        include/braincloud/BrainCloudPlayerStatistics.h
        include/braincloud/BrainCloudPlayerStatisticsEvent.h
        include/braincloud/BrainCloudPresence.h
        include/braincloud/BrainCloudProfanity.h
        include/braincloud/BrainCloudPushNotification.h
        include/braincloud/BrainCloudRTT.h
        include/braincloud/BrainCloudRedemptionCode.h
        include/braincloud/BrainCloudRelay.h
        include/braincloud/BrainCloudS3Handling.h
        include/braincloud/BrainCloudScript.h
        include/braincloud/BrainCloudSocialLeaderboard.h
        include/braincloud/BrainCloudTime.h
        include/braincloud/BrainCloudTournament.h
        include/braincloud/BrainCloudTypes.h
        include/braincloud/BrainCloudUserItems.h
        include/braincloud/BrainCloudVirtualCurrency.h
        include/braincloud/BrainCloudWrapper.h
        include/braincloud/FriendPlatform.h
        include/braincloud/IEventCallback.h
        include/braincloud/IFileUploadCallback.h
        include/braincloud/IGlobalErrorCallback.h
        include/braincloud/IAutoReconnectCallback.h
        include/braincloud/INetworkErrorCallback.h
        include/braincloud/IRewardCallback.h
        include/braincloud/IRelayConnectCallback.h
        include/braincloud/IAppProfile.h
        include/braincloud/IServerCallback.h
        include/braincloud/OperationParam.h
        include/braincloud/Platform.h
        include/braincloud/ServerCall.h
        include/braincloud/ServiceName.h
        include/braincloud/ServiceOperation.h
        include/braincloud/http_codes.h
        include/braincloud/reason_codes.h

        # private headers
        include/braincloud/internal/DataUtilities.h
        include/braincloud/internal/DefaultBrainCloudComms.h
        include/braincloud/internal/DefaultPinger.h
        include/braincloud/internal/DefaultRelayTCPSocket.h
        include/braincloud/internal/DefaultRelayUDPSocket.h
        include/braincloud/internal/DefaultTCPSocket.h
        include/braincloud/internal/DefaultWebSocket.h
        include/braincloud/internal/Device.h
        include/braincloud/internal/GUID.h
        include/braincloud/internal/HeldAppProfile.h
        include/braincloud/internal/IBrainCloudComms.h
        include/braincloud/internal/NativeConfigProfile.h
        include/braincloud/internal/SecureMemory.h
        include/braincloud/internal/SecureRandom.h
        include/braincloud/internal/IFileUploader.h
        include/braincloud/internal/IPinger.h
        include/braincloud/internal/IRelaySocket.h
        include/braincloud/internal/IRelayTCPSocket.h
        include/braincloud/internal/IRelayUDPSocket.h
        include/braincloud/internal/IRelayWSSocket.h
        include/braincloud/internal/ITCPSocket.h
        include/braincloud/internal/JsonUtil.h
        include/braincloud/internal/Mutex.h
        include/braincloud/internal/RTTComms.h
        include/braincloud/internal/RelayComms.h
        include/braincloud/internal/SaveDataHelper.h
        include/braincloud/internal/StringUtil.h
        include/braincloud/internal/TimeUtil.h
        include/braincloud/internal/TimerCallback.h
        include/braincloud/internal/URLLoader.h
        include/braincloud/internal/URLLoaderClient.h
        include/braincloud/internal/URLRequest.h
        include/braincloud/internal/URLRequestHeader.h
        include/braincloud/internal/URLRequestMethod.h
        include/braincloud/internal/URLResponse.h
        include/braincloud/internal/md5x.h
        include/braincloud/internal/timegm.h

        # source files
        src/AuthenticationType.cpp
        src/BrainCloudAppStore.cpp
        src/BrainCloudAsyncMatch.cpp
        src/BrainCloudAuthentication.cpp
        src/BrainCloudBlockchain.cpp
        src/BrainCloudCampaign.cpp
        src/BrainCloudChat.cpp
        src/BrainCloudClient.cpp
        src/BrainCloudCustomEntity.cpp
        src/BrainCloudDataStream.cpp
        src/BrainCloudEntity.cpp
        src/BrainCloudEvent.cpp
        src/BrainCloudFile.cpp
        src/BrainCloudFriend.cpp
        src/BrainCloudGamification.cpp
        src/BrainCloudGlobalApp.cpp
        src/BrainCloudGlobalEntity.cpp
        src/BrainCloudGlobalFile.cpp
        src/BrainCloudGlobalStatistics.cpp
        src/BrainCloudGroup.cpp
        src/BrainCloudGroupFile.cpp
        src/BrainCloudIdentity.cpp
        src/BrainCloudItemCatalog.cpp
        src/BrainCloudLobby.cpp
        src/BrainCloudMail.cpp
        src/BrainCloudMatchmaking.cpp
        src/BrainCloudMessaging.cpp
        src/BrainCloudOneWayMatch.cpp
        src/BrainCloudPlaybackStream.cpp
        src/BrainCloudPlayerState.cpp
        src/BrainCloudPlayerStatistics.cpp
        src/BrainCloudPlayerStatisticsEvent.cpp
        src/BrainCloudPresence.cpp
        src/BrainCloudProfanity.cpp
        src/BrainCloudPushNotification.cpp
        src/BrainCloudRTT.cpp
        src/BrainCloudRedemptionCode.cpp
        src/BrainCloudRelay.cpp
        src/BrainCloudS3Handling.cpp
        src/BrainCloudScript.cpp
        src/BrainCloudSocialLeaderboard.cpp
        src/BrainCloudTime.cpp
        src/BrainCloudTournament.cpp
        src/BrainCloudUserItems.cpp
        src/BrainCloudVirtualCurrency.cpp
        src/BrainCloudWrapper.cpp
        src/DefaultBrainCloudComms.cpp
        src/DataUtilities.cpp
        src/FriendPlatform.cpp
        src/GUID.cpp
        src/HeldAppProfile.cpp
        src/IBrainCloudComms.cpp
        src/NativeConfigProfile.cpp
        src/NativeTuning.cpp
        src/SecureRandom.cpp
        src/JsonUtil.cpp
        src/OperationParam.cpp
        src/Platform.cpp
        src/RTTComms.cpp
        src/StunClient.cpp
        src/DirectConnector.cpp
        src/DirectMeshTransport.cpp
        src/DirectPacket.cpp
        src/RelayComms.cpp
        src/SaveDataHelper.cpp
        src/ServerCall.cpp
        src/ServiceName.cpp
        src/ServiceOperation.cpp
        src/StringUtil.cpp
        src/TimeUtil.cpp
        src/TimerCallback.cpp
        src/URLLoader.cpp
        src/URLLoaderClient.cpp
        src/URLRequest.cpp
        src/URLRequestHeader.cpp
        src/URLRequestMethod.cpp
        src/URLResponse.cpp

        ${OS_SPECIFIC_INCS}
        ${OS_SPECIFIC_SRCS}
        ${JSONCPP_INCS_FILES}
        ${JSONCPP_SRCS_FILES}
        )

# Set files to be "consume windows runtime exceptions" to build them with CX
if (UWP)
    set_source_files_properties(
            "src/win/WindowsSaveDataHelper.cpp"
            "src/win/UWPWebSocket.cpp"
            PROPERTIES COMPILE_FLAGS "/ZW")
endif()

#=============================================================================
# Libraries
#=============================================================================
if (APPLE)
    find_library(BC_GAMEKIT_LIB GameKit)
    find_library(BC_COREFOUNDATION_LIB CoreFoundation)
    find_library(BC_FOUNDATION_LIB Foundation)
    find_library(BC_SYSCONFIG_LIB SystemConfiguration)
    find_library(BC_SECURITY_LIB Security)
	find_library(BC_Z_LIB z)
				
    list(APPEND libs
            ${BC_GAMEKIT_LIB}
            ${BC_COREFOUNDATION_LIB}
            ${BC_FOUNDATION_LIB}
            ${BC_SYSCONFIG_LIB}
            ${BC_SECURITY_LIB}
			${BC_Z_LIB})
elseif (LINUX)
    find_package(CURL REQUIRED)

    find_package(UUID REQUIRED)
    list(APPEND includes PUBLIC ${UUID_INCLUDE_DIRS})
	
	find_package(ZLIB REQUIRED)
    include_directories(${ZLIB_INCLUDE_DIR}) 

    list(APPEND libs
            ${CURL_LIBRARIES}
            ${UUID_LIBRARIES}
			${ZLIB_LIBRARIES}
			CURL::libcurl)
			
elseif (ANDROID)
    list(APPEND includes PUBLIC "lib/android/include/")

    add_library(libz STATIC IMPORTED)
    set_target_properties(libz PROPERTIES IMPORTED_LOCATION ${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libz.a)
    add_library(curl STATIC IMPORTED)
    set_target_properties(curl PROPERTIES IMPORTED_LOCATION ${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libcurl.a)
    add_library(ssl STATIC IMPORTED)
    set_target_properties(ssl PROPERTIES IMPORTED_LOCATION ${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libssl.a)
    add_library(crypto STATIC IMPORTED)
    set_target_properties(crypto PROPERTIES IMPORTED_LOCATION ${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libcrypto.a)
    add_library(uv_a STATIC IMPORTED)
    set_target_properties(uv_a PROPERTIES IMPORTED_LOCATION ${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libuv_a.a)

    list(APPEND libs
            curl
            ssl
            crypto
            uv_a
            libz
            )

elseif (WIN32)

	find_library(BC_ZLIB zlib
			"${BC_DIR}/lib/zlib")
	
	include_directories(${ZLIB_INCLUDE_DIR})  # Ensure the headers are found
	
	if(NOT BC_ZLIB)
		message(FATAL_ERROR "ZLIB NOT FOUND IN ${BC_DIR}/lib/zlib")
	else()
		message(STATUS "FOUND ZLIB: ${BC_ZLIB}")
	endif()
	
	list(APPEND libs 
				${BC_ZLIB}
				bcrypt) # SecureRandom
	
    find_package(Socket)
    list(APPEND libs ${Socket_LIBRARIES})
    if (UWP)
        list(APPEND libs msxml6)
    else()
        # Desktop HTTPS uses OpenSSL even on hosts without Schannel TLS 1.3.
        # 7.71 added Windows native CA support for the OpenSSL backend.
        find_package(CURL 7.71 REQUIRED)
        list(APPEND libs CURL::libcurl)
    endif()
endif()

if (USE_LIBWEBSOCKETS)
    # RTT TLS is OpenSSL. 3.5+ (vcpkg.json, bundled Android) negotiates the post-quantum X25519MLKEM768 key exchange by default.
    if (ANDROID)
        set(LWS_OPENSSL_LIBRARIES "${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libssl.a;${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libcrypto.a")
        set(LWS_OPENSSL_INCLUDE_DIRS "${BC_DIR}/lib/android/include/")
        set(OPENSSL_LIBRARIES "${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libssl.a;${BC_DIR}/lib/android/libs/${ANDROID_ABI}/libcrypto.a")
        set(OPENSSL_INCLUDE_DIRS "${BC_DIR}/lib/android/include/")
        set(OPENSSL_FOUND 1)
        option(LWS_SSL_CLIENT_USE_OS_CA_CERTS "SSL support should make use of the OS-installed CA root certs" OFF)
        message("brainCloud Building RTT with the bundled Android OpenSSL")
    else()
        # Homebrew's OpenSSL isn't on CMake's default search path.
        if (CMAKE_SYSTEM_NAME STREQUAL Darwin AND NOT VCPKG_TOOLCHAIN AND NOT OPENSSL_ROOT_DIR AND NOT DEFINED ENV{OPENSSL_ROOT_DIR})
            execute_process(COMMAND brew --prefix openssl@3
                    OUTPUT_VARIABLE _bc_brew_ssl OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _bc_brew_rc ERROR_QUIET)
            if (_bc_brew_rc EQUAL 0 AND EXISTS "${_bc_brew_ssl}")
                set(OPENSSL_ROOT_DIR "${_bc_brew_ssl}")
            endif()
        endif()
        find_package(OpenSSL 1.1.1)
        if (NOT OPENSSL_FOUND)
            message(FATAL_ERROR "brainCloud needs OpenSSL 1.1.1 or newer for RTT (found '${OPENSSL_VERSION}'). "
                    "Install it (libssl-dev, brew install openssl@3), set OPENSSL_ROOT_DIR, or configure with the vcpkg toolchain.")
        endif()
        list(APPEND libs OpenSSL::SSL OpenSSL::Crypto)
        if (OPENSSL_VERSION VERSION_LESS 3.5)
            message(WARNING "brainCloud Building RTT with OpenSSL ${OPENSSL_VERSION}: TLS works, but the post-quantum "
                    "X25519MLKEM768 key exchange needs OpenSSL 3.5+ (the vcpkg toolchain provides it from vcpkg.json).")
        else()
            message("brainCloud Building RTT with OpenSSL ${OPENSSL_VERSION} (post-quantum key exchange available)")
        endif()
    endif()

    set(LWS_WITH_SSL ON CACHE BOOL "Use OpenSSL" FORCE)
    set(LWS_WITH_MBEDTLS OFF CACHE BOOL "Use OpenSSL, not mbedTLS" FORCE)

    # LibWebSockets
	set(BC_LWS_DIR lib/libwebsockets)
	set(BC_LWS_INC ${BC_LWS_DIR}/include)

    option(LWS_WITHOUT_SERVER
            "Don't build the server part of the library" ON)
    option(LWS_WITHOUT_TESTAPPS
            "Don't build the libwebsocket-test-apps" ON)
    option(LWS_WITHOUT_TEST_SERVER
            "Don't build the test server" ON)
    option(LWS_WITHOUT_TEST_SERVER_EXTPOLL
            "Don't build the test server version that uses external poll" ON)
    option(LWS_WITHOUT_TEST_PING
            "Don't build the ping test application" ON)
    option(LWS_WITHOUT_TEST_CLIENT
            "Don't build the client test application" ON)
    option(LWS_WITH_SHARED
            "Build the shared version of the library" OFF)
    option(LWS_WITHOUT_EXTENSIONS "" ON)
    option(LWS_WITH_TLS "" ON)

    add_subdirectory("${BC_LWS_DIR}")

    # lws publishes OpenSSL's include dir, which CMake won't export: vcpkg's is under the build dir, Android's under the source dir.
    if (ANDROID)
        set(_bc_ssl_inc "${LWS_OPENSSL_INCLUDE_DIRS}")
    else()
        set(_bc_ssl_inc "${OPENSSL_INCLUDE_DIR}")
    endif()
    if (_bc_ssl_inc)
        get_target_property(_bc_lws_incs websockets INTERFACE_INCLUDE_DIRECTORIES)
        if (_bc_lws_incs)
            set(_bc_lws_fixed "")
            foreach(_bc_inc IN LISTS _bc_lws_incs)
                if (_bc_inc STREQUAL _bc_ssl_inc)
                    list(APPEND _bc_lws_fixed "$<BUILD_INTERFACE:${_bc_inc}>")
                else()
                    list(APPEND _bc_lws_fixed "${_bc_inc}")
                endif()
            endforeach()
            set_target_properties(websockets PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_bc_lws_fixed}")
        endif()
    endif()

    # turn off 'treat warnings as errors' for libwebsockets in msvc solution (errors on 'size_t' as 'int')
    if (MSVC)
       target_compile_options(websockets PRIVATE /WX-)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT ANDROID)
       target_compile_options(websockets PRIVATE -Wno-unused-but-set-variable -Wno-typedef-redefinition)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(websockets PRIVATE -Wno-typedef-redefinition)
    endif()


    list(APPEND libs websockets)
    list(APPEND includes
            PUBLIC
            ${BC_LWS_INC}
            )

endif()

#=============================================================================
# BrainCloudNative: reads the braincloud.cfg written by the brainCloud setup tool
#=============================================================================
# Synced into lib/braincloud-native by `node bccm syncsdk braincloud-cpp-secure`. On by
# default when there's a library for this platform; without it initialize() needs the secret.
set(BC_NATIVE_DIR "${BC_DIR}/lib/braincloud-native")
set(BC_NATIVE_LIB "")
set(BC_NATIVE_LIB_DEBUG "")
if (WIN32 AND NOT UWP AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(BC_NATIVE_LIB "${BC_NATIVE_DIR}/lib/Win64/BrainCloudNative.lib")
    set(BC_NATIVE_LIB_DEBUG "${BC_NATIVE_DIR}/lib/Win64/BrainCloudNatived.lib")
elseif (IOS AND CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    set(BC_NATIVE_LIB "${BC_NATIVE_DIR}/lib/iOS-sim/BrainCloudNative-iOS.a")
elseif (IOS)
    set(BC_NATIVE_LIB "${BC_NATIVE_DIR}/lib/iOS/BrainCloudNative-iOS.a")
elseif (APPLE)
    set(BC_NATIVE_LIB "${BC_NATIVE_DIR}/lib/Mac/BrainCloudNative-Mac.a")
elseif (ANDROID)
    set(BC_NATIVE_LIB "${BC_NATIVE_DIR}/lib/Android/${ANDROID_ABI}/libBrainCloudNative.a")
elseif (LINUX)
    set(BC_NATIVE_LIB "${BC_NATIVE_DIR}/lib/Linux/libBrainCloudNative.a")
endif()

if (BC_NATIVE_LIB AND EXISTS "${BC_NATIVE_LIB}")
    set(BC_NATIVE_CONFIG_DEFAULT ON)
else()
    set(BC_NATIVE_CONFIG_DEFAULT OFF)
endif()
option(BC_NATIVE_CONFIG "Read the app config written by the brainCloud setup tool" ${BC_NATIVE_CONFIG_DEFAULT})

if (BC_NATIVE_CONFIG)
    if (NOT EXISTS "${BC_NATIVE_LIB}")
        message(FATAL_ERROR "BC_NATIVE_CONFIG is on but ${BC_NATIVE_LIB} is missing. Run: node bccm syncsdk braincloud-cpp-secure")
    endif()
    message(STATUS "brainCloud Building with BrainCloudNative: ${BC_NATIVE_LIB}")
    target_compile_definitions(brainCloud PUBLIC BC_NATIVE_CONFIG)
    list(APPEND includes PUBLIC "${BC_NATIVE_DIR}/include")
    # The Windows library is built per CRT, so Debug links the /MDd one.
    if (BC_NATIVE_LIB_DEBUG AND EXISTS "${BC_NATIVE_LIB_DEBUG}")
        list(APPEND libs optimized "${BC_NATIVE_LIB}" debug "${BC_NATIVE_LIB_DEBUG}")
    else()
        list(APPEND libs "${BC_NATIVE_LIB}")
    endif()
    # `cmake --build <dir> --target braincloud_setup` writes braincloud.cfg into the top-level project.
    if (CMAKE_HOST_WIN32)
        set(BC_SETUP_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/tools/setup/windows/braincloud_setup.exe")
    elseif (CMAKE_HOST_APPLE)
        set(BC_SETUP_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/tools/setup/mac/braincloud_setup")
    else()
        set(BC_SETUP_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/tools/setup/linux/braincloud_setup")
    endif()
    if (EXISTS "${BC_SETUP_TOOL}" AND NOT TARGET braincloud_setup)
        add_custom_target(braincloud_setup COMMAND "${BC_SETUP_TOOL}" "${CMAKE_SOURCE_DIR}" USES_TERMINAL VERBATIM)
    endif()
else()
    message(STATUS "brainCloud Building without BrainCloudNative: initialize() needs an app id and secret")
endif()

# braincloud_copy_config(<app>): compiles the project's braincloud_tuning.cpp into <app> and copies
# braincloud.cfg beside it after each build.
set(BC_COPY_CONFIG_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/cmake/braincloud_copy_config.cmake" CACHE INTERNAL "")
function(braincloud_copy_config target)
    if (EXISTS "${CMAKE_SOURCE_DIR}/braincloud_tuning.cpp")
        target_sources(${target} PRIVATE "${CMAKE_SOURCE_DIR}/braincloud_tuning.cpp")
    else()
        message(WARNING "No braincloud_tuning.cpp in ${CMAKE_SOURCE_DIR}. Run brainCloud setup.")
    endif()
    # Android reads it from the APK assets, which Gradle packages.
    if (ANDROID)
        return()
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -DSRC=${CMAKE_SOURCE_DIR}/braincloud.cfg -DDST=$<TARGET_FILE_DIR:${target}>/braincloud.cfg
                -P "${BC_COPY_CONFIG_SCRIPT}"
        VERBATIM)
endfunction()

# Setup includes and linked libraries
target_include_directories(brainCloud PUBLIC "include" ${includes})
target_link_libraries(brainCloud PUBLIC ${libs})

if (USE_LIBWEBSOCKETS)
    # OpenSSL is linked above with RTT's TLS (bundled libcrypto on Android).
    target_compile_definitions(brainCloud PRIVATE BC_DIRECT_PACKET_OPENSSL)
endif()
if (BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION)
    target_compile_definitions(brainCloud PRIVATE BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION)
    # CMake's Swift language is supported by Xcode and Ninja. Other generators keep
    # the selected TLS library as the cipher provider.
    if (APPLE AND (XCODE OR CMAKE_GENERATOR MATCHES "^Ninja"))
        enable_language(Swift)
        add_library(brainCloudDirectCrypto STATIC src/apple/BrainCloudDirectCrypto.swift)
        set_target_properties(brainCloudDirectCrypto PROPERTIES Swift_LANGUAGE_VERSION 5)
        target_compile_definitions(brainCloud PRIVATE BC_DIRECT_PACKET_CRYPTOKIT)
        target_link_libraries(brainCloud PUBLIC brainCloudDirectCrypto)
    endif()
endif()


# Compile flags
if (WIN32 AND NOT UWP)
    target_compile_options(brainCloud PRIVATE
            /MP     # Multi-core compilation
            )
elseif (UWP)
    target_compile_options(brainCloud PRIVATE
            /MP     # Multi-core compilation
            /wd4996 # DEPRECATED throws error without this
            )
endif()
