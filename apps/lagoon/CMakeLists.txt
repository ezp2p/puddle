cmake_minimum_required(VERSION 3.21)
project(lagoon VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The Pool library, storage, HTTPS and libpuddle-proto are the protocol repository's, built from the submodule
# third_party/protocol: `git submodule update --init` after cloning.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/protocol/common/CMakeLists.txt)
  message(FATAL_ERROR "third_party/protocol is missing: run git submodule update --init")
endif()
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
  add_subdirectory(third_party/protocol/voice EXCLUDE_FROM_ALL)
endif()

add_subdirectory(third_party/protocol/common EXCLUDE_FROM_ALL)

# The tests talk to real Puddles, so they fetch Puddle at the commit below and build it on this checkout's protocol code.
# lagoond itself has nothing of Puddle's. -DFETCHCONTENT_SOURCE_DIR_PUDDLE=<checkout> uses one you have instead.
if(LAGOON_BUILD_TESTS)
  set(PUDDLE_BUILD_GUI OFF CACHE BOOL "" FORCE)
  set(PUDDLE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  if(LAGOON_VOICE)
    set(PUDDLE_CALLS ON CACHE BOOL "" FORCE)
    set(PUDDLE_DATACHANNEL ${PUDDLE_SFU_DATACHANNEL} CACHE STRING "" FORCE)
  else()
    set(PUDDLE_CALLS OFF CACHE BOOL "" FORCE)
  endif()
  include(FetchContent)
  FetchContent_Declare(puddle
    GIT_REPOSITORY https://github.com/ezp2p/puddle.git
    GIT_TAG 5f6be50c00e6ea8d0a66211d4e109c871bc8ef38
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(puddle)
endif()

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
target_link_libraries(lagoon_lib PUBLIC puddle_pool puddle_https puddle_yaml)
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
