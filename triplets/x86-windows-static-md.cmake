set(VCPKG_TARGET_ARCHITECTURE x86)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

# vcpkg picks the newest Visual Studio it finds (VS 18, 14.51 on the build machine); its
# static libraries need a newer msvcp140 and do not link with the 14.44 toolset this
# project is built with. Pin the dependencies to the same toolset.
set(VCPKG_VISUAL_STUDIO_PATH "C:\\Program Files\\Microsoft Visual Studio\\2022\\Community")
set(VCPKG_PLATFORM_TOOLSET v143)
set(VCPKG_PLATFORM_TOOLSET_VERSION 14.44)
