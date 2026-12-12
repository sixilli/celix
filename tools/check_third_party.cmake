# Checks that third_party/README.md, the inventory of vendored code, and the
# directories of third_party/ agree. Run by ctest.
# Usage: cmake -DTHIRD_PARTY_DIR=<repo>/third_party -P check_third_party.cmake
#
# Every directory under third_party/ must be named in the README by a path to
# its licence file written in backquotes (`utf8proc/LICENSE.md`,
# `grammars/c/LICENSE`); and every such path the README writes must exist.
# A grammar's directory is grammars/<name>, not grammars.

cmake_policy(SET CMP0054 NEW)

if(NOT THIRD_PARTY_DIR)
  message(FATAL_ERROR "THIRD_PARTY_DIR is not set")
endif()

file(READ "${THIRD_PARTY_DIR}/README.md" readme)
string(REGEX MATCHALL "`[A-Za-z0-9_./-]+/(LICENSE|LICENCE|COPYING)[A-Za-z0-9_.-]*`" refs "${readme}")
list(REMOVE_DUPLICATES refs)

set(violations "")
set(listed "")
foreach(ref IN LISTS refs)
  string(REGEX REPLACE "`" "" ref "${ref}")
  if(NOT EXISTS "${THIRD_PARTY_DIR}/${ref}")
    string(APPEND violations "  README.md lists ${ref}, which is not there\n")
    continue()
  endif()
  string(REGEX REPLACE "^((grammars/)?[^/]+)/.*$" "\\1" vendored "${ref}")
  list(APPEND listed "${vendored}")
endforeach()

file(GLOB entries LIST_DIRECTORIES true RELATIVE "${THIRD_PARTY_DIR}" "${THIRD_PARTY_DIR}/*")
foreach(entry IN LISTS entries)
  if(NOT IS_DIRECTORY "${THIRD_PARTY_DIR}/${entry}")
    continue()
  endif()
  if(entry STREQUAL "grammars")
    file(GLOB grammars LIST_DIRECTORIES true RELATIVE "${THIRD_PARTY_DIR}"
         "${THIRD_PARTY_DIR}/grammars/*")
    foreach(grammar IN LISTS grammars)
      list(FIND listed "${grammar}" at)
      if(at EQUAL -1)
        string(APPEND violations "  ${grammar}/ is not in README.md (no licence file path)\n")
      endif()
    endforeach()
    continue()
  endif()
  list(FIND listed "${entry}" at)
  if(at EQUAL -1)
    string(APPEND violations "  ${entry}/ is not in README.md (no licence file path)\n")
  endif()
endforeach()

if(violations)
  message(FATAL_ERROR "third_party/README.md and third_party/ disagree:\n${violations}")
endif()
list(REMOVE_DUPLICATES listed)
list(LENGTH listed count)
message(STATUS "third_party inventory lists ${count} vendored directories")
