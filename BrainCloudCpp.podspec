#
#  BrainCloudSDK.podspec
#  BrainCloudSDK C++
#
#  Copyright (c) 2026 BitHeads Inc. All rights reserved.
#
  
Pod::Spec.new do |s|

  # ―――  Spec Metadata  ―――――――――――――――――――――――――――――――――――――――――――――――――――――――――― #

  s.name     = "BrainCloudCpp"

  s.version  = "6.2.0"

  s.summary  = "The C++ client library for brainCloud."
  s.homepage = "http://getbraincloud.com/"

  s.ios.deployment_target      = "15.0"
  s.osx.deployment_target      = "13.0"
  s.tvos.deployment_target     = "15.0"
  s.visionos.deployment_target = "1.0"
  s.watchos.deployment_target  = "9.0"

  # ―――  Spec License  ――――――――――――――――――――――――――――――――――――――――――――――――――――――――――― #

  s.license                = {:type => "Apache License, Version 2.0", :file => "LICENSE"}

  # ――― Author Metadata  ――――――――――――――――――――――――――――――――――――――――――――――――――――――――― #

  s.authors                = {"brainCloud Team" => "support@getbraincloud.com"}

  # ――― Source Location ―――――――――――――――――――――――――――――――――――――――――――――――――――――――――― #

  s.source                 = {:git => "https://github.com/getbraincloud/braincloud-cpp.git", :tag => s.version}

  # ――― Source Code ―――――――――――――――――――――――――――――――――――――――――――――――――――――――――――――― #

  s.header_mappings_dir     = "include"
  s.preserve_paths          = "include/*", "include/**/*"
  s.public_header_files     = "include/braincloud/*.h", "include/braincloud/internal/*.h", "include/braincloud/internal/apple/*.h"
  s.source_files            = "src/*.{c,cpp}", "src/apple/*.{c,m,cpp,mm}", "include/braincloud/*.h", "include/braincloud/internal/*.h", "include/braincloud/internal/apple/*.h"
  s.exclude_files           = "src/DefaultSaveDataHelper.cpp", "src/DefaultGUID.cpp" , "src/DefaultFileUploader.cpp", "src/DefaultWebSocket.cpp", "src/DefaultPinger.cpp", "src/DefaultRelayWSSocket.cpp", "src/TlsTrust.cpp", "include/braincloud/internal/DefaultRelayWSSocket.h"

  # for use_frameworks!
  # to use development pod: change below to your full source code path
  # to use cocoapod release: change to be relative to ${PODS_ROOT}
  s.xcconfig = {
        # PODS_TARGET_SRCROOT points at THIS pod's own source root, so it resolves for both a
        # published pod (${PODS_ROOT}/BrainCloudCpp — identical to the old hardcoded value) AND a
        # local :path dev pod (the working tree, e.g. repositories/cpp), where ${PODS_ROOT}/
        # BrainCloudCpp does not exist. The pod's own sources #include "braincloud/..." (quoted),
        # so this must be USER_HEADER_SEARCH_PATHS.
        'USER_HEADER_SEARCH_PATHS' => '"${PODS_TARGET_SRCROOT}/include" "${PODS_TARGET_SRCROOT}/include/braincloud/internal/apple"'
  }

  s.swift_versions = ['5.0']
  s.default_subspecs = 'Core'
  s.subspec 'Core' do |core|
    core.source_files = "src/*.{c,cpp}", "src/apple/*.{c,m,cpp,mm}",
                        "include/braincloud/*.h", "include/braincloud/internal/*.h",
                        "include/braincloud/internal/apple/*.h"
    core.exclude_files = "src/DefaultSaveDataHelper.cpp", "src/DefaultGUID.cpp",
                         "src/DefaultFileUploader.cpp", "src/DefaultWebSocket.cpp",
                         "src/DefaultPinger.cpp", "src/DefaultRelayWSSocket.cpp",
                         "include/braincloud/internal/DefaultRelayWSSocket.h",
                         "include/braincloud/internal/DefaultWebSocket.h",
                         "include/braincloud/internal/LwsPendingConnect.h"
  end

  s.subspec 'DirectConnectEncryption' do |encryption|
    encryption.source_files = 'src/apple/BrainCloudDirectCrypto.swift'
    encryption.dependency 'BrainCloudCpp/Core'
    encryption.pod_target_xcconfig = {
      'GCC_PREPROCESSOR_DEFINITIONS' => '$(inherited) BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION BC_DIRECT_PACKET_CRYPTOKIT',
      'OTHER_SWIFT_FLAGS' => '$(inherited) -cxx-interoperability-mode=default'
    }
  end

  # ――― Project Linking ―――――――――――――――――――――――――――――――――――――――――――――――――――――――――― #

  s.libraries               = 'c++', 'z'
  s.frameworks              = 'Security' # SecureRandom
  s.osx.framework           = 'LDAP'
  s.dependency                'BrainCloudJsonCpp', '~>6.1.1'
  s.ios.dependency            'BrainCloudSocketRocket', '0.7.1'
  s.osx.dependency            'BrainCloudSocketRocket', '0.7.1'
  s.tvos.dependency           'BrainCloudSocketRocket', '0.7.1'
  s.visionos.dependency       'BrainCloudSocketRocket', '0.7.1'
  #s.watchos.dependency        'BrainCloudSocketRocket', '0.7.1'
end
