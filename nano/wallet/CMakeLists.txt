add_library(
  wallet
  fwd.hpp
  transaction.hpp
  transaction.cpp
  wallet_result.hpp
  wallet_result.cpp
  wallet_table.hpp
  wallet_table.cpp
  wallet_value.hpp
  wallet_value.cpp
  wallets_backend.hpp
  lmdb/wallets_backend_lmdb.hpp
  lmdb/wallets_backend_lmdb.cpp)

target_link_libraries(wallet nano_lib nano_store)
