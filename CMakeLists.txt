cmake_minimum_required(VERSION 3.16)

project(kd_racon VERSION 1.5.0
                 LANGUAGES C CXX
                 DESCRIPTION "Kairyu-DNA kd-racon (PointerPol): ARM64 NEON SIMD consensus module derived from Racon 1.5.0.")

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin)

include(GNUInstallDirs)

option(KD_RACON_USE_LIBDEFLATE "Use libdeflate for accelerated gzip/BGZF reading when available" ON)
option(KD_RACON_AVX2 "Enable AVX2 on x86_64 builds (default is portable SSE4.1)" OFF)
option(KD_RACON_BUILD_RACON_ALIAS "Also build a racon executable alias alongside kd-racon" OFF)

find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

# Optional libdeflate detection (portable across Homebrew macOS and Ubuntu Linux)
set(KD_RACON_LIBDEFLATE_FOUND OFF)
if (KD_RACON_USE_LIBDEFLATE)
  find_path(LIBDEFLATE_INCLUDE_DIR
    NAMES libdeflate.h
    PATHS /opt/homebrew/opt/libdeflate/include /opt/homebrew/include /usr/local/include /usr/include)
  find_library(LIBDEFLATE_LIBRARY
    NAMES deflate libdeflate
    PATHS /opt/homebrew/opt/libdeflate/lib /opt/homebrew/lib /usr/local/lib /usr/lib)
  if (LIBDEFLATE_INCLUDE_DIR AND LIBDEFLATE_LIBRARY)
    set(KD_RACON_LIBDEFLATE_FOUND ON)
    message(STATUS "kd-racon: found libdeflate (${LIBDEFLATE_LIBRARY})")
  else ()
    message(STATUS "kd-racon: libdeflate not found, using buffered zlib fallback")
  endif ()
endif ()

# Portable SIMD compiler flags (zero -march=native, zero x86 flags on ARM64)
set(KD_RACON_SIMD_FLAGS "")
if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)")
  message(STATUS "kd-racon: target ARM64 with native NEON SPOA SIMD (-O3)")
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)")
  if (KD_RACON_AVX2)
    list(APPEND KD_RACON_SIMD_FLAGS -mavx2)
    message(STATUS "kd-racon: target x86_64 with AVX2 SPOA SIMD")
  else ()
    list(APPEND KD_RACON_SIMD_FLAGS -msse4.1)
    message(STATUS "kd-racon: target x86_64 with portable SSE4.1 SPOA SIMD")
  endif ()
endif ()

# Vendored MIT edlib v1.2.7
add_library(kd_edlib STATIC
  third_party/edlib/edlib/src/edlib.cpp)
target_include_directories(kd_edlib PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/edlib/edlib/include)
target_compile_options(kd_edlib PRIVATE -O3)

# Vendored MIT spoa 4.0.8 + native ARM64 NEON SIMD backend
add_library(kd_spoa STATIC
  third_party/spoa/src/alignment_engine.cpp
  third_party/spoa/src/graph.cpp
  third_party/spoa/src/simd_alignment_engine_dispatcher.cpp
  third_party/spoa/src/sisd_alignment_engine.cpp)
target_include_directories(kd_spoa PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/spoa/include)
target_compile_options(kd_spoa PRIVATE -O3 -Wall -Wextra -pedantic ${KD_RACON_SIMD_FLAGS})
if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(kd_spoa PRIVATE -Wno-aligned-new -Wno-ignored-attributes)
endif ()

# Header-only vendored MIT bioparser 3.0.15 (with optional libdeflate) & thread_pool 4.0.0
add_library(kd_bioparser INTERFACE)
target_include_directories(kd_bioparser INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/bioparser/include)
target_link_libraries(kd_bioparser INTERFACE ZLIB::ZLIB)
if (KD_RACON_LIBDEFLATE_FOUND)
  target_include_directories(kd_bioparser INTERFACE ${LIBDEFLATE_INCLUDE_DIR})
  target_link_libraries(kd_bioparser INTERFACE ${LIBDEFLATE_LIBRARY})
  target_compile_definitions(kd_bioparser INTERFACE KD_RACON_HAVE_LIBDEFLATE=1)
endif ()

add_library(kd_thread_pool INTERFACE)
target_include_directories(kd_thread_pool INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/thread_pool/include)
target_link_libraries(kd_thread_pool INTERFACE Threads::Threads)

# Core racon library
add_library(kd_racon_lib STATIC
  src/logger.cpp
  src/polisher.cpp
  src/overlap.cpp
  src/sequence.cpp
  src/window.cpp)
target_include_directories(kd_racon_lib PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(kd_racon_lib PUBLIC
  kd_bioparser
  kd_edlib
  kd_spoa
  kd_thread_pool)
target_compile_options(kd_racon_lib PRIVATE -O3 -Wall -Wextra -pedantic ${KD_RACON_SIMD_FLAGS})

# Main kd-racon executable
add_executable(kd-racon
  src/main.cpp)
target_link_libraries(kd-racon PRIVATE kd_racon_lib)
target_compile_definitions(kd-racon PRIVATE VERSION="${PROJECT_VERSION}")
target_compile_options(kd-racon PRIVATE -O3 -Wall -Wextra -pedantic ${KD_RACON_SIMD_FLAGS})

install(TARGETS kd-racon DESTINATION ${CMAKE_INSTALL_BINDIR})

if (KD_RACON_BUILD_RACON_ALIAS)
  add_executable(racon_alias src/main.cpp)
  target_link_libraries(racon_alias PRIVATE kd_racon_lib)
  target_compile_definitions(racon_alias PRIVATE VERSION="${PROJECT_VERSION}")
  set_target_properties(racon_alias PROPERTIES OUTPUT_NAME racon)
endif ()
