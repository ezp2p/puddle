cmake_minimum_required(VERSION 3.21)
project(lagoon VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The Pool code, storage, HTTPS and libpuddle-proto are Puddle's, built from the submodule third_party/puddle (which carries
# third_party/protocol itself): `git submodule update --init --recursive` after cloning.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/puddle/third_party/protocol/lib/CMakeLists.txt)
  message(FATAL_ERROR "third_party/puddle is missing: run git submodule update --init --recursive")
endif()
set(PUDDLE_BUILD_GUI OFF CACHE BOOL "" FORCE)
set(PUDDLE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PUDDLE_CALLS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/puddle EXCLUDE_FROM_ALL)

add_compile_options(-Wall -Wextra)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_GNU_SOURCE)
endif()

add_library(lagoon_lib STATIC
  src/config.cpp
  src/node.cpp
  src/server.cpp)
target_include_directories(lagoon_lib PUBLIC src)
target_link_libraries(lagoon_lib PUBLIC puddle_pool puddle_http)
target_compile_definitions(lagoon_lib PRIVATE LAGOON_VERSION="${PROJECT_VERSION}")

add_executable(lagoond src/lagoond.cpp)
target_link_libraries(lagoond PRIVATE lagoon_lib)
install(TARGETS lagoond RUNTIME DESTINATION bin)

option(LAGOON_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
if(LAGOON_BUILD_TESTS)
  enable_testing()
  # against real Puddles (Puddle's service layer), over HTTPS on this computer
  add_executable(lagoon_test tests/lagoon_test.cpp)
  target_link_libraries(lagoon_test PRIVATE lagoon_lib puddle_service)
  target_compile_definitions(lagoon_test PRIVATE LAGOON_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  add_test(NAME lagoon COMMAND lagoon_test)
  set_tests_properties(lagoon PROPERTIES ENVIRONMENT "PUDDLE_NO_KEYCHAIN=1" TIMEOUT 300)
endif()
