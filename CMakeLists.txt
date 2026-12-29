cmake_minimum_required(VERSION 3.25)
project(capsule VERSION 0.9.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CAPSULE_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(CAPSULE_BUILD_TESTS "Build Capsule unit and integration tests" ON)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(OPENSSL REQUIRED IMPORTED_TARGET openssl)
pkg_check_modules(ZLIB REQUIRED IMPORTED_TARGET zlib)
pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)
pkg_check_modules(LZMA REQUIRED IMPORTED_TARGET liblzma)
pkg_check_modules(LZ4 REQUIRED IMPORTED_TARGET liblz4)

add_library(capsule_core STATIC
  src/json.cpp
  src/paths.cpp
  src/elf.cpp
  src/desktop.cpp
  src/icon.cpp
  src/squashfs.cpp
  src/extract.cpp
  src/db.cpp
  src/procs.cpp
  src/hyprland.cpp
  src/launch.cpp
  src/net.cpp
  src/zsync.cpp
  src/install.cpp
  src/updater.cpp
  src/watcher.cpp
  src/cli.cpp
)

target_include_directories(capsule_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(capsule_core PUBLIC CAPSULE_VERSION="${PROJECT_VERSION}")

target_link_libraries(capsule_core PUBLIC
  Threads::Threads
  PkgConfig::SQLITE3
  PkgConfig::CURL
  PkgConfig::OPENSSL
  PkgConfig::ZLIB
  PkgConfig::ZSTD
  PkgConfig::LZMA
  PkgConfig::LZ4
)

function(capsule_apply_flags target_name)
  target_compile_options(${target_name} PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wno-missing-field-initializers
    -fstack-protector-strong
    -fstack-clash-protection
    -fPIE
  )
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    target_compile_options(${target_name} PRIVATE -fcf-protection=full)
  endif()
  if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT CAPSULE_ENABLE_SANITIZERS)
    target_compile_options(${target_name} PRIVATE
      -U_FORTIFY_SOURCE
      -D_FORTIFY_SOURCE=3
      -D_GLIBCXX_ASSERTIONS
    )
  endif()
  if(CAPSULE_ENABLE_SANITIZERS)
    target_compile_options(${target_name} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(${target_name} PRIVATE -fsanitize=address,undefined)
  endif()
endfunction()

capsule_apply_flags(capsule_core)

add_executable(capsule src/main.cpp)
target_link_libraries(capsule PRIVATE capsule_core)
capsule_apply_flags(capsule)
target_link_options(capsule PRIVATE -pie -Wl,-z,relro,-z,now -Wl,-z,noexecstack)

if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT CAPSULE_ENABLE_SANITIZERS)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT ipo_ok)
  if(ipo_ok)
    set_property(TARGET capsule_core capsule PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  endif()
  target_link_options(capsule PRIVATE -s)
endif()

if(CAPSULE_BUILD_TESTS)
  enable_testing()
  add_executable(capsule_tests tests/capsule_tests.cpp)
  target_link_libraries(capsule_tests PRIVATE capsule_core)
  capsule_apply_flags(capsule_tests)
  add_test(NAME capsule_tests COMMAND capsule_tests)
  find_program(QUICKSHELL_EXECUTABLE qs)
  find_program(JQ_EXECUTABLE jq)
  if(QUICKSHELL_EXECUTABLE AND JQ_EXECUTABLE AND EXISTS "/usr/share/omarchy/shell/Ui")
    add_test(NAME capsule_bar COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/bar_smoke.sh")
  endif()
  find_program(NODE_EXECUTABLE node)
  if(NODE_EXECUTABLE)
    add_test(NAME capsule_store COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/store_tests.js")
  endif()
endif()
