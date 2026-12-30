cmake_minimum_required(VERSION 3.21)
project(levee VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# GCC 12 and older build some coroutines wrong when optimising (Pond's docs/design.md, "Coroutines"); Levee uses callbacks,
# not coroutines, but keeps to the same compilers as Pond to be safe.

if(APPLE AND EXISTS /opt/homebrew)
  if(NOT OPENSSL_ROOT_DIR AND EXISTS /opt/homebrew/opt/openssl)
    set(OPENSSL_ROOT_DIR /opt/homebrew/opt/openssl)
  endif()
  list(APPEND CMAKE_PREFIX_PATH /opt/homebrew)
endif()

# Drogon and yaml-cpp come from cmake/deps.cmake, once for every program.
find_package(OpenSSL 3 REQUIRED)


add_library(levee_lib STATIC
  src/config.cpp
  src/levee.cpp
  src/qr.cpp
  src/store.cpp
  src/tls.cpp
  src/turn.cpp
  src/util.cpp)
target_include_directories(levee_lib PUBLIC src)
target_link_libraries(levee_lib PUBLIC drogon yaml-cpp::yaml-cpp puddle_proto OpenSSL::Crypto)
target_compile_options(levee_lib PRIVATE -Wall -Wextra)

# join and invite links are printed as QR codes too, where libqrencode is found
find_library(QRENCODE_LIBRARY qrencode)
find_path(QRENCODE_INCLUDE qrencode.h)
if(QRENCODE_LIBRARY AND QRENCODE_INCLUDE)
  target_compile_definitions(levee_lib PRIVATE HAVE_QRENCODE)
  target_include_directories(levee_lib PRIVATE ${QRENCODE_INCLUDE})
  target_link_libraries(levee_lib PRIVATE ${QRENCODE_LIBRARY})
endif()

add_executable(leveed src/leveed.cpp)
target_link_libraries(leveed PRIVATE levee_lib)
add_executable(leveectl src/leveectl.cpp)
target_link_libraries(leveectl PRIVATE levee_lib)
install(TARGETS leveed leveectl RUNTIME DESTINATION bin)

if(EZP2P_BUILD_TESTS)
enable_testing()
# e2e needs a built Puddle (puddled) to put behind the Levee: a separate program, found at PUDDLED; skipped without one
set(PUDDLED "$<TARGET_FILE:puddled>" CACHE FILEPATH "a built puddled, for the end-to-end test")
foreach(t config store turn levee e2e)
  add_executable(levee_${t}_test tests/${t}_test.cpp)
  target_link_libraries(levee_${t}_test PRIVATE levee_lib OpenSSL::SSL)
  target_compile_options(levee_${t}_test PRIVATE -Wall -Wextra)
  target_compile_definitions(levee_${t}_test PRIVATE LEVEE_BIN_DIR="${CMAKE_CURRENT_BINARY_DIR}" PUDDLED="${PUDDLED}")
  add_test(NAME ${t} COMMAND levee_${t}_test)
  set_tests_properties(${t} PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
endforeach()
add_dependencies(levee_levee_test leveed leveectl)
add_dependencies(levee_e2e_test leveed leveectl)

# the end-to-end test talks to the puddled built from this same commit
add_dependencies(levee_e2e_test puddled)
endif()
