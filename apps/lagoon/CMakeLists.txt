cmake_minimum_required(VERSION 3.21)
project(lagoon VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# HTTPS is apps/puddle's; the Pool library, storage and libpuddle-proto are in libs/.
option(LAGOON_BUILD_TESTS "Build the tests" ${EZP2P_BUILD_TESTS})

# Voice rooms need libdatachannel (cmake/deps.cmake). Without it a Lagoon still seeds.
set(LAGOON_VOICE ${EZP2P_VOICE})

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
