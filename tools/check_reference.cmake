# Fails when a generated reference in docs/ is not what celix prints now.
# Run by ctest. Line endings are not compared.
# Usage: cmake -DCELIX=<celix> -DOPTION=--settings -DREFERENCE=<docs/SETTINGS.md>
#              -P check_reference.cmake
#
# To bring a reference up to date: celix <option> > <the file>

foreach(var CELIX OPTION REFERENCE)
  if(NOT ${var})
    message(FATAL_ERROR "${var} is not set")
  endif()
endforeach()

execute_process(COMMAND ${CELIX} ${OPTION}
  OUTPUT_VARIABLE printed RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "${CELIX} ${OPTION} failed: ${status}")
endif()
file(READ ${REFERENCE} committed)
string(REPLACE "\r\n" "\n" printed "${printed}")
string(REPLACE "\r\n" "\n" committed "${committed}")
if(NOT printed STREQUAL committed)
  message(FATAL_ERROR "${REFERENCE} is stale: run celix ${OPTION} > ${REFERENCE}")
endif()
