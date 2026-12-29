# puddle_sfu: the voice forwarder (include/puddle_sfu.hpp), shared by Pond and Lagoon. It is apart from libpuddle-proto
# (../lib), which needs only OpenSSL: this one needs libdatachannel, and only programs that carry voice add it.
#
#     set(PUDDLE_SFU_DATACHANNEL LibDataChannel::LibDataChannel)   # or the static target of a fetched one
#     add_subdirectory(third_party/protocol/voice EXCLUDE_FROM_ALL)
#
# Unset, the system's libdatachannel is looked for.
cmake_minimum_required(VERSION 3.21)

if(NOT PUDDLE_SFU_DATACHANNEL)
  find_package(LibDataChannel REQUIRED)
  set(PUDDLE_SFU_DATACHANNEL LibDataChannel::LibDataChannel)
endif()
find_package(OpenSSL 3 REQUIRED)
find_package(Threads REQUIRED)

add_library(puddle_sfu STATIC ${CMAKE_CURRENT_SOURCE_DIR}/src/sfu.cpp)
target_include_directories(puddle_sfu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(puddle_sfu PUBLIC cxx_std_20)
target_link_libraries(puddle_sfu PUBLIC ${PUDDLE_SFU_DATACHANNEL} OpenSSL::Crypto Threads::Threads)
