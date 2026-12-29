# What a program that holds Pools is built from, shared by Puddle and Lagoon: the Pool library (pool/) and the parts under it
# (platform/, base/, storage/). It holds nothing of a member's identity; a program brings its own signer (pool/peer.hpp).
# Apart from libpuddle-proto (../lib), which is only the protocol's bytes. Needs OpenSSL and threads.
#
#     add_subdirectory(third_party/protocol/common EXCLUDE_FROM_ALL)
#
# gives puddle_platform, puddle_base, puddle_storage and puddle_pool (and puddle_proto, if it wasn't there already). A program
# with more of a platform or a store of its own adds those files to the same targets. Includes name the folder:
# "pool/peer.hpp".
cmake_minimum_required(VERSION 3.21)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(puddle_common LANGUAGES C CXX)
  set(PUDDLE_COMMON_ALONE ON)
endif()

find_package(OpenSSL 3 REQUIRED)
find_package(Threads REQUIRED)
if(NOT TARGET puddle_proto)
  add_subdirectory(../lib ${CMAKE_CURRENT_BINARY_DIR}/proto EXCLUDE_FROM_ALL)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_GNU_SOURCE) # glibc hides nftw() and memmem() unless asked
endif()
if(NOT MSVC)
  add_compile_options(-Wall -Wextra -Wno-format-truncation) # paths are built in PUDDLE_PATH_MAX buffers, lengths capped
endif()

add_library(puddle_platform STATIC platform/clock.cpp platform/fsutil.cpp)
if(WIN32)
  target_sources(puddle_platform PRIVATE platform/fs_windows.cpp platform/process_windows.cpp)
else()
  target_sources(puddle_platform PRIVATE platform/fs_posix.cpp platform/process_posix.cpp)
endif()
target_include_directories(puddle_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(puddle_base STATIC base/json.cpp base/log.cpp base/text.cpp)
target_link_libraries(puddle_base PUBLIC puddle_platform puddle_proto OpenSSL::Crypto Threads::Threads)

add_library(puddle_storage STATIC storage/storage.cpp storage/store.cpp)
target_link_libraries(puddle_storage PUBLIC puddle_base)

add_library(puddle_pool STATIC pool/crypt.cpp pool/event.cpp pool/files.cpp pool/joining.cpp pool/peer.cpp pool/replica.cpp)
target_link_libraries(puddle_pool PUBLIC puddle_storage)

foreach(t puddle_platform puddle_base puddle_storage puddle_pool)
  target_compile_features(${t} PUBLIC cxx_std_20)
endforeach()

# its own tests only when built on its own, as ../lib does
if(PUDDLE_COMMON_ALONE)
  enable_testing()
  foreach(t storage store json)
    add_executable(${t}_test tests/${t}_test.c)
    target_link_libraries(${t}_test PRIVATE puddle_storage)
    add_test(NAME ${t} COMMAND ${t}_test)
    set_tests_properties(${t} PROPERTIES ENVIRONMENT "MallocScribble=1;MALLOC_PERTURB_=165")
  endforeach()
  add_executable(pool_test tests/pool_test.cpp)
  target_link_libraries(pool_test PRIVATE puddle_pool)
  target_compile_definitions(pool_test PRIVATE PUDDLE_POOL_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  add_test(NAME pool COMMAND pool_test)
endif()
