add_executable(thd_tests
  test_main.cpp
  test_mka.cpp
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
  test_pcm_reader.cpp
  test_encoder.cpp
  test_encoder_compress.cpp
  test_encoder_profiles.cpp
  test_encoder_timing.cpp
  test_timeline.cpp)
target_link_libraries(thd_tests PRIVATE thd thd_pcm thd_enc thd_core thd_matroska thd_warnings)
target_compile_definitions(thd_tests PRIVATE THD_VECTOR_DIR="${THD_VECTOR_DIR}"
  THD_CLI_PATH="$<TARGET_FILE:thd-cli>")
add_dependencies(thd_tests thd-cli)
thd_executable_options(thd_tests)

set(diff_suites ffprobe_diff ffmpeg_diff ffmpeg_containers)
if(WIN32)
  target_link_libraries(thd_tests PRIVATE bcrypt)
  target_sources(thd_tests PRIVATE test_cli_pipes.cpp test_cli_encode.cpp test_profiles.cpp test_mka_diff.cpp)
  list(APPEND diff_suites cli_pipes cli_io cli_encode profiles mka_diff long_streams)
endif()
foreach(suite bits crc access_unit vectors ${diff_suites} mlp_syntax parser decoder capi pcm pcm_reader encoder encoder_compress encoder_profiles encoder_timing timeline mka)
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

if(WIN32 AND TARGET thd_shared)
  add_executable(test_capi_dll test_capi_dll.c)
  target_compile_options(test_capi_dll PRIVATE -std=c17 -pedantic-errors -Wall -Wextra -Werror)
  target_link_libraries(test_capi_dll PRIVATE thd_shared thd_warnings)
  thd_executable_options(test_capi_dll)
  add_test(NAME capi_dll COMMAND test_capi_dll "${THD_VECTOR_DIR}/atmos.thd")
  set_tests_properties(capi_dll PROPERTIES SKIP_RETURN_CODE 77
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:thd_shared>")
endif()

# The C17 example program, run on an independent vector (skipped if absent).
add_test(NAME c_example COMMAND thd_decode_example ${THD_VECTOR_DIR}/atmos.thd best8)
set_tests_properties(c_example PROPERTIES SKIP_RETURN_CODE 77
  PASS_REGULAR_EXPRESSION "8 channels at 48000 Hz, 24-bit samples: L R C LFE Ls Rs Lb Rb.*frames 128, samples 5120")
