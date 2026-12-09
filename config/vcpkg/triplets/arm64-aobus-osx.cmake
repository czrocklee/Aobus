set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_OSX_DEPLOYMENT_TARGET 15.0)

# libc++ 23 wraps each _LIBCPP_BEGIN_NAMESPACE_STD region in a function-only
# `#pragma clang attribute` push; lexy forward-declares only iterator tags
# there, and its library build enables -Werror.
if(PORT STREQUAL "foonathan-lexy")
    set(VCPKG_C_FLAGS "")
    set(VCPKG_CXX_FLAGS "-Wno-pragma-clang-attribute")
endif()
