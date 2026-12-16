add_library(nano_random_pool random_pool.hpp random_pool.cpp)

target_link_libraries(nano_random_pool ${CRYPTOPP_LIBRARY})

add_library(nano_ed25519 interface.cpp)

target_link_libraries(nano_ed25519 blake2 nano_random_pool)

target_link_libraries(ed25519 nano_ed25519)

add_library(crypto_lib secure_memory.hpp secure_memory.cpp)

target_link_libraries(crypto_lib blake2 ed25519 nano_random_pool
                      ${CRYPTOPP_LIBRARY})
