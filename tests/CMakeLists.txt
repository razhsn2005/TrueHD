add_executable(thd_tests
  test_main.cpp
  test_bits.cpp
  test_crc.cpp
  test_access_unit.cpp
  test_vectors.cpp
  test_ffmpeg_diff.cpp
  test_mlp_syntax.cpp
  test_parser.cpp
  test_decoder.cpp)
target_link_libraries(thd_tests PRIVATE thd_core thd_warnings)
target_compile_definitions(thd_tests PRIVATE THD_VECTOR_DIR="${THD_VECTOR_DIR}")
thd_executable_options(thd_tests)

foreach(suite bits crc access_unit vectors ffmpeg_diff mlp_syntax parser decoder)
  add_test(NAME ${suite} COMMAND thd_tests ${suite})
  set_tests_properties(${suite} PROPERTIES SKIP_RETURN_CODE 77)
endforeach()
