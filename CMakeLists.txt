cmake_minimum_required(VERSION 3.21)
project(ISO_WCX VERSION 0.21.10 LANGUAGES C CXX)

# Stable source metadata is v0.21.10; next RC builds target the following patch.
# RC builds deliberately advertise the *next patch*, not the published stable.
# CI passes one monotonically increasing workflow run number per build.
set(ISO_WCX_RC_NUMBER "0" CACHE STRING "Release candidate number (0=Stable)")
set(ISO_WCX_BUILD_NUMBER "0" CACHE STRING "Unique preview CI build number")
foreach(field ISO_WCX_RC_NUMBER ISO_WCX_BUILD_NUMBER)
  if(NOT "${${field}}" MATCHES "^(0|[1-9][0-9]*)$")
    message(FATAL_ERROR "${field} must be an integer from 0 to 65535")
  endif()
  if(${field} GREATER 65535)
    message(FATAL_ERROR "${field} exceeds the Windows VERSIONINFO field limit")
  endif()
endforeach()
set(ISO_WCX_EFFECTIVE_PATCH ${PROJECT_VERSION_PATCH})
if(ISO_WCX_RC_NUMBER GREATER 0)
  math(EXPR ISO_WCX_EFFECTIVE_PATCH "${PROJECT_VERSION_PATCH} + 1")
  set(ISO_WCX_VERSION_DISPLAY
      "v${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${ISO_WCX_EFFECTIVE_PATCH} RC${ISO_WCX_RC_NUMBER} (Build ${ISO_WCX_BUILD_NUMBER})")
else()
  set(ISO_WCX_VERSION_DISPLAY "v${PROJECT_VERSION}")
endif()
set(ISO_WCX_VERSION_FILE
    "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${ISO_WCX_EFFECTIVE_PATCH},${ISO_WCX_BUILD_NUMBER}")
if(ISO_WCX_RC_NUMBER GREATER 0)
  set(ISO_WCX_VERSION_FLAGS "VS_FF_PRERELEASE")
  set(ISO_WCX_VERSION_INI
      "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${ISO_WCX_EFFECTIVE_PATCH}")
  configure_file(pluginst-preview.inf.in "${CMAKE_CURRENT_BINARY_DIR}/pluginst.inf" @ONLY)
else()
  set(ISO_WCX_VERSION_FLAGS "0x0L")
  configure_file(pluginst.inf "${CMAKE_CURRENT_BINARY_DIR}/pluginst.inf" COPYONLY)
endif()
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(ISO_WCX_WCX_BINARY_NAME "ISO-WCX.wcx")
else()
  set(ISO_WCX_WCX_BINARY_NAME "ISO-WCX.wcx64")
endif()
message(STATUS "ISO-WCX identity: ${ISO_WCX_VERSION_DISPLAY}")

# Retain C++20 as a backward-compatible local default. Stable v0.21.10
# explicitly enables tested Visual Studio 2026 C++26 draft for Win32/x64.
# Total Commander WCX ABI and package filenames remain unchanged.
set(ISO_WCX_CXX_STANDARD "20" CACHE STRING "ISO-WCX C++ standard: 20 or experimental 26")
set_property(CACHE ISO_WCX_CXX_STANDARD PROPERTY STRINGS 20 26)
if(NOT ISO_WCX_CXX_STANDARD MATCHES "^(20|26)$")
  message(FATAL_ERROR "ISO_WCX_CXX_STANDARD must be 20 or 26")
endif()
if(ISO_WCX_CXX_STANDARD STREQUAL "26" AND CMAKE_VERSION VERSION_LESS 3.25)
  message(FATAL_ERROR "The experimental C++26 lane requires CMake 3.25 or newer")
endif()
# VS2026 MSVC implements /std:c++latest, but CMake's VS generator
# currently lacks a CXX26 language standard mapping. Keep the CMake
# language metadata at CXX20 only for this experimental MSVC lane;
# pass the actual draft mode flags explicitly below and verify them.
if(MSVC AND ISO_WCX_CXX_STANDARD STREQUAL "26")
  set(CMAKE_CXX_STANDARD 20)
  message(STATUS "MSVC C++26 draft uses /std:c++latest")
