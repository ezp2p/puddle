# Every ezp2p program, from one tree. Build all of them, or name the ones you want:
#   cmake -B build                          everything
#   cmake -B build -DEZP2P_APPS=levee       Levee and what it needs, nothing else
cmake_minimum_required(VERSION 3.21)
project(ezp2p LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(EZP2P_APPS "puddle;pond;levee;lagoon" CACHE STRING "Programs to build")
option(EZP2P_BUILD_TESTS "Build the tests" ON)
option(EZP2P_VOICE "Calls and voice, with libdatachannel" ON)
set(EZP2P_LIBS ${CMAKE_CURRENT_SOURCE_DIR}/libs)

# Lagoon is built on Puddle's layers, and Pond's and Levee's end-to-end tests run a puddled.
set(_apps ${EZP2P_APPS})
if("lagoon" IN_LIST _apps OR EZP2P_BUILD_TESTS)
  list(APPEND _apps puddle)
  list(REMOVE_DUPLICATES _apps)
endif()

include(cmake/deps.cmake)
if(EZP2P_BUILD_TESTS)
  enable_testing()
endif()

# The shared libraries, each added once. There are no submodules and no pinned commits:
# every program builds against the libs/ beside it.
add_subdirectory(libs/proto)
add_subdirectory(libs/common)
if(EZP2P_VOICE)
  set(PUDDLE_SFU_DATACHANNEL ${EZP2P_DATACHANNEL})
  add_subdirectory(libs/voice)
  set(PUDDLE_DATACHANNEL ${EZP2P_DATACHANNEL})
endif()
set(PUDDLE_CALLS ${EZP2P_VOICE})
set(PUDDLE_BUILD_TESTS OFF)
if(EZP2P_BUILD_TESTS AND "puddle" IN_LIST EZP2P_APPS)
  set(PUDDLE_BUILD_TESTS ON)
endif()

# puddle goes first: the others use its targets
foreach(app puddle pond levee lagoon)
  if(app IN_LIST _apps)
    add_subdirectory(apps/${app})
  endif()
endforeach()
