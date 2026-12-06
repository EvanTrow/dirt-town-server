# x64-windows, but takes the compiler from the calling VS developer shell instead of asking
# vswhere for a Visual Studio instance (use when Visual Studio isn't registered with vswhere).
#
# Needs VCPKG_ROOT set to the vcpkg checkout, and DT_DEVSHELL_PATH set to the developer
# shell's PATH: vcpkg rebuilds PATH for its build steps, so the triplet adds it back here.
# See docs/runbook.md.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_LOAD_VCVARS_ENV OFF)
set(VCPKG_ENV_PASSTHROUGH VCPKG_ROOT DT_DEVSHELL_PATH INCLUDE LIB LIBPATH EXTERNAL_INCLUDE WindowsSdkDir WindowsSDKVersion WindowsSdkBinPath WindowsSDKLibVersion UCRTVersion UniversalCRTSdkDir VCToolsInstallDir VCINSTALLDIR VSINSTALLDIR VCToolsVersion VCToolsRedistDir Platform)
if(DEFINED ENV{DT_DEVSHELL_PATH} AND NOT "$ENV{PATH}" MATCHES "DT_DEVSHELL_MARK")
  set(ENV{PATH} "$ENV{PATH};$ENV{DT_DEVSHELL_PATH};DT_DEVSHELL_MARK")
endif()
set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/toolchains/windows.cmake")
