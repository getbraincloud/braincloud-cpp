::@echo off
::execute from cmake directory
rmdir /S /Q build
mkdir build
pushd build
copy /Y ..\autobuild\ids.txt .
:: vcpkg provides OpenSSL 3.5+; set VCPKG_ROOT to your vcpkg folder.
cmake -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static-md -DCMAKE_GENERATOR_PLATFORM=x64 -DBUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Debug ..
cmake --build . --target bctests --config Debug
tests\Debug\bctests.exe --test_output=all --gtest_output=xml:tests\results.xml --gtest_filter=*TestBC%1*
popd
