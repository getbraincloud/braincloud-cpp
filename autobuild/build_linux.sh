#!/bin/bash

#set -x
#set -e

if [ "$build_version" == "" ]; then
    build_version=$(cat BrainCloudCpp.podspec | grep "s.version  =" | grep -o '".*"' | tr -d '"')
    if [ "$build_version" == "" ]; then
        echo "Must set build_version environment variable"
        exit 1
    fi
fi

platform_name="x86_64"
if [ "$1" == "i386" ]; then
  platform_name="i386"
fi

rm -rf artifacts
mkdir artifacts

# vcpkg provides OpenSSL 3.5+ and curl built on it; set VCPKG_ROOT to your vcpkg folder.
VCPKG_TOOLCHAIN="-DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"

# build debug/release targets

mkdir -p artifacts/linux_debug
pushd artifacts/linux_debug
cmake -GNinja "$VCPKG_TOOLCHAIN" -DCMAKE_BUILD_TYPE=DEBUG ../..
cmake --build . --config Debug -j 8
popd

mkdir -p artifacts/linux_release
pushd artifacts/linux_release
cmake -GNinja "$VCPKG_TOOLCHAIN" -DCMAKE_BUILD_TYPE=RELEASE ../..
cmake --build . --config Release -j 8
popd

# and zip everything up
mkdir artifacts/brainCloud
mkdir -p artifacts/brainCloud/libs/debug
mkdir -p artifacts/brainCloud/libs/release
cp artifacts/linux_debug/*.a artifacts/brainCloud/libs/debug
cp artifacts/linux_release/*.a artifacts/brainCloud/libs/release

mkdir -p artifacts/brainCloud/thirdparty
cp -r lib/jsoncpp-1.0.0 artifacts/brainCloud/thirdparty

mkdir artifacts/brainCloud/include
cp -r include/* artifacts/brainCloud/include

cp autobuild/docs/README.TXT artifacts/brainCloud
pushd artifacts/brainCloud
sed -i "s/Platform: xxx/Platform: Linux C++/g" README.TXT
sed -i "s/Version: x.x.x/Version: ${build_version}/g" README.TXT
popd

pushd artifacts
zip -r "brainCloudClient_Linux_${platform_name}_C++_${build_version}.zip" brainCloud
popd

