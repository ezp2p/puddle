# Third-party code that more than one program uses, fetched once at one version.
include(FetchContent)

if("pond" IN_LIST _apps OR "levee" IN_LIST _apps)
  set(BUILD_CTL OFF CACHE BOOL "" FORCE)
  set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(BUILD_BROTLI OFF CACHE BOOL "" FORCE)
  set(BUILD_YAML_CONFIG OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(CMAKE_DISABLE_FIND_PACKAGE_pg TRUE)
  set(CMAKE_DISABLE_FIND_PACKAGE_SQLite3 TRUE)
  # only the Pond has a database
  if("pond" IN_LIST _apps)
    set(BUILD_ORM ON CACHE BOOL "" FORCE)
    set(BUILD_REDIS ON CACHE BOOL "" FORCE)
  else()
    set(BUILD_ORM OFF CACHE BOOL "" FORCE)
    set(BUILD_REDIS OFF CACHE BOOL "" FORCE)
    set(CMAKE_DISABLE_FIND_PACKAGE_MySQL TRUE)
  endif()
  set(DROGON_PATCH ${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/drogon-close-after-no-content.patch)
  FetchContent_Declare(drogon
    GIT_REPOSITORY https://github.com/drogonframework/drogon.git
    GIT_TAG v1.9.14
    GIT_SHALLOW TRUE
    GIT_SUBMODULES trantor
    GIT_CONFIG core.autocrlf=false # or Windows checks the sources out with CRLF, and the patch doesn't apply
    PATCH_COMMAND sh -c "git apply --reverse --check ${DROGON_PATCH} 2>/dev/null || git apply ${DROGON_PATCH}")
  FetchContent_MakeAvailable(drogon)
  target_compile_options(trantor PRIVATE -Wno-error=deprecated-declarations)

  find_package(yaml-cpp REQUIRED)
  if(NOT TARGET yaml-cpp::yaml-cpp AND TARGET yaml-cpp)
    add_library(yaml-cpp::yaml-cpp ALIAS yaml-cpp)
  endif()
  set_target_properties(yaml-cpp::yaml-cpp PROPERTIES IMPORTED_GLOBAL TRUE)
  find_path(MARIADB_INCLUDE mysql.h PATH_SUFFIXES mariadb mysql)
endif()

if(EZP2P_VOICE)
  find_package(LibDataChannel QUIET)
  if(LibDataChannel_FOUND)
    set_target_properties(LibDataChannel::LibDataChannel PROPERTIES IMPORTED_GLOBAL TRUE)
    set(EZP2P_DATACHANNEL LibDataChannel::LibDataChannel)
  else()
    set(NO_WEBSOCKET ON CACHE BOOL "" FORCE)
    set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
    set(NO_TESTS ON CACHE BOOL "" FORCE)
    set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
    if(WIN32) # libSRTP's own -Werror trips on MinGW's printf format checks
      set(ENABLE_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(libdatachannel
      GIT_REPOSITORY https://github.com/paullouisageneau/libdatachannel.git
      GIT_TAG v0.24.5
      GIT_SHALLOW TRUE
      GIT_SUBMODULES deps/libjuice deps/libsrtp deps/usrsctp deps/plog deps/json)
    FetchContent_MakeAvailable(libdatachannel)
    if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
      target_compile_options(datachannel-static PRIVATE -include algorithm) # 0.24.5 forgets it
    endif()
    set(EZP2P_DATACHANNEL LibDataChannel::LibDataChannelStatic)
  endif()
endif()
