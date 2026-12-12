# Fails when an executable loads a DLL at start that is not in the list:
# every DLL loaded before main costs startup time (see "Performance" in
# AGENTS.md), so a new one is delay-loaded in CMakeLists.txt, or added here
# on purpose. Run by ctest for MSVC release builds. Names are compared
# without regard to case.
# Usage: cmake -DDUMPBIN=<dumpbin.exe> -DEXE=<celix.exe> -DALLOWED=A.dll,B.dll
#              -P check_dlls.cmake
cmake_minimum_required(VERSION 3.21)

foreach(var DUMPBIN EXE ALLOWED)
  if(NOT ${var})
    message(FATAL_ERROR "${var} is not set")
  endif()
endforeach()

execute_process(COMMAND ${DUMPBIN} /nologo /dependents ${EXE}
  OUTPUT_VARIABLE printed RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "${DUMPBIN} /dependents ${EXE} failed: ${status}")
endif()

# The load-time list comes first; delay-loaded ones follow under a heading
# of their own, then the summary.
string(FIND "${printed}" "Image has the following dependencies:" start)
if(start EQUAL -1)
  message(FATAL_ERROR "no list of dependencies in what dumpbin printed:\n${printed}")
endif()
string(SUBSTRING "${printed}" ${start} -1 printed)
string(REGEX REPLACE "\n[ \t]*(Image has the following delay load|Summary).*" "" printed
  "${printed}")
string(REGEX MATCHALL "[A-Za-z0-9_.-]+\\.[dD][lL][lL]" loaded "${printed}")

string(TOUPPER "${ALLOWED}" allowed)
string(REPLACE "," ";" allowed "${allowed}")
set(unexpected "")
foreach(dll IN LISTS loaded)
  string(TOUPPER "${dll}" upper)
  if(NOT upper IN_LIST allowed)
    list(APPEND unexpected ${dll})
  endif()
endforeach()
if(unexpected)
  message(FATAL_ERROR "${EXE} now loads at start: ${unexpected}. Delay-load it in "
    "CMakeLists.txt (/DELAYLOAD), or add it to the list there if it must load first.")
endif()
