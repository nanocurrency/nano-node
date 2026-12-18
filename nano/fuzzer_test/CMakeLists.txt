add_executable(fuzz_messages fuzz_messages.cpp)
target_compile_options(fuzz_messages PUBLIC -fsanitize=fuzzer)
target_link_libraries(fuzz_messages PRIVATE -fsanitize=fuzzer node)

add_executable(fuzz_vote fuzz_vote.cpp)
target_compile_options(fuzz_vote PUBLIC -fsanitize=fuzzer)
target_link_libraries(fuzz_vote PRIVATE -fsanitize=fuzzer secure)

add_executable(fuzz_seeds fuzz_seeds.cpp)
target_compile_options(fuzz_seeds PUBLIC -fsanitize=fuzzer)
target_link_libraries(fuzz_seeds PRIVATE -fsanitize=fuzzer test_common)

add_executable(fuzz_bignum fuzz_bignum.cpp)
target_compile_options(fuzz_bignum PUBLIC -fsanitize=fuzzer)
target_link_libraries(fuzz_bignum PRIVATE -fsanitize=fuzzer node gtest)

add_executable(fuzz_endpoint_parsing fuzz_endpoint_parsing.cpp)
target_compile_options(fuzz_endpoint_parsing PUBLIC -fsanitize=fuzzer)
target_link_libraries(fuzz_endpoint_parsing PRIVATE -fsanitize=fuzzer node
                                                    gtest)

add_custom_target(
  fuzzers
  COMMAND echo "BATCH BUILDING FUZZERS"
  WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  DEPENDS fuzz_messages fuzz_vote fuzz_seeds fuzz_bignum fuzz_endpoint_parsing)
