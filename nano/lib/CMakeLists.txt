if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
  set(PLATFORM_SOURCES
      plat/default/priority.cpp plat/posix/perms.cpp
      plat/darwin/thread_role.cpp plat/default/debugging.cpp
      plat/darwin/working.mm)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
  set(PLATFORM_SOURCES
      plat/windows/priority.cpp plat/windows/perms.cpp
      plat/windows/registry.cpp plat/windows/thread_role.cpp
      plat/default/debugging.cpp plat/windows/working.cpp)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
  set(PLATFORM_SOURCES
      plat/linux/priority.cpp plat/posix/perms.cpp plat/linux/thread_role.cpp
      plat/linux/debugging.cpp plat/posix/working.cpp)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "FreeBSD")
  set(PLATFORM_SOURCES
      plat/default/priority.cpp plat/posix/perms.cpp
      plat/freebsd/thread_role.cpp plat/default/debugging.cpp
      plat/posix/working.cpp)
else()
  error("Unknown platform: ${CMAKE_SYSTEM_NAME}")
endif()

add_library(
  nano_lib
  ${PLATFORM_SOURCES}
  asio.hpp
  asio.cpp
  assert.hpp
  assert.cpp
  background_pacer.hpp
  background_pacer.cpp
  blake2b.hpp
  block_sideband.hpp
  block_sideband.cpp
  block_type.hpp
  block_type.cpp
  block_uniquer.hpp
  blockbuilders.hpp
  blockbuilders.cpp
  blocks.hpp
  blocks.cpp
  bounded_dfs.hpp
  char_traits.hpp
  cli.hpp
  cli.cpp
  common.hpp
  common.cpp
  config.hpp
  config.cpp
  config_file.hpp
  config_file.cpp
  config_template.hpp
  config_template.cpp
  configbase.hpp
  version.hpp
  version.cpp
  constants.hpp
  constants.cpp
  container_info.hpp
  container_info.cpp
  duplicate_filter.hpp
  duplicate_filter.cpp
  duty_limiter.hpp
  duty_limiter.cpp
  enum_flags.hpp
  enum_flags_templ.hpp
  enum_util.hpp
  env.hpp
  env.cpp
  epoch.hpp
  epoch.cpp
  epochs.cpp
  epochs.hpp
  error.hpp
  error.cpp
  error_codes.hpp
  error_codes.cpp
  fan.hpp
  fan.cpp
  files.hpp
  files.cpp
  formatting.hpp
  formatting.cpp
  fwd.hpp
  hashing.hpp
  id_dispenser.hpp
  interval.hpp
  io_result.hpp
  ipc.hpp
  ipc.cpp
  ipc_client.hpp
  ipc_client.cpp
  json_error_response.hpp
  jsonconfig.hpp
  jsonconfig.cpp
  kdf.hpp
  kdf.cpp
  keypair.hpp
  keypair.cpp
  lmdbconfig.hpp
  lmdbconfig.cpp
  locks.hpp
  locks.cpp
  log_pacing.hpp
  log_pacing.cpp
  logging.hpp
  logging.cpp
  logging_enums.hpp
  logging_enums.cpp
  logging_utils.hpp
  memory.hpp
  memory.cpp
  networks.hpp
  networks.cpp
  node_capabilities.hpp
  node_capabilities.cpp
  numbers.hpp
  numbers.cpp
  numbers_templ.hpp
  object_stream.hpp
  object_stream.cpp
  object_stream_adapters.hpp
  observer_set.hpp
  optional_ptr.hpp
  processing_queue.hpp
  rate_limiting.hpp
  rate_limiting.cpp
  relaxed_atomic.hpp
  rocksdbconfig.hpp
  rocksdbconfig.cpp
  rpc_handler_interface.hpp
  rpcconfig.hpp
  rpcconfig.cpp
  runtime_files.hpp
  runtime_files.cpp
  signal_manager.hpp
  signal_manager.cpp
  signature_verification.hpp
  signature_verification.cpp
  signature_verifier.hpp
  signature_verifier.cpp
  stacktrace.hpp
  stacktrace.cpp
  stats.hpp
  stats.cpp
  stats_enums.hpp
  stats_enums.cpp
  stats_sinks.hpp
  stream.hpp
  stream.cpp
  thread_pool.hpp
  thread_pool.cpp
  thread_roles.hpp
  thread_roles.cpp
  thread_runner.hpp
  thread_runner.cpp
  threading.hpp
  threading.cpp
  timer.hpp
  timer.cpp
  tomlconfig.hpp
  tomlconfig.cpp
  uniquer.hpp
  utility.hpp
  utility.cpp
  walletconfig.hpp
  walletconfig.cpp
  work.hpp
  work.cpp
  work_peer_client.hpp
  work_peer_client.cpp
  work_request.hpp
  work_request.cpp
  work_version.hpp
  xorshift.hpp)

if(APPLE)
  set_source_files_properties(plat/darwin/working.mm
                              PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endif()

include_directories(${CMAKE_SOURCE_DIR}/submodules)
include_directories(
  ${CMAKE_SOURCE_DIR}/submodules/nano-pow-server/deps/cpptoml/include)

target_link_libraries(
  nano_lib
  ipc_flatbuffers_lib
  argon2
  crypto_lib
  blake2
  ${CRYPTOPP_LIBRARY}
  ${CMAKE_DL_LIBS}
  fmt::fmt
  spdlog::spdlog
  Boost::iostreams
  Boost::asio
  Boost::beast
  Boost::circular_buffer
  Boost::dll
  Boost::multiprecision
  Boost::program_options
  Boost::property_tree
  Boost::smart_ptr
  Boost::stacktrace)

target_compile_definitions(nano_lib PUBLIC -DACTIVE_NETWORK=${ACTIVE_NETWORK})

# Keep the version macros on the single translation unit that consumes them.
# Applying them target-wide puts the commit hash on every compile command line,
# which changes with every commit and defeats compiler caching (sccache/ccache).
set_source_files_properties(
  version.cpp
  PROPERTIES
    COMPILE_DEFINITIONS
    "MAJOR_VERSION_STRING=${CPACK_PACKAGE_VERSION_MAJOR};MINOR_VERSION_STRING=${CPACK_PACKAGE_VERSION_MINOR};PATCH_VERSION_STRING=${CPACK_PACKAGE_VERSION_PATCH};PRE_RELEASE_VERSION_STRING=${CPACK_PACKAGE_VERSION_PRE_RELEASE};TAG_VERSION_STRING=${TAG_VERSION_STRING};GIT_COMMIT_HASH=${GIT_COMMIT_HASH}"
)
