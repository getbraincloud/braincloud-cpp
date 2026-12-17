Pod::Spec.new do |s|
  s.name     = "BrainCloudDirectCrypto"
  s.version  = "6.2.0"
  s.summary  = "CryptoKit bridge for brainCloud Direct Connect."
  s.homepage = "http://getbraincloud.com/"
  s.ios.deployment_target      = "15.0"
  s.osx.deployment_target      = "13.0"
  s.tvos.deployment_target     = "15.0"
  s.visionos.deployment_target = "1.0"
  s.watchos.deployment_target  = "9.0"
  s.license                = {:type => "Apache License, Version 2.0", :file => "LICENSE"}
  s.authors                = {"brainCloud Team" => "support@getbraincloud.com"}
  s.source                 = {:git => "https://github.com/getbraincloud/braincloud-cpp.git", :tag => s.version}
  s.swift_versions = ['5.0']
  s.source_files = 'src/apple/BrainCloudDirectCrypto.swift'
end
