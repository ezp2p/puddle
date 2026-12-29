cmake_minimum_required(VERSION 3.21)
project(lagoon VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# HTTPS is Puddle's, and the Pool library, storage and libpuddle-proto are the protocol repository's. Both come from the submodule
# third_party/puddle (which carries
# third_party/protocol itself): `git submodule update --init --recursive` after cloning.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/puddle/third_party/protocol/lib/CMakeLists.txt)
  message(FATAL_ERROR "third_party/puddle is missing: run git submodule update --init --recursive")
endif()
set(PUDDLE_BUILD_GUI OFF CACHE BOOL "" FORCE)
set(PUDDLE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
option(LAGOON_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})

# Voice rooms need libdatachannel: the system's when it has one, otherwise built from source at a fixed release. Without it a
# Lagoon still seeds.
option(LAGOON_VOICE "Voice rooms, with libdatachannel" ON)
if(LAGOON_VOICE)
  find_package(LibDataChannel QUIET)
  if(LibDataChannel_FOUND)
    set(PUDDLE_SFU_DATACHANNEL LibDataChannel::LibDataChannel)
  else()
    include(FetchContent)
    set(NO_WEBSOCKET ON CACHE BOOL "" FORCE)
    set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
    set(NO_TESTS ON CACHE BOOL "" FORCE)
    set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(libdatachannel
      GIT_REPOSITORY https://github.com/paullouisageneau/libdatachannel.git
      GIT_TAG v0.24.5
      GIT_SHALLOW TRUE
      GIT_SUBMODULES deps/libjuice deps/libsrtp deps/usrsctp deps/plog deps/json)
    FetchContent_MakeAvailable(libdatachannel)
    set(PUDDLE_SFU_DATACHANNEL LibDataChannel::LibDataChannelStatic)
  endif()
  add_subdirectory(third_party/puddle/third_party/protocol/voice EXCLUDE_FROM_ALL)
endif()

# The tests talk on a voice server with real Puddles, so theirs are built with calls; lagoond itself uses none of it.
if(LAGOON_VOICE AND LAGOON_BUILD_TESTS)
  set(PUDDLE_CALLS ON CACHE BOOL "" FORCE)
  set(PUDDLE_DATACHANNEL ${PUDDLE_SFU_DATACHANNEL} CACHE STRING "" FORCE)
else()
  set(PUDDLE_CALLS OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(third_party/puddle EXCLUDE_FROM_ALL)

add_compile_options(-Wall -Wextra)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_GNU_SOURCE)
endif()

add_library(lagoon_lib STATIC
  src/config.cpp
  src/node.cpp
  src/server.cpp
  src/voice.cpp)
target_include_directories(lagoon_lib PUBLIC src)
target_link_libraries(lagoon_lib PUBLIC puddle_pool puddle_http)
if(LAGOON_VOICE)
  target_link_libraries(lagoon_lib PUBLIC puddle_sfu)
  target_compile_definitions(lagoon_lib PRIVATE LAGOON_HAVE_VOICE=1)
endif()
target_compile_definitions(lagoon_lib PRIVATE LAGOON_VERSION="${PROJECT_VERSION}")

add_executable(lagoond src/lagoond.cpp)
target_link_libraries(lagoond PRIVATE lagoon_lib)
install(TARGETS lagoond RUNTIME DESTINATION bin)

if(LAGOON_BUILD_TESTS)
  enable_testing()
  # against real Puddles (Puddle's service layer), over HTTPS on this computer
  add_executable(lagoon_test tests/lagoon_test.cpp)
  target_link_libraries(lagoon_test PRIVATE lagoon_lib puddle_service)
  target_compile_definitions(lagoon_test PRIVATE LAGOON_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  add_test(NAME lagoon COMMAND lagoon_test)
  set_tests_properties(lagoon PROPERTIES ENVIRONMENT "PUDDLE_NO_KEYCHAIN=1" TIMEOUT 300)
endif()
