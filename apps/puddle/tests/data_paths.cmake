# Nothing outside storage/ builds a path into the data folder (storage/storage.h): what is kept there, and how (one day
# encrypted), is decided in one place. This reads every source file outside storage/ and platform/ and fails on a line
# that joins the data folder to a name, or names one of its parts after a path separator.
#   cmake -DSRC=<repo>/src -P tests/data_paths.cmake
#
# It is a net, not a proof: a path built some other way gets past it. Review still matters.

set(dirs api base core events federation gui/app http objects service wire)
set(areas "state|identity|chats|ponds|media|files") # the data folder's parts (docs/storage.md, "Layout")
set(failures 0)
foreach(dir IN LISTS dirs)
  file(GLOB files "${SRC}/${dir}/*.c" "${SRC}/${dir}/*.h" "${SRC}/${dir}/*.cpp" "${SRC}/${dir}/*.hpp")
  foreach(file IN LISTS files)
    file(READ "${file}" text)
    # one list item per line: what a CMake list would split on, or group by, is put out of its way first
    string(REPLACE ";" "<semicolon>" text "${text}")
    string(REPLACE "[" "<open>" text "${text}")
    string(REPLACE "]" "<close>" text "${text}")
    string(REPLACE "\\" "<backslash>" text "${text}")
    string(REPLACE "\n" ";" lines "${text}")
    set(n 0)
    foreach(line IN LISTS lines)
      math(EXPR n "${n} + 1")
      string(REGEX REPLACE "^[ \t]*(//|/?\\*).*" "" code "${line}") # whole-line comments say where things are, which is fine
      set(bad "")
      if(code MATCHES "(data_dir|dataDir)" AND code MATCHES "(\"/|/ \"|\"%s/|QStringLiteral\\(\"/|/ utf8_path)")
        set(bad "joins the data folder to a name")
      elseif(code MATCHES "\"%s/(${areas})(/|\")")
        set(bad "names a part of the data folder")
      endif()
      if(bad)
        file(RELATIVE_PATH rel "${SRC}" "${file}")
        message(SEND_ERROR "${rel}:${n}: ${bad}; go through storage/storage.h instead\n  ${line}")
        math(EXPR failures "${failures} + 1")
      endif()
    endforeach()
  endforeach()
endforeach()
if(failures GREATER 0)
  message(FATAL_ERROR "${failures} line(s) reach into the data folder without going through storage/")
endif()
message(STATUS "nothing outside storage/ builds a path into the data folder")
