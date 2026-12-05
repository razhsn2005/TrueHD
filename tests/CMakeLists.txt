add_executable(thd_tests
  test_main.cpp
  test_bits.cpp
  test_crc.cpp
  test_access_unit.cpp
  test_vectors.cpp
  test_ffmpeg_diff.cpp
  test_mlp_syntax.cpp
  test_parser.cpp
  test_decoder.cpp
  test_capi.cpp
  test_pcm.cpp
  test_timeline.cpp)
target_link_libraries(thd_tests PRIVATE thd thd_pcm thd_core thd_warnings)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/tmp)
target_compile_definitions(thd_tests PRIVATE THD_VECTOR_DIR="${THD_VECTOR_DIR}"
  THD_CLI_PATH="$<TARGET_FILE:thd-cli>" THD_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/tmp")
add_dependencies(thd_tests thd-cli)
thd_executable_options(thd_tests)

foreach(suite bits crc access_unit vectors ffmpeg_diff mlp_syntax parser decoder capi pcm timeline)
  add_test(NAME ${suite} COMMAND thd_tests ${suite})
  set_tests_properties(${suite} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()

# Public header compiled as strict C17 (no vectors needed).
add_executable(capi_header_c17 capi_header_c17.c)
target_compile_options(capi_header_c17 PRIVATE -std=c17 -pedantic-errors -Wall -Wextra -Werror)
target_link_libraries(capi_header_c17 PRIVATE thd)
set_target_properties(capi_header_c17 PROPERTIES LINKER_LANGUAGE CXX)
thd_executable_options(capi_header_c17)
add_test(NAME capi_c17 COMMAND capi_header_c17)

# The C17 example program, run on an independent vector (skipped if absent).
add_test(NAME c_example COMMAND thd_decode_example ${THD_VECTOR_DIR}/atmos.thd best8)
set_tests_properties(c_example PROPERTIES SKIP_RETURN_CODE 77
  PASS_REGULAR_EXPRESSION "8 channels at 48000 Hz, 24-bit samples: L R C LFE Ls Rs Lb Rb.*frames 128, samples 5120")
