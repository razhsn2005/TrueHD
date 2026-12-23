cmake_minimum_required(VERSION 3.24)
project(thd VERSION 0.6.0 LANGUAGES C CXX
        DESCRIPTION "Independent Dolby TrueHD (MLP) codec")

# ---------------------------------------------------------------------------
# Toolchain policy: GCC/G++ only (MinGW-w64 on Windows). See docs/FEASIBILITY.md §7.
# ---------------------------------------------------------------------------
if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  message(FATAL_ERROR
    "thd must be built with GCC/G++ (MinGW-w64 on Windows). "
    "Detected C='${CMAKE_C_COMPILER_ID}' CXX='${CMAKE_CXX_COMPILER_ID}'. "
    "Configure a fresh build directory with -G \"MinGW Makefiles\" "
    "-DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++.")
endif()
if(MSVC)
  message(FATAL_ERROR "MSVC is not supported by project policy.")
endif()
if(WIN32 AND NOT MINGW)
  message(FATAL_ERROR "On Windows, only the MinGW-w64 GCC toolchain is supported.")
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(THD_UBSAN_TRAP "Build with -fsanitize=undefined (trap mode)" OFF)
option(THD_STATIC_RUNTIME "Link executables statically (no MinGW runtime DLLs)" ON)
set(THD_VECTOR_DIR "${CMAKE_SOURCE_DIR}/_refs/vectors" CACHE PATH
    "Directory with independent test vectors (see tools/scripts/fetch_vectors.sh)")

add_library(thd_warnings INTERFACE)
target_compile_options(thd_warnings INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wcast-align -Wformat=2 -Wundef
  $<$<COMPILE_LANGUAGE:CXX>:-Wnon-virtual-dtor -Wold-style-cast>
  $<$<COMPILE_LANGUAGE:C>:-Wstrict-prototypes>)
if(THD_UBSAN_TRAP)
  target_compile_options(thd_warnings INTERFACE -fsanitize=undefined -fsanitize-trap=undefined)
  target_link_options(thd_warnings INTERFACE -fsanitize=undefined -fsanitize-trap=undefined)
endif()

function(thd_executable_options tgt)
  if(THD_STATIC_RUNTIME AND MINGW)
    target_link_options(${tgt} PRIVATE -static)
  endif()
endfunction()

# --- C17 low-level kernels -------------------------------------------------
add_library(thd_crc STATIC src/core/crc.c)
target_include_directories(thd_crc PUBLIC src/core)
target_link_libraries(thd_crc PRIVATE thd_warnings)

# --- C++20 core --------------------------------------------------------------
add_library(thd_core STATIC
  src/core/status.cpp
  src/core/major_sync.cpp
  src/core/access_unit.cpp
  src/core/stream.cpp
  src/core/mlp_syntax.cpp
  src/core/presentation.cpp
  src/core/parser.cpp
  src/core/mlp_dsp.cpp
  src/core/decoder.cpp)
target_include_directories(thd_core PUBLIC src/core)
target_link_libraries(thd_core PUBLIC thd_crc PRIVATE thd_warnings)

# --- Elementary encoder and PCM file I/O ---------------------------------------
add_library(thd_enc STATIC src/enc/bitstream.cpp src/enc/encoder.cpp
  src/enc/matrix.cpp src/enc/predictor.cpp src/enc/residual.cpp src/enc/topology.cpp
  src/enc/pacer.cpp)
target_include_directories(thd_enc PUBLIC src/enc)
target_link_libraries(thd_enc PRIVATE thd_core thd_warnings)

add_library(thd_pcm STATIC src/pcm/pcm_writer.cpp src/pcm/pcm_reader.cpp)
target_include_directories(thd_pcm PUBLIC src/pcm)
target_link_libraries(thd_pcm PUBLIC thd_core PRIVATE thd_warnings)

# --- Public C API ---------------------------------------------------------------
# Static library (default for the CLI/examples) and a DLL for other applications.
add_library(thd STATIC src/capi/thd_capi.cpp)
target_include_directories(thd PUBLIC include)
target_link_libraries(thd PUBLIC thd_core PRIVATE thd_warnings)

option(THD_BUILD_SHARED "Build the C API as a shared library (libthd.dll)" ON)
if(THD_BUILD_SHARED)
  add_library(thd_shared SHARED src/capi/thd_capi.cpp)
  set_target_properties(thd_shared PROPERTIES OUTPUT_NAME thd)
  target_include_directories(thd_shared PUBLIC include)
  target_compile_definitions(thd_shared PUBLIC THD_SHARED PRIVATE THD_BUILDING)
  target_link_libraries(thd_shared PRIVATE thd_core thd_warnings)
  if(MINGW)
    target_link_options(thd_shared PRIVATE -static)
  endif()
endif()

# --- C17 example ------------------------------------------------------------------
add_executable(thd_decode_example examples/c/thd_decode_example.c)
target_link_libraries(thd_decode_example PRIVATE thd thd_warnings)
set_target_properties(thd_decode_example PROPERTIES LINKER_LANGUAGE CXX)
thd_executable_options(thd_decode_example)

# --- CLI ---------------------------------------------------------------------
add_library(thd_matroska STATIC src/container/matroska_demux.cpp)
target_include_directories(thd_matroska PUBLIC src/container)
target_link_libraries(thd_matroska PRIVATE thd_warnings)

add_executable(thd-cli tools/cli/main.cpp)
target_link_libraries(thd-cli PRIVATE thd_core thd_pcm thd_enc thd_matroska thd_warnings)
thd_executable_options(thd-cli)

include(GNUInstallDirs)
install(TARGETS thd-cli thd_decode_example thd thd_core thd_crc
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
if(TARGET thd_shared)
  install(TARGETS thd_shared
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(DIRECTORY include/thd DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES README.md RELEASE_NOTES.md NOTICE LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES docs/CLI.md docs/C_API.md docs/DECODING.md docs/ARCHITECTURE.md
  DESTINATION ${CMAKE_INSTALL_DOCDIR}/docs)

# --- Tests -------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
