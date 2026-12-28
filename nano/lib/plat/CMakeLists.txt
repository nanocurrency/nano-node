# The sources nano_lib needs on each platform
if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
  target_sources(
    nano_lib
    PRIVATE darwin/thread_role.cpp darwin/working.mm default/debugging.cpp
            default/platform_setup.cpp default/priority.cpp posix/perms.cpp)
  # Objective-C++ cannot use the precompiled C++ header
  set_source_files_properties(darwin/working.mm TARGET_DIRECTORY nano_lib
                              PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
  target_sources(
    nano_lib
    PRIVATE default/debugging.cpp
            windows/perms.cpp
            windows/platform_setup.cpp
            windows/priority.cpp
            windows/registry.cpp
            windows/thread_role.cpp
            windows/working.cpp)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
  target_sources(
    nano_lib
    PRIVATE default/platform_setup.cpp linux/debugging.cpp linux/priority.cpp
            linux/thread_role.cpp posix/perms.cpp posix/working.cpp)
elseif(${CMAKE_SYSTEM_NAME} MATCHES "FreeBSD")
  target_sources(
    nano_lib
    PRIVATE default/debugging.cpp default/platform_setup.cpp
            default/priority.cpp freebsd/thread_role.cpp posix/perms.cpp
            posix/working.cpp)
else()
  message(FATAL_ERROR "Unknown platform: ${CMAKE_SYSTEM_NAME}")
endif()