else()
  set(CMAKE_CXX_STANDARD ${ISO_WCX_CXX_STANDARD})
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(ISO_WCX_CXX_STANDARD STREQUAL "26")
  # CMake/Clang/MSVC support for C++26 is still evolving. Explicit flags avoid
  # quietly compiling in C++23 via CMake's standard-level fallback.
  if(MSVC)
    if(MSVC_VERSION LESS 1950)
      message(FATAL_ERROR "C++26 requires the Visual Studio 2026 MSVC 19.50+ toolchain")
    endif()
    # MSVC currently exposes C++26 draft features under /std:c++latest,
    # not a finalized /std:c++26 switch. /Zc:__cplusplus makes the active
    # language level observable to our code and test fixtures.
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/std:c++latest>"
                        "$<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>")
    # Real build targets are checked instead of CMake's try_compile,
    # because Visual Studio's CXX20 metadata can override the temporary
    # /std:c++latest flags in CMake-generated configure checks. The
    # msvc_cxx26_dialect_probe target checks the effective compiler flags.

  elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-std=c++26>")
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-std=c++2c>")
  else()
    message(FATAL_ERROR "C++26 has not been validated for this compiler")
  endif()
  if(NOT MSVC)
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("
      #if __cplusplus < 202400L
      #error Compiler is not in experimental C++26 mode
      #endif
      int main() { return 0; }" ISO_WCX_HAS_REAL_CXX26_MODE)
    if(NOT ISO_WCX_HAS_REAL_CXX26_MODE)
      message(FATAL_ERROR "C++26 dialect check failed; refusing to silently fall back")
    endif()
  endif()
  message(STATUS "ISO-WCX experimental C++26 dialect enabled (not a release ABI change)")
endif()

# Public key is nonsecret and must be independently provisioned by the
# release maintainer. No default/test key is shipped with the updater.
set(ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX "" CACHE STRING
    "Trusted release P-256 public key as 128 hex digits (X||Y)")
if(NOT ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX STREQUAL "")
  # CMake's regex engine does not support interval quantifiers such as {128}.
  string(LENGTH "${ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX}" ISO_WCX_RELEASE_P256_PUBLIC_KEY_LENGTH)
  if(NOT ISO_WCX_RELEASE_P256_PUBLIC_KEY_LENGTH EQUAL 128 OR
     NOT ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX MATCHES "^[0-9a-fA-F]+$")
    message(FATAL_ERROR "ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX must be exactly 128 hex digits")
  endif()
endif()
if(WIN32)
  add_compile_definitions(
    ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX="${ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX}")
endif()

# Harden all in-process Windows parser code and statically linked dependencies.
# CFG and CET compatibility are link-time opt-ins; /Qspectre requires an
# installed Spectre-mitigated toolset and is not silently assumed available.
option(ISO_WCX_ENABLE_SPECTRE "Enable MSVC Spectre mitigations when toolset is installed" OFF)
option(ISO_WCX_ENABLE_CFG "Enable MSVC Control Flow Guard (disable for ASan)" ON)
if(MSVC)
  # Ensure C++ stack unwinding in every target, including test executables.
  # Without /EHsc, exceptions can skip stream and fixture destructors.
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")
  add_compile_options(/sdl)
  if(ISO_WCX_ENABLE_CFG)
    add_compile_options(/guard:cf)
    add_link_options(/guard:cf)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
      add_link_options(/CETCOMPAT)
    endif()
  endif()
  if(ISO_WCX_ENABLE_SPECTRE)
    add_compile_options(/Qspectre)
  endif()
endif()

# The Windows builder uses a pinned static zlib, so WCX does not depend on an
# external DLL. Linux uses the system package when it is available.
if(WIN32)
  include(FetchContent)
  set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  # GitHub's generated source archive intermittently returns 502/503 to
  # Windows Actions runners. Use the author's official preserved release
  # tarball with an independent mirror and verify the pinned upstream SHA-256.
  # Both URLs serve the identical upstream zlib-1.3.1.tar.gz distribution.
  FetchContent_Declare(iso_wcx_zlib
      URL
        https://zlib.net/fossils/zlib-1.3.1.tar.gz
        https://gstreamer.freedesktop.org/src/mirror/zlib/zlib-1.3.1.tar.gz
      URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23)
  FetchContent_MakeAvailable(iso_wcx_zlib)
  set(ISO_WCX_ZLIB_TARGET zlibstatic)
else()
  find_package(ZLIB REQUIRED)
  set(ISO_WCX_ZLIB_TARGET ZLIB::ZLIB)
endif()

# bzip2 ISZ support: compiled statically for all platforms.
# Pin official 1.0.8 source by digest; do not ship DLLs or EXEs.
# Sourceware can return HTTP 200 with an incomplete body (curl error 18).
# CMake tries these mirrors in order; every archive must match the same
# upstream digest before extraction, regardless of download source.
include(FetchContent)
FetchContent_Declare(iso_wcx_bzip2
    URL
        https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
        https://gstreamer.freedesktop.org/src/mirror/bzip2/bzip2-1.0.8.tar.gz
        https://mirrors.edge.kernel.org/sourceware/bzip2/bzip2-1.0.8.tar.gz
    URL_HASH SHA256=ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269
    TLS_VERIFY TRUE)
  FetchContent_GetProperties(iso_wcx_bzip2)
  if(NOT iso_wcx_bzip2_POPULATED)
    FetchContent_Populate(iso_wcx_bzip2)
  endif()
  add_library(iso_wcx_bzip2 STATIC
    "${iso_wcx_bzip2_SOURCE_DIR}/blocksort.c"
    "${iso_wcx_bzip2_SOURCE_DIR}/huffman.c"
    "${iso_wcx_bzip2_SOURCE_DIR}/crctable.c"
    "${iso_wcx_bzip2_SOURCE_DIR}/randtable.c"
    "${iso_wcx_bzip2_SOURCE_DIR}/compress.c"
    "${iso_wcx_bzip2_SOURCE_DIR}/decompress.c"
    "${iso_wcx_bzip2_SOURCE_DIR}/bzlib.c")
  target_include_directories(iso_wcx_bzip2 PUBLIC "${iso_wcx_bzip2_SOURCE_DIR}")
  # Upstream bzip2 1.0.8 uses historical CRT APIs; MSVC /sdl promotes
  # C4996 warnings to errors. Suppress only for this pinned third-party
  # target, preserving /sdl and /guard:cf for the project itself.
  if(MSVC)
    target_compile_definitions(iso_wcx_bzip2 PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
  endif()
set(ISO_WCX_BZIP2_TARGET iso_wcx_bzip2)

# Native CHD v5 decoder: all codec and container libraries are statically
# linked into ISO-WCX. No chdman, helper executable or shared DLL at runtime.
# libchdr is pinned to a reviewed BSD-3-Clause source commit.
set(CHDR_WANT_TESTS OFF CACHE BOOL "No libchdr test EXEs" FORCE)
set(CHDR_FLAC_BACKEND drflac CACHE STRING "" FORCE)
set(CHDR_WANT_RAW_DATA_SECTOR ON CACHE BOOL "" FORCE)
set(CHDR_WANT_SUBCODE ON CACHE BOOL "" FORCE)
set(CHDR_VERIFY_BLOCK_CRC ON CACHE BOOL "" FORCE)
set(CHDR_LOWRAM_TARGET OFF CACHE BOOL "" FORCE)
set(WITH_LZMA_ASM OFF CACHE BOOL "Portable LZMA decoder" FORCE)
set(WITH_SYSTEM_ZLIB OFF CACHE BOOL "Bundled static miniz" FORCE)
set(WITH_SYSTEM_ZSTD OFF CACHE BOOL "Bundled static Zstd" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "No auxiliary runtime DLLs" FORCE)
FetchContent_Declare(iso_wcx_chdr
  GIT_REPOSITORY https://github.com/rtissera/libchdr.git
  GIT_TAG 47d794151b2b64f6aba60304e6480f4f5a2bc24b
  GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(iso_wcx_chdr)

include(CTest)
if(BUILD_TESTING)
  add_executable(archive_edit_fixture tools/archive_edit_fixture.cpp)
  target_include_directories(archive_edit_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME iso_transactional_edit COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_iso_edit.py" "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME udf_bridge_same_length_edit
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_bridge_edit.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME universal_iso_udf_boot_preserving_edit
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_bridge_metadata.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  set_tests_properties(universal_iso_udf_boot_preserving_edit PROPERTIES TIMEOUT 180)
  add_test(NAME image_structure_iso_udf_bridge_namespaces
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_image_report_bridge.py"
      "$<TARGET_FILE:disc_inspect>")
  set_tests_properties(image_structure_iso_udf_bridge_namespaces PROPERTIES TIMEOUT 90)
  add_test(NAME udf_type1_native_resize_delete
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_edit.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  # Includes the full sequential VAT MBR/GPT/Joliet transaction matrix.
  # The instrumented Windows x64 run exceeded the ASan job's 180s default.
  # Keep every case and sanitizer check enabled with a bounded test budget.
  set_tests_properties(udf_type1_native_resize_delete PROPERTIES TIMEOUT 600)
  add_test(NAME udf_type1_space_bitmap_allocator
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_allocator.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME udf_type1_atomic_batch_create
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_batch.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME udf_type1_atomic_mixed_batch
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_mixed_batch.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME udf_type1_file_reclaim_and_reuse
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_reclaim.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME udf_type1_deleted_fid_slot_reuse
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_fid_reuse.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME udf_stage_clone_sparse_parity
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_udf_stage_performance.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  set_tests_properties(udf_stage_clone_sparse_parity PROPERTIES TIMEOUT 240)
  add_test(NAME native_imz_zip_deflate_floppy
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_imz.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_test(NAME native_fixed_vhdx_fat_transactional_write
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fixed_vhdx_edit.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  set_tests_properties(native_fixed_vhdx_fat_transactional_write PROPERTIES TIMEOUT 420)
  add_test(NAME native_dynamic_vhd_fat_transactional_write
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dynamic_vhd_edit.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  set_tests_properties(native_dynamic_vhd_fat_transactional_write PROPERTIES TIMEOUT 420)
  add_test(NAME native_fat_streamed_large_and_fixed_vhd
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fat_streamed_fixed_vhd.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  set_tests_properties(native_fat_streamed_large_and_fixed_vhd PROPERTIES TIMEOUT 300)
  add_test(NAME native_fat16_fat32_raw_transactional_edit
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fat16_fat32_edit.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  set_tests_properties(native_fat16_fat32_raw_transactional_edit PROPERTIES TIMEOUT 180)
  add_test(NAME native_floppy_ima_img_bif_fat12_edit
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_floppy_edit.py"
      "$<TARGET_FILE:archive_edit_fixture>" "$<TARGET_FILE:disc_inspect>")
  add_executable(wim_parts_tests tests/wim_parts.cpp)
  target_include_directories(wim_parts_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME wim_split_parts COMMAND wim_parts_tests)
  add_executable(tc_association_flags_tests tests/tc_association_flags.cpp)
  target_include_directories(tc_association_flags_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME tc_association_158_159_192_222
           COMMAND tc_association_flags_tests)
  # Read-only WIM resource-table prerequisite for future metadata-only edits.
  # This does not enable any new on-disk WIM writer or runtime dependency.
  add_executable(wim_fast_edit_probe_tests tests/wim_fast_edit_probe.cpp)
  target_include_directories(wim_fast_edit_probe_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME wim_fast_edit_read_only_preflight COMMAND wim_fast_edit_probe_tests)
  # Pure math test for the new pre-Apply WIM disk-space lower bound. It
  # intentionally does not create a disk image or reserve disk space.
  add_executable(wim_staging_budget_tests tests/wim_staging_budget.cpp)
  target_include_directories(wim_staging_budget_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME wim_preflight_staging_capacity_budget
    COMMAND wim_staging_budget_tests)
  # No runtime write capability: validate uncompressed on-disk WIM metadata.
  add_executable(wim_metadata_tree_tests tests/wim_metadata_tree.cpp)
  target_include_directories(wim_metadata_tree_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME wim_uncompressed_metadata_tree_read_only COMMAND wim_metadata_tree_tests)
  # Research only: SHA-1 integrity of uncompressed WIM metadata, normal
  # files and ADS referenced by the on-disk lookup table. No write route.
  add_executable(wim_resource_sha1_audit_tests tests/wim_resource_audit.cpp)
  target_include_directories(wim_resource_sha1_audit_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME wim_sha1_metadata_stream_and_ads_audit_read_only
    COMMAND wim_resource_sha1_audit_tests)
  # Pure chunk-table validation on every platform, and genuine raw
  # XPRESS-HUFF Windows Cabinet API compression/decompression roundtrip.
  # This is read-only research, not a fast metadata write path.
  add_executable(wim_chunked_resource_tests tests/wim_chunked_resource.cpp)
  target_include_directories(wim_chunked_resource_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME wim_chunk_table_bounds_and_xpress_huff_read_only
    COMMAND wim_chunked_resource_tests)
endif()
# Standalone inspectors and Setup are developer/test fixtures, never WCX
# runtime dependencies. Release builds with BUILD_TESTING=OFF ship DLLs only.
option(ISO_WCX_BUILD_DEV_TOOLS "Build internal inspection and test EXEs" ${BUILD_TESTING})
if(BUILD_TESTING AND NOT ISO_WCX_BUILD_DEV_TOOLS)
  message(FATAL_ERROR "CTest requires ISO_WCX_BUILD_DEV_TOOLS=ON")
endif()

find_package(Threads REQUIRED)
add_library(iso_disc STATIC src/archive_edit.cpp src/floppy_edit.cpp src/dynamic_vhd_edit.cpp src/vhdx_edit.cpp src/fat_mapped_image.cpp src/iso_edit.cpp src/udf_edit.cpp src/disc.cpp src/image_report.cpp src/rock_ridge.cpp src/cue.cpp src/image_tracks.cpp src/ccd.cpp src/subq.cpp src/legacy_formats.cpp src/compressed_image.cpp src/mds_probe.cpp src/mds_v2.cpp src/mds_v2_tracks.cpp src/cd_audio_wav.cpp third_party/tiny_aes/mds_aes.c src/virtual_archive.cpp src/packed_optical.cpp src/chd_stream.cpp)
target_link_libraries(iso_disc PUBLIC ${ISO_WCX_ZLIB_TARGET} ${ISO_WCX_BZIP2_TARGET} chdr-static Threads::Threads)
if(WIN32)
  target_sources(iso_disc PRIVATE src/wim_archive.cpp src/wim_edit.cpp src/wim_index_report.cpp)
  target_link_libraries(iso_disc PUBLIC advapi32 ole32 oleaut32 uuid bcrypt)
  # Optional direct-update backend. Native-only remains the local default.
  # Stable packaging explicitly enables it with pinned upstream inputs.
  option(ISO_WCX_EXPERIMENTAL_WIMLIB "Compile optional WIM direct-update backend" OFF)
  option(ISO_WCX_STABLE_WIMLIB "Explicitly enable the optional backend in a Stable-channel candidate" OFF)
  if(ISO_WCX_STABLE_WIMLIB AND (NOT ISO_WCX_EXPERIMENTAL_WIMLIB OR NOT ISO_WCX_RC_NUMBER EQUAL 0))
    message(FATAL_ERROR "Stable libwim selection requires RC=0 and the direct backend")
  endif()
  set(ISO_WCX_WIMLIB_INCLUDE_DIR "" CACHE PATH "Directory containing the pinned wimlib 1.14.5 header")
  # Local source rebuilds may target a compatible modified library without
  # disabling DLL integrity checks. No runtime/environment hash override.
  set(ISO_WCX_WIMLIB_CUSTOM_DLL_SHA256 "" CACHE STRING
      "Explicit SHA256 for a locally rebuilt compatible libwim DLL")
  if(NOT ISO_WCX_EXPERIMENTAL_WIMLIB AND NOT ISO_WCX_WIMLIB_CUSTOM_DLL_SHA256 STREQUAL "")
    message(FATAL_ERROR "Custom libwim hash requires ISO_WCX_EXPERIMENTAL_WIMLIB")
  endif()
  if(ISO_WCX_EXPERIMENTAL_WIMLIB)
    if(ISO_WCX_RC_NUMBER EQUAL 0 AND NOT ISO_WCX_STABLE_WIMLIB)
      message(FATAL_ERROR "Stable libwim requires explicit candidate build option")
    endif()
    if(NOT EXISTS "${ISO_WCX_WIMLIB_INCLUDE_DIR}/wimlib.h")
      message(FATAL_ERROR "Supply the pinned upstream wimlib 1.14.5 header")
    endif()
    file(STRINGS "${ISO_WCX_WIMLIB_INCLUDE_DIR}/wimlib.h" _wimlib_version_lines
         REGEX "^#define[ \t]+WIMLIB_(MAJOR|MINOR|PATCH)_VERSION[ \t]+[0-9]+")
    foreach(_field IN ITEMS MAJOR MINOR PATCH)
      unset(_wimlib_${_field})
      foreach(_line IN LISTS _wimlib_version_lines)
        if(_line MATCHES "^#define[ \t]+WIMLIB_${_field}_VERSION[ \t]+([0-9]+)")
          set(_wimlib_${_field} "${CMAKE_MATCH_1}")
        endif()
      endforeach()
    endforeach()
    if(NOT "${_wimlib_MAJOR}.${_wimlib_MINOR}.${_wimlib_PATCH}" STREQUAL "1.14.5")
      message(FATAL_ERROR "Unsupported libwim header ABI; expected 1.14.5")
    endif()
    target_include_directories(iso_disc PRIVATE "${ISO_WCX_WIMLIB_INCLUDE_DIR}")
    target_compile_definitions(iso_disc PRIVATE ISO_WCX_EXPERIMENTAL_WIMLIB=1)
    if(NOT ISO_WCX_WIMLIB_CUSTOM_DLL_SHA256 STREQUAL "")
      string(LENGTH "${ISO_WCX_WIMLIB_CUSTOM_DLL_SHA256}" _wimlib_hash_length)
      if(NOT _wimlib_hash_length EQUAL 64 OR
         NOT ISO_WCX_WIMLIB_CUSTOM_DLL_SHA256 MATCHES "^[0-9a-fA-F]+$")
        message(FATAL_ERROR "Custom libwim SHA256 must be exactly 64 hexadecimal characters")
      endif()
      string(TOLOWER "${ISO_WCX_WIMLIB_CUSTOM_DLL_SHA256}" _wimlib_hash)
      target_compile_definitions(iso_disc PRIVATE
        ISO_WCX_WIMLIB_CUSTOM_DLL_SHA256="${_wimlib_hash}")
      message(STATUS "Local libwim DLL pin enabled; this is not a distributable official binary")
    endif()
    message(STATUS "Experimental WIM direct-update compilation lane enabled")
  endif()
endif()
target_include_directories(iso_disc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
# Compile-only experimental bridge; no archive dispatch or release dependency.
option(ISO_WCX_EXPERIMENTAL_DISCUTILS_BRIDGE "Build the experimental Native AOT bridge" OFF)
option(ISO_WCX_EXPERIMENTAL_DISCUTILS_DISPATCH "Enable test-only VHDX WCX dispatch" OFF)
if(ISO_WCX_EXPERIMENTAL_DISCUTILS_DISPATCH AND (NOT ISO_WCX_EXPERIMENTAL_DISCUTILS_BRIDGE OR NOT BUILD_TESTING))
  message(FATAL_ERROR "DiscUtils WCX dispatch requires the experimental bridge and BUILD_TESTING")
endif()
if(ISO_WCX_EXPERIMENTAL_DISCUTILS_BRIDGE)
  if(NOT WIN32)
    message(FATAL_ERROR "DiscUtils native bridge currently requires Windows")
  endif()
  target_sources(iso_disc PRIVATE src/discutils_bridge.cpp)
  target_compile_definitions(iso_disc PRIVATE ISO_WCX_DISCUTILS_STAGE=1)
  if(BUILD_TESTING)
    add_executable(discutils_wcx_stage_tests tests/discutils_wcx_stage.cpp)
    target_link_libraries(discutils_wcx_stage_tests PRIVATE iso_disc)
  endif()
endif()

if(BUILD_TESTING OR ISO_WCX_EXPERIMENTAL_DISCUTILS_BRIDGE)
  target_sources(iso_disc PRIVATE src/discutils_wcx_plan.cpp)
endif()
if(BUILD_TESTING)
  add_executable(discutils_wcx_plan_tests tests/discutils_wcx_plan.cpp)
  target_link_libraries(discutils_wcx_plan_tests PRIVATE iso_disc)
  target_link_libraries(archive_edit_fixture PRIVATE iso_disc)
  add_executable(image_structure_report_tests tests/image_report.cpp)
  target_link_libraries(image_structure_report_tests PRIVATE iso_disc)
  add_test(NAME image_structure_metadata_export_read_only
           COMMAND image_structure_report_tests)
  add_executable(optical_edit_guard_tests tests/optical_edit_guard.cpp)
  target_include_directories(optical_edit_guard_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME universal_optical_protected_region_guard
           COMMAND optical_edit_guard_tests)
  if(WIN32)
    add_executable(image_stage_clone_tail_tests tests/image_stage_clone_tail_windows.cpp)
    target_include_directories(image_stage_clone_tail_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_features(image_stage_clone_tail_tests PRIVATE cxx_std_20)
    add_test(NAME optical_clone_unaligned_tail COMMAND image_stage_clone_tail_tests)
  endif()
  add_executable(optical_extent_index_tests tests/optical_extent_index.cpp)
  target_include_directories(optical_extent_index_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_compile_features(optical_extent_index_tests PRIVATE cxx_std_20)
  add_test(NAME iso_extent_index_exhaustive_parity
           COMMAND optical_extent_index_tests)
  set_tests_properties(iso_extent_index_exhaustive_parity PROPERTIES TIMEOUT 120)
endif()
target_compile_features(iso_disc PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(iso_disc PRIVATE /W4 /EHsc)
else()
  target_compile_options(iso_disc PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# Native partition mapping is part of the WCX in-process virtual HDD reader.
# It remains read-only and has no external disk DLL dependencies.
add_library(iso_virtual_partitions STATIC
  src/partition_map.cpp src/virtual_disk.cpp src/dynamic_vhd_reader.cpp src/vhdx_reader.cpp src/imz_reader.cpp)
target_include_directories(iso_virtual_partitions PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(iso_virtual_partitions PUBLIC ${ISO_WCX_ZLIB_TARGET})
target_compile_features(iso_virtual_partitions PUBLIC cxx_std_20)

if(MSVC)
  target_compile_options(iso_virtual_partitions PRIVATE /W4 /EHsc)
else()
  target_compile_options(iso_virtual_partitions PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(BUILD_TESTING)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_executable(virtual_partition_tests tests/partition_map.cpp)
  target_link_libraries(virtual_partition_tests PRIVATE iso_virtual_partitions)
  add_test(NAME raw_virtual_disk_mbr_gpt COMMAND virtual_partition_tests)
  add_executable(virtual_disk_tests tests/virtual_disk.cpp)
  target_link_libraries(virtual_disk_tests PRIVATE iso_virtual_partitions)
  add_test(NAME raw_fixed_vhd_read_only COMMAND virtual_disk_tests)
  add_executable(dynamic_vhd_read_fixture tests/dynamic_vhd_read_fixture.cpp)
  target_link_libraries(dynamic_vhd_read_fixture PRIVATE iso_virtual_partitions)
  add_test(NAME native_dynamic_vhd_sparse_bat_and_fat
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dynamic_vhd.py"
            "$<TARGET_FILE:virtual_fat_inspect>"
            "$<TARGET_FILE:virtual_partition_inspect>"
            "$<TARGET_FILE:dynamic_vhd_read_fixture>")
  set_tests_properties(native_dynamic_vhd_sparse_bat_and_fat PROPERTIES TIMEOUT 180)
  add_executable(vhdx_read_fixture tests/vhdx_read_fixture.cpp)
  target_link_libraries(vhdx_read_fixture PRIVATE iso_virtual_partitions)
  add_test(NAME native_vhdx_container_bat_crc32c
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_vhdx.py"
            "$<TARGET_FILE:virtual_partition_inspect>" "$<TARGET_FILE:virtual_fat_inspect>"
            "$<TARGET_FILE:vhdx_read_fixture>")
  set_tests_properties(native_vhdx_container_bat_crc32c PROPERTIES TIMEOUT 120)
  if(WIN32)
    # Independently compare our native VHD parser with Microsoft's built-in
    # Virtual Disk metadata API. Test-only: no mount/attach, no WCX linkage.
    add_executable(windows_virtual_disk_metadata_tests
      tests/windows_virtual_disk_metadata.cpp)
    target_link_libraries(windows_virtual_disk_metadata_tests PRIVATE
      iso_virtual_partitions virtdisk rpcrt4)
    target_compile_definitions(windows_virtual_disk_metadata_tests PRIVATE
      WIN32_LEAN_AND_MEAN NOMINMAX)
    add_test(NAME windows_native_vhd_vs_virtdisk_reference
      COMMAND windows_virtual_disk_metadata_tests)
    set_tests_properties(windows_native_vhd_vs_virtdisk_reference PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 90)
  endif()

endif()

if(ISO_WCX_BUILD_DEV_TOOLS)
  add_executable(virtual_partition_inspect tools/virtual_partition_inspect.cpp)
  target_link_libraries(virtual_partition_inspect PRIVATE iso_virtual_partitions)
endif()

# Built-in native FAT12/16/32 and exFAT readers, linked directly into WCX.
add_library(iso_virtual_fat STATIC src/fat_volume.cpp src/exfat_volume.cpp src/ext_volume.cpp src/ntfs_volume.cpp)
target_include_directories(iso_virtual_fat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(iso_virtual_fat PUBLIC iso_virtual_partitions)
target_compile_features(iso_virtual_fat PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(iso_virtual_fat PRIVATE /W4 /EHsc)
else()
  target_compile_options(iso_virtual_fat PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
target_link_libraries(iso_disc PRIVATE iso_virtual_fat)
if(ISO_WCX_BUILD_DEV_TOOLS)
  add_executable(virtual_fat_inspect tools/virtual_fat_inspect.cpp)
  target_link_libraries(virtual_fat_inspect PRIVATE iso_virtual_fat)
  add_executable(exfat_inspect src/exfat_inspect_tool.cpp)
  target_link_libraries(exfat_inspect PRIVATE iso_virtual_fat)
  add_executable(ext_inspect src/ext_inspect_tool.cpp)
  target_link_libraries(ext_inspect PRIVATE iso_virtual_fat)
  add_executable(ntfs_inspect src/ntfs_inspect_tool.cpp)
  target_link_libraries(ntfs_inspect PRIVATE iso_virtual_fat)
endif()
if(BUILD_TESTING)
  add_executable(update_policy_tests tests/update_policy.cpp)
  target_include_directories(update_policy_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME native_updater_release_metadata_validation COMMAND update_policy_tests)
  add_executable(tc_update_handoff_tests tests/tc_update_handoff.cpp)
  target_include_directories(tc_update_handoff_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME native_tc_update_zip_selection COMMAND tc_update_handoff_tests)
  # Development-only preflight; no update installation code is invoked.
  add_executable(update_package_tests tests/update_package.cpp src/update_package.cpp)
  target_include_directories(update_package_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(update_package_tests PRIVATE ${ISO_WCX_ZLIB_TARGET})
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME native_stable_zip_preflight
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_update_package.py"
            "$<TARGET_FILE:update_package_tests>")
  add_executable(update_transaction_tests tests/update_transaction.cpp src/update_transaction.cpp)
  target_include_directories(update_transaction_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME native_offline_update_transaction COMMAND update_transaction_tests)
  if(WIN32)
    add_executable(update_member_windows_tests tests/update_member_windows.cpp
      src/update_member_windows.cpp src/update_transaction.cpp)
    target_include_directories(update_member_windows_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME native_offline_update_ntfs_fixture COMMAND update_member_windows_tests)
    add_executable(update_journal_windows_tests tests/update_journal_windows.cpp
      src/update_member_windows.cpp src/update_transaction.cpp)
    target_include_directories(update_journal_windows_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME native_offline_update_ntfs_journal COMMAND update_journal_windows_tests)
    set_tests_properties(native_offline_update_ntfs_journal PROPERTIES TIMEOUT 240)
    add_executable(update_prepared_windows_tests tests/update_prepared_windows.cpp
      src/update_prepared_windows.cpp src/update_package.cpp
      src/update_member_windows.cpp src/update_transaction.cpp)
    target_include_directories(update_prepared_windows_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_sources(update_prepared_windows_tests PRIVATE src/update_worker_package.cpp
      src/update_worker_transport.cpp src/update_worker_run.cpp)
    add_library(update_worker_upgrade_fixture MODULE tests/update_worker_upgrade_dll.cpp
      src/update_worker_run.cpp src/update_worker_transport.cpp src/update_worker_package.cpp
      src/update_package.cpp src/update_prepared_windows.cpp src/update_member_windows.cpp
      src/update_transaction.cpp)
    target_include_directories(update_worker_upgrade_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(update_worker_upgrade_fixture PRIVATE ${ISO_WCX_ZLIB_TARGET} bcrypt)
    set_target_properties(update_worker_upgrade_fixture PROPERTIES PREFIX "")
    if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND MSVC)
      target_sources(update_worker_upgrade_fixture PRIVATE tests/update_worker_transport_x86.def)
    endif()
    add_dependencies(update_prepared_windows_tests update_worker_upgrade_fixture)
    target_link_libraries(update_prepared_windows_tests PRIVATE ${ISO_WCX_ZLIB_TARGET} bcrypt)
    add_executable(update_worker_package_windows_tests tests/update_worker_package_windows.cpp
      src/update_worker_package.cpp src/update_package.cpp)
    target_include_directories(update_worker_package_windows_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(update_worker_package_windows_tests PRIVATE ${ISO_WCX_ZLIB_TARGET} bcrypt)
    add_library(update_worker_transport_fixture MODULE tests/update_worker_transport_dll.cpp
      src/update_worker_transport.cpp)
    target_include_directories(update_worker_transport_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND MSVC)
      target_sources(update_worker_transport_fixture PRIVATE tests/update_worker_transport_x86.def)
    endif()
    add_executable(update_worker_transport_windows_tests tests/update_worker_transport_windows.cpp
      src/update_worker_transport.cpp)
    target_include_directories(update_worker_transport_windows_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME native_offline_worker_rundll32_transport
      COMMAND update_worker_transport_windows_tests "$<TARGET_FILE:update_worker_transport_fixture>")
    set_tests_properties(native_offline_worker_rundll32_transport PROPERTIES TIMEOUT 90)
  endif()
  if(WIN32)
    add_executable(tc_update_handoff_fixture tests/tc_update_handoff_windows.cpp)
    target_include_directories(tc_update_handoff_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(tc_update_handoff_fixture PRIVATE shell32)
  endif()
endif()

if(BUILD_TESTING)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME fat12_fat16_fat32_virtual_disk_filesystems
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_virtual_fat.py"
            "$<TARGET_FILE:virtual_fat_inspect>")
  add_test(NAME anex86_fdi_hdi_t98_next_nhd_readonly
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_totalimage_legacy_containers.py"
      "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:virtual_partition_inspect>")
  set_tests_properties(anex86_fdi_hdi_t98_next_nhd_readonly PROPERTIES TIMEOUT 150)
  add_test(NAME exfat_native_volume_read_and_corruption
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_exfat.py"
            "$<TARGET_FILE:exfat_inspect>")
  add_test(NAME ext_native_volume_read_and_corruption
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ext.py"
            "$<TARGET_FILE:ext_inspect>")
  add_test(NAME ntfs_native_mft_index_and_corruption
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ntfs.py"
            "$<TARGET_FILE:ntfs_inspect>")
endif()

if(ISO_WCX_BUILD_DEV_TOOLS)
  add_executable(mds_descriptor_inspect tools/mds_descriptor_inspect.cpp)
  target_link_libraries(mds_descriptor_inspect PRIVATE iso_disc)
  add_executable(disc_inspect tools/disc_inspect.cpp)
  target_link_libraries(disc_inspect PRIVATE iso_disc)
endif()

if(BUILD_TESTING)
  add_executable(universal_diagnostics_contract_tests
    tests/universal_diagnostics_contract.cpp)
  target_include_directories(universal_diagnostics_contract_tests
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME universal_diagnostics_contract
    COMMAND universal_diagnostics_contract_tests)
endif()

if(WIN32)
  enable_language(RC)
  configure_file(src/version.rc.in
                 "${CMAKE_CURRENT_BINARY_DIR}/iso_wcx_version.rc" @ONLY)
  add_library(ISO-WCX MODULE
              src/wcx.cpp src/wcx_updater.cpp src/operation_diagnostics.cpp
              src/update_live_worker.cpp src/update_worker_run.cpp src/update_worker_transport.cpp
              src/update_worker_package.cpp src/update_package.cpp src/update_prepared_windows.cpp
              src/update_member_windows.cpp src/update_transaction.cpp
              src/modern_dialog.cpp src/wim_open_indicator.cpp
              src/tc_registration_audit.cpp src/tc_registration_repair.cpp
              src/universal_diagnostics_bridge.cpp
              src/vendor/universal_diagnostics_embedded.cpp
              "${CMAKE_CURRENT_BINARY_DIR}/iso_wcx_version.rc")
  target_link_libraries(ISO-WCX PRIVATE iso_disc winhttp bcrypt advapi32 shell32 comdlg32 user32 gdi32)
  if(ISO_WCX_EXPERIMENTAL_DISCUTILS_DISPATCH)
    target_compile_definitions(ISO-WCX PRIVATE ISO_WCX_EXPERIMENTAL_DISCUTILS_DISPATCH=1)
    if(BUILD_TESTING)
      add_executable(discutils_wcx_dispatch_tests tests/discutils_wcx_dispatch.cpp)
      target_link_libraries(discutils_wcx_dispatch_tests PRIVATE iso_disc)
      add_dependencies(discutils_wcx_dispatch_tests ISO-WCX)
    endif()
  endif()
  target_compile_definitions(ISO-WCX PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
    ISO_WCX_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    ISO_WCX_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    ISO_WCX_VERSION_PATCH=${ISO_WCX_EFFECTIVE_PATCH}
    ISO_WCX_RC_NUMBER=${ISO_WCX_RC_NUMBER}
    ISO_WCX_BUILD_NUMBER=${ISO_WCX_BUILD_NUMBER})
  if(MSVC)
    target_compile_options(ISO-WCX PRIVATE /W4 /EHsc /utf-8)
  else()
    target_compile_options(ISO-WCX PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_sources(ISO-WCX PRIVATE src/wcx_x86.def)
    set(WCX_SUFFIX ".wcx")
    # Historical association helper is a test-only executable.
    # It is never required or packaged with the WCX plugin.
    if(ISO_WCX_BUILD_DEV_TOOLS)
      add_executable(ISO-WCX-Setup WIN32 tools/tc_setup.cpp)
    target_include_directories(ISO-WCX-Setup PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_features(ISO-WCX-Setup PRIVATE cxx_std_20)
    target_compile_definitions(ISO-WCX-Setup PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(ISO-WCX-Setup PRIVATE shell32 advapi32)
    if(MSVC)
      target_compile_options(ISO-WCX-Setup PRIVATE /W4 /EHsc)
    endif()
    if(BUILD_TESTING)
      find_package(Python3 COMPONENTS Interpreter QUIET)
      if(Python3_Interpreter_FOUND)
        add_test(NAME tc_setup_association_repair
          COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_tc_setup.py"
                  "$<TARGET_FILE:ISO-WCX-Setup>")
      endif()
    endif()
    endif() # ISO_WCX_BUILD_DEV_TOOLS
  else()
    set(WCX_SUFFIX ".wcx64")
  endif()
  set_target_properties(ISO-WCX PROPERTIES PREFIX "" SUFFIX "${WCX_SUFFIX}")
  if(BUILD_TESTING)
    add_executable(tc_registration_audit_test
      tests/tc_registration_audit.cpp src/tc_registration_audit.cpp)
    target_include_directories(tc_registration_audit_test
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    # Exercise the same Stable/Preview extension list as the actual WCX DLL.
    target_compile_definitions(tc_registration_audit_test PRIVATE
      ISO_WCX_RC_NUMBER=${ISO_WCX_RC_NUMBER})
    target_link_libraries(tc_registration_audit_test PRIVATE advapi32)
    add_test(NAME tc_wcx_registration_readonly_audit
      COMMAND tc_registration_audit_test)
    add_executable(tc_registration_repair_test
      tests/tc_registration_repair.cpp src/tc_registration_repair.cpp
      src/modern_dialog.cpp)
    target_include_directories(tc_registration_repair_test
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    # Match the WCX binary channel when testing association repair.
    target_compile_definitions(tc_registration_repair_test PRIVATE
      ISO_WCX_RC_NUMBER=${ISO_WCX_RC_NUMBER})
    target_link_libraries(tc_registration_repair_test PRIVATE advapi32 shell32)
    add_test(NAME tc_wcx_native_offline_association_fix
      COMMAND tc_registration_repair_test)
    add_executable(universal_diagnostics_windows_test
      tests/universal_diagnostics_windows.cpp
      src/universal_diagnostics_bridge.cpp
      src/vendor/universal_diagnostics_embedded.cpp)
    target_include_directories(universal_diagnostics_windows_test
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
              "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(universal_diagnostics_windows_test PRIVATE bcrypt)
    add_test(NAME universal_diagnostics_windows_embedded
      COMMAND universal_diagnostics_windows_test)
    set_tests_properties(universal_diagnostics_windows_embedded PROPERTIES TIMEOUT 40)
    # The Configure window uses BS_NOTIFY for high-DPI keyboard focus.
    # A focus event must never trigger Check/Export/Fix action buttons.
    add_executable(wcx_settings_command_tests tests/settings_command_dispatch.cpp)
    target_include_directories(wcx_settings_command_tests
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME wcx_settings_focus_does_not_click
      COMMAND wcx_settings_command_tests)
    add_executable(wcx_tc_image_selection_tests tests/tc_image_selection_windows.cpp)
    target_include_directories(wcx_tc_image_selection_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(wcx_tc_image_selection_tests PRIVATE user32)
    add_test(NAME wcx_export_preselects_current_tc_image COMMAND wcx_tc_image_selection_tests)
    add_executable(wcx_host_dispatch_diagnostics_tests
      tests/wcx_host_dispatch_diagnostics.cpp src/operation_diagnostics.cpp)
    target_include_directories(wcx_host_dispatch_diagnostics_tests
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(wcx_host_dispatch_diagnostics_tests PRIVATE shell32)
    target_compile_definitions(wcx_host_dispatch_diagnostics_tests
      PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    add_test(NAME wcx_inprocess_host_f5_dispatch_diagnostics
      COMMAND wcx_host_dispatch_diagnostics_tests)
    add_executable(wcx_smoke tests/wcx_smoke.cpp)
    add_executable(wcx_virtual_fat_smoke tests/wcx_virtual_fat_smoke.cpp)
    add_executable(wcx_packed_smoke tests/wcx_packed_smoke.cpp)
    add_executable(wcx_wim_smoke tests/wcx_wim_smoke.cpp)
    target_link_libraries(wcx_wim_smoke PRIVATE iso_disc advapi32)
    add_executable(wim_panel_cache_windows_tests tests/wim_panel_cache_windows.cpp)
    target_link_libraries(wim_panel_cache_windows_tests PRIVATE iso_disc)
    add_test(NAME wim_panel_metadata_cache_identity_and_invalidation
      COMMAND wim_panel_cache_windows_tests)
    set_tests_properties(wim_panel_metadata_cache_identity_and_invalidation
      PROPERTIES TIMEOUT 120)
    add_executable(iso_panel_cache_windows_tests tests/iso_panel_cache_windows.cpp)
    target_link_libraries(iso_panel_cache_windows_tests PRIVATE iso_disc)
    add_test(NAME iso_panel_metadata_cache_identity_and_invalidation
      COMMAND iso_panel_cache_windows_tests)
    set_tests_properties(iso_panel_metadata_cache_identity_and_invalidation
      PROPERTIES TIMEOUT 120)
    # Dedicated desktop regression: force the legacy window in this test
    # executable only. A CTest timeout makes any destructor hang a failure.
    add_executable(wim_open_indicator_windows_tests
      tests/wim_open_indicator_windows.cpp src/wim_open_indicator.cpp)
    target_include_directories(wim_open_indicator_windows_tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_definitions(wim_open_indicator_windows_tests PRIVATE
      WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
      ISO_WCX_TEST_FORCE_WIM_FALLBACK=1
      ISO_WCX_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
      ISO_WCX_VERSION_MINOR=${PROJECT_VERSION_MINOR}
      ISO_WCX_VERSION_PATCH=${ISO_WCX_EFFECTIVE_PATCH}
      ISO_WCX_RC_NUMBER=${ISO_WCX_RC_NUMBER}
      ISO_WCX_BUILD_NUMBER=${ISO_WCX_BUILD_NUMBER})
    target_link_libraries(wim_open_indicator_windows_tests PRIVATE user32 gdi32 Threads::Threads)
    if(MSVC)
      target_compile_options(wim_open_indicator_windows_tests PRIVATE /utf-8)
    endif()
    add_test(NAME wim_open_indicator_fallback_window_shutdown
      COMMAND wim_open_indicator_windows_tests)
    set_tests_properties(wim_open_indicator_fallback_window_shutdown PROPERTIES TIMEOUT 50)
    # Independent Windows Imaging API capture -> read-only WIM resource
    # audit. XPRESS and LZX are generated by the actual OS rather than
    # handwritten container records; no source WIM is modified.
    add_executable(wim_real_wimgapi_audit_tests
      tests/wim_native_capture_audit_windows.cpp)
    target_include_directories(wim_real_wimgapi_audit_tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME wim_real_wimgapi_xpress_lzx_sha1_read_only
      COMMAND wim_real_wimgapi_audit_tests)
    set_tests_properties(wim_real_wimgapi_xpress_lzx_sha1_read_only
      PROPERTIES TIMEOUT 150)
    # Reuse DISM-GUI's mount registry and machine-local writer lease concepts.
    # Only Win32 APIs are used; this never mounts a system image.
    add_executable(wim_edit_preflight_windows_tests
      tests/wim_edit_preflight_windows.cpp)
    target_include_directories(wim_edit_preflight_windows_tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME wim_mount_registry_and_local_edit_lease
      COMMAND wim_edit_preflight_windows_tests)
    set_tests_properties(wim_mount_registry_and_local_edit_lease
      PROPERTIES TIMEOUT 60)
    # Native path-free Win32 scratch diagnosis and sharing-handle regression.
    add_executable(wim_scratch_cleanup_diagnostics_windows_tests
      tests/wim_scratch_cleanup_diagnostics_windows.cpp)
    target_include_directories(wim_scratch_cleanup_diagnostics_windows_tests
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(wim_scratch_cleanup_diagnostics_windows_tests
      PRIVATE advapi32)
    add_test(NAME wim_scratch_delete_pending_and_sharing_probe
      COMMAND wim_scratch_cleanup_diagnostics_windows_tests)
    set_tests_properties(wim_scratch_delete_pending_and_sharing_probe
      PROPERTIES TIMEOUT 30)
    # Shared transaction safety for both ISO and WIM, including archived
    # path swaps or same-size external writes with a restored timestamp.
    add_executable(edit_transaction_source_identity_tests
      tests/edit_transaction_source_identity.cpp)
    target_include_directories(edit_transaction_source_identity_tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME iso_wim_source_ntfs_identity_and_mutation_guard
      COMMAND edit_transaction_source_identity_tests)
    set_tests_properties(iso_wim_source_ntfs_identity_and_mutation_guard
      PROPERTIES TIMEOUT 60)
    add_executable(wcx_iso_edit_runner tests/wcx_iso_edit_runner.cpp)
    add_test(NAME wcx_wim_multi_image_lzx_esd
      COMMAND wcx_wim_smoke "$<TARGET_FILE:ISO-WCX>")
    set_tests_properties(wcx_wim_multi_image_lzx_esd PROPERTIES TIMEOUT 360)
    add_test(NAME wcx_iso_f5_padded_add_replace_delete
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_iso_edit.py"
              "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_iso_edit_runner>")
    set_tests_properties(wcx_iso_f5_padded_add_replace_delete PROPERTIES TIMEOUT 90)
    # Test the exact WCX DLL ABI on Windows, not just the core editor.
    add_test(NAME wcx_readonly_udf_bridge_f5_reopen_extract
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_readonly_udf_bridge.py"
              "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_iso_edit_runner>"
              "$<TARGET_FILE:wcx_packed_smoke>" "$<TARGET_FILE:disc_inspect>")
    set_tests_properties(wcx_readonly_udf_bridge_f5_reopen_extract PROPERTIES TIMEOUT 180)
    add_test(NAME wcx_load_list_extract COMMAND wcx_smoke "$<TARGET_FILE:ISO-WCX>")
  endif()
endif()

if(BUILD_TESTING)
  add_executable(chd_parallel_read_tests tests/chd_parallel_read.cpp)
  target_link_libraries(chd_parallel_read_tests PRIVATE iso_disc Threads::Threads)
  add_executable(chd_rf64_gate tests/chd_rf64_gate.cpp)
  target_link_libraries(chd_rf64_gate PRIVATE iso_disc)
  add_executable(cd_audio_wav_tests tests/test_cd_audio_wav.cpp)
  target_link_libraries(cd_audio_wav_tests PRIVATE iso_disc)
  add_test(NAME native_chd_cdda_wav_and_rf64_headers COMMAND cd_audio_wav_tests)
  add_executable(subq_unit_tests tests/subq_unit.cpp)
  target_link_libraries(subq_unit_tests PRIVATE iso_disc)
  add_test(NAME clonecd_subq_crc_decode COMMAND subq_unit_tests)
  add_executable(legacy_timestamp_tests tests/legacy_timestamps.cpp)
  target_link_libraries(legacy_timestamp_tests PRIVATE iso_disc)
  add_test(NAME legacy_timestamp_encoding COMMAND legacy_timestamp_tests)
  add_executable(mbr_chs_tests tests/mbr_chs.cpp)
  target_include_directories(mbr_chs_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME dell_t560_mbr_chs_geometry COMMAND mbr_chs_tests)
  add_executable(rock_ridge_metadata_tests tests/rock_ridge_metadata.cpp)
  target_link_libraries(rock_ridge_metadata_tests PRIVATE iso_disc)
  add_test(NAME rock_ridge_px_tf_ce_metadata COMMAND rock_ridge_metadata_tests)
  add_executable(mds_descriptor_probe_tests tests/mds_descriptor_probe.cpp)
  target_link_libraries(mds_descriptor_probe_tests PRIVATE iso_disc)
  add_test(NAME mds_v1_v2_mdx_metadata_bounds COMMAND mds_descriptor_probe_tests)
  add_executable(mds_crypto_vectors_tests tests/mds_crypto_vectors.cpp)
  target_link_libraries(mds_crypto_vectors_tests PRIVATE iso_disc)
  add_test(NAME mdsv2_ripemd160_nist_vectors COMMAND mds_crypto_vectors_tests)
  add_executable(copy_transaction_tests tests/copy_transaction.cpp)
  target_link_libraries(copy_transaction_tests PRIVATE iso_disc)
  add_test(NAME copy_transaction_rollback COMMAND copy_transaction_tests)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME clonecd_track_smoke
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_clonecd.py" "$<TARGET_FILE:disc_inspect>")
    add_test(NAME cue_track_smoke
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cue.py" "$<TARGET_FILE:disc_inspect>")
    add_test(NAME nrg_mds_track_smoke
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_nrg_mds.py" "$<TARGET_FILE:disc_inspect>")
    if(UNIX)
      add_test(NAME independent_libarchive_iso
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_independent_iso.py" "$<TARGET_FILE:disc_inspect>")
      set_tests_properties(independent_libarchive_iso PROPERTIES SKIP_RETURN_CODE 77)
      # Test independently mastered BIOS+EFI El Torito media. xorriso is
      # used only by CTest; no new runtime tool ships with ISO-WCX.
      find_program(ISO_WCX_XORRISO_EXECUTABLE NAMES xorriso)
      if(ISO_WCX_XORRISO_EXECUTABLE)
        add_test(NAME independent_xorriso_dual_boot_iso_edit
          COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_xorriso_el_torito_iso.py"
            "$<TARGET_FILE:archive_edit_fixture>"
            "${ISO_WCX_XORRISO_EXECUTABLE}")
        set_tests_properties(independent_xorriso_dual_boot_iso_edit
          PROPERTIES TIMEOUT 240)
        add_test(NAME independent_xorriso_partition_offset_edit
          COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_partition_offset_xorriso.py"
            "$<TARGET_FILE:archive_edit_fixture>"
            "${ISO_WCX_XORRISO_EXECUTABLE}")
        set_tests_properties(independent_xorriso_partition_offset_edit
          PROPERTIES TIMEOUT 300)
      endif()
    endif()
    add_test(NAME disc_compatibility_v070
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compat_v070.py" "$<TARGET_FILE:disc_inspect>")
    add_test(NAME legacy_boot_xbox_smoke
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_legacy_formats.py" "$<TARGET_FILE:disc_inspect>")
    add_test(NAME compressed_iso_smoke
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compressed_iso.py" "$<TARGET_FILE:disc_inspect>")
    add_test(NAME iso_extended_attributes
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_iso_attrs_v012.py" "$<TARGET_FILE:disc_inspect>")
    if(WIN32)
      add_test(NAME packed_optical_isz_daa_chd_wcx
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_packed_optical.py"
          "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_packed_smoke>")
    else()
      add_test(NAME packed_optical_isz_daa_chd_core
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_packed_optical.py"
          "$<TARGET_FILE:disc_inspect>")
    endif()
    if(WIN32)
      add_test(NAME native_isz_multisegment_wcx
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_isz_multisegment.py"
          "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_packed_smoke>")
    else()
      add_test(NAME native_isz_multisegment_core
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_isz_multisegment.py"
          "$<TARGET_FILE:disc_inspect>")
    endif()
    if(WIN32)
      add_test(NAME chd_cdda_wav_wcx_win32_win64
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_chd_cdda_wcx.py"
                "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:ISO-WCX>"
                "$<TARGET_FILE:wcx_packed_smoke>"
                "$<TARGET_FILE:chd_parallel_read_tests>")
    else()
      add_test(NAME chd_cdda_wav_native_cdrom_geometry
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_chd_cdda_wcx.py"
                "$<TARGET_FILE:disc_inspect>"
                "$<TARGET_FILE:chd_parallel_read_tests>")
    endif()
    add_test(NAME chd_rf64_64bit_seek_corruption_cancel
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_chd_rf64_sparse.py"
        "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:chd_rf64_gate>")
    set_tests_properties(chd_rf64_64bit_seek_corruption_cancel PROPERTIES TIMEOUT 180)
    if(WIN32)
      # Keep multi-gigabyte WCX header checking fast, including Win32.
      # ReadHeaderExW must carry both high size words without extracting.
      add_test(NAME chd_rf64_wcx_highword_win32_win64
        COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_chd_rf64_sparse.py"
          "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:chd_rf64_gate>"
          "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_packed_smoke>")
      set_tests_properties(chd_rf64_wcx_highword_win32_win64 PROPERTIES TIMEOUT 180)
    endif()
    # Genuine MAME-produced compressed CD/DVD CHD fixtures, available in
    # the Linux preview CI job. chdman is test-only, never a WCX dependency.
    find_program(ISO_WCX_CHDMAN_EXECUTABLE NAMES chdman)
    if(ISO_WCX_CHDMAN_EXECUTABLE)
      add_test(NAME external_chdman_compressed_chd
        COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_chdman_interop.py"
          "$<TARGET_FILE:disc_inspect>")
      set_tests_properties(external_chdman_compressed_chd PROPERTIES TIMEOUT 240)
    endif()
    add_test(NAME integrated_virtual_disk_fat_wcx
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_fat.py" "$<TARGET_FILE:disc_inspect>")
    set_tests_properties(integrated_virtual_disk_fat_wcx PROPERTIES TIMEOUT 180)
    add_test(NAME integrated_virtual_disk_exfat_wcx
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_exfat.py" "$<TARGET_FILE:disc_inspect>")
    set_tests_properties(integrated_virtual_disk_exfat_wcx PROPERTIES TIMEOUT 180)
    add_test(NAME integrated_virtual_disk_ext_wcx
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_ext.py" "$<TARGET_FILE:disc_inspect>")
    set_tests_properties(integrated_virtual_disk_ext_wcx PROPERTIES TIMEOUT 180)
    add_test(NAME integrated_virtual_disk_ntfs_wcx
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_ntfs.py" "$<TARGET_FILE:disc_inspect>")
    set_tests_properties(integrated_virtual_disk_ntfs_wcx PROPERTIES TIMEOUT 180)
    if(WIN32)
      add_test(NAME integrated_virtual_disk_fat_wcx_exports
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_fat.py"
          "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:ISO-WCX>"
          "$<TARGET_FILE:wcx_virtual_fat_smoke>")
      set_tests_properties(integrated_virtual_disk_fat_wcx_exports PROPERTIES TIMEOUT 180)
      add_executable(wcx_virtual_exfat_smoke tests/wcx_virtual_exfat_smoke.cpp)
      add_test(NAME integrated_virtual_disk_exfat_wcx_exports
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_exfat.py"
          "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_virtual_exfat_smoke>")
      set_tests_properties(integrated_virtual_disk_exfat_wcx_exports PROPERTIES TIMEOUT 180)
      add_executable(wcx_virtual_ext_smoke tests/wcx_virtual_ext_smoke.cpp)
      add_test(NAME integrated_virtual_disk_ext_wcx_exports
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_ext.py"
          "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_virtual_ext_smoke>")
      set_tests_properties(integrated_virtual_disk_ext_wcx_exports PROPERTIES TIMEOUT 180)
      add_executable(wcx_virtual_ntfs_smoke tests/wcx_virtual_ntfs_smoke.cpp)
      add_test(NAME integrated_virtual_disk_ntfs_wcx_exports
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wcx_virtual_ntfs.py"
          "$<TARGET_FILE:disc_inspect>" "$<TARGET_FILE:ISO-WCX>" "$<TARGET_FILE:wcx_virtual_ntfs_smoke>")
      set_tests_properties(integrated_virtual_disk_ntfs_wcx_exports PROPERTIES TIMEOUT 180)
    endif()
    add_test(NAME iso_udf_image_smoke
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_images.py" "$<TARGET_FILE:disc_inspect>")
    add_test(NAME disc_descriptor_mutations
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mutations.py" "$<TARGET_FILE:disc_inspect>")
  endif()
endif()

# Validate the pinned-key verification primitive against a locally generated
# ephemeral P-256 key; no private signing key is committed or published.
if(BUILD_TESTING AND WIN32)
  add_executable(signed_update_windows_tests tests/signed_update_windows.cpp)
  target_include_directories(signed_update_windows_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(signed_update_windows_tests PRIVATE bcrypt)
  add_test(NAME signed_update_bcrypt_valid_and_tampered
    COMMAND signed_update_windows_tests)
endif()

# Retain the small standalone safe binary-reader regression test from main.
if(BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/binary_reader_tests.cpp")
  add_executable(binary_reader_tests tests/binary_reader_tests.cpp)
  target_include_directories(binary_reader_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  add_test(NAME binary_reader_tests COMMAND binary_reader_tests)
endif()


# A real compiler target probes MSVC draft mode after CMake generation.
if(BUILD_TESTING AND MSVC AND ISO_WCX_CXX_STANDARD STREQUAL "26")
  add_executable(msvc_cxx26_dialect_probe tests/msvc_cxx26_dialect_probe.cpp)
  add_test(NAME msvc_cxx26_dialect_verified
           COMMAND "$<TARGET_FILE:msvc_cxx26_dialect_probe>")
endif()
