#!/bin/bash
# execute from cmake directory

#!/bin/bash
# execute from cmake directory

# Generate makefiles
mkdir -p build
pushd build
if [ "$1" != "-noclean" ]; then
  rm -rf *
fi
# vcpkg provides OpenSSL 3.5+ (and curl on Linux); set VCPKG_ROOT to your vcpkg folder.
cmake -GNinja -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DBUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Debug ..

# Build
cmake --build . --target bctests --config Debug -j 8

popd