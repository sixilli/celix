# Enforces the structural rules in AGENTS.md over src/. Run by ctest.
# Usage: cmake -DSRC_DIR=<repo>/src [-DFUZZ_DIR=<repo>/fuzz] -P check_rules.cmake
# FUZZ_DIR, when given, is checked as the package "fuzz".
#
#   1. No direct heap calls: our code allocates from arenas and pools.
#   2. Layering: a package includes only itself and packages below it.
#   3. System headers: outside platform/, only the allow-listed ones.
#   4. Every source file lives in a known package directory.
#   5. A header named *_internal.h is included only within its package.

if(NOT SRC_DIR)
  message(FATAL_ERROR "SRC_DIR is not set")
endif()

# Lowest layer first. A package may include from itself and anything earlier.
set(LAYERS base port mem prof core platform syntax lsp term editor plugin app fuzz)

set(BANNED_CALLS
    "malloc|calloc|realloc|free|strdup|strndup|_strdup|aligned_alloc|alloca|_alloca")

# <...> headers any package may include. platform/ is exempt from this list.
set(SYSTEM_HEADERS_ALLOWED
    stdarg.h stdbool.h stddef.h stdint.h stdio.h string.h limits.h)
# Extra <...> headers for specific packages.
set(SYSTEM_HEADERS_base sal.h stdlib.h intrin.h) # intrin.h: compiler intrinsics for atomics
# sanitizer/asan_interface.h: manual poisoning for arenas, pools and heaps.
set(SYSTEM_HEADERS_mem sanitizer/asan_interface.h)
set(SYSTEM_HEADERS_prof tracy/TracyC.h)
# utf8proc: Unicode tables. pcre2: regular expressions. Both pure, no I/O.
set(SYSTEM_HEADERS_core utf8proc.h pcre2.h)
# tree-sitter: syntax trees. Only syntax/ sees it; it reads text through a
# callback and touches no files.
set(SYSTEM_HEADERS_syntax tree_sitter/api.h)
# yyjson: JSON. Only lsp/ sees it; it works on memory it is given.
# tomlc17: lsp/settings.h turns a TOML table (read by editor/) into JSON.
# float.h: DBL_MAX, to refuse the numbers JSON has no value for.
set(SYSTEM_HEADERS_lsp yyjson.h tomlc17.h float.h)
set(SYSTEM_HEADERS_editor tomlc17.h) # pure when given text: only toml_parse is used
# Lua: the interpreter and its libraries. yyjson: cx.json (via lsp_json_alc).
# float.h: DBL_MAX, to reject NaN and infinities when encoding JSON.
set(SYSTEM_HEADERS_plugin lua.h lauxlib.h lualib.h yyjson.h float.h)

set(violations "")
file(GLOB_RECURSE files RELATIVE "${SRC_DIR}" "${SRC_DIR}/*.c" "${SRC_DIR}/*.h")
if(FUZZ_DIR)
  file(GLOB_RECURSE fuzz_files RELATIVE "${FUZZ_DIR}" "${FUZZ_DIR}/*.c" "${FUZZ_DIR}/*.h")
  foreach(rel IN LISTS fuzz_files)
    list(APPEND files "fuzz/${rel}")
  endforeach()
endif()

foreach(rel IN LISTS files)
  # --- rule 4: known package ---
  string(REGEX MATCH "^([^/]+)/" _ "${rel}")
  set(pkg "${CMAKE_MATCH_1}")
  list(FIND LAYERS "${pkg}" pkg_index)
  if(pkg_index EQUAL -1)
    string(APPEND violations "  ${rel}: not inside a package directory (${LAYERS})\n")
    continue()
  endif()

  if(FUZZ_DIR AND rel MATCHES "^fuzz/(.*)$")
    file(READ "${FUZZ_DIR}/${CMAKE_MATCH_1}" content)
  else()
    file(READ "${SRC_DIR}/${rel}" content)
  endif()
  # Drop line comments so prose may mention anything.
  string(REGEX REPLACE "//[^\n]*" "" content "${content}")

  # --- rule 1: heap calls ---
  string(REGEX MATCHALL "(^|[^A-Za-z0-9_])(${BANNED_CALLS})[ \t]*\\(" hits "${content}")
  foreach(hit IN LISTS hits)
    string(REGEX REPLACE "^[^A-Za-z_]+" "" hit "${hit}")
    string(APPEND violations "  ${rel}: heap call '${hit}...)' (use an Arena or a pool)\n")
  endforeach()

  # --- rule 2: layering ---
  string(REGEX MATCHALL "#[ \t]*include[ \t]*\"[^\"]+\"" includes "${content}")
  foreach(inc IN LISTS includes)
    string(REGEX REPLACE ".*\"([^\"]+)\"" "\\1" inc_path "${inc}")
    string(REGEX MATCH "^([^/]+)/" _ "${inc_path}")
    if(NOT CMAKE_MATCH_1)
      string(APPEND violations
             "  ${rel}: \"${inc_path}\" must be written as \"<package>/<file>.h\"\n")
      continue()
    endif()
    set(inc_pkg "${CMAKE_MATCH_1}")
    # --- rule 5: a header named *_internal.h is private to its package ---
    string(FIND "${inc_path}" "_internal.h" internal_at)
    if(NOT internal_at EQUAL -1 AND NOT inc_pkg STREQUAL pkg)
      string(APPEND violations "  ${rel}: \"${inc_path}\" is private to ${inc_pkg}/\n")
    endif()
    list(FIND LAYERS "${inc_pkg}" inc_index)
    if(inc_index EQUAL -1)
      string(APPEND violations "  ${rel}: includes unknown package \"${inc_path}\"\n")
    elseif(inc_index GREATER pkg_index)
      string(APPEND violations
             "  ${rel}: ${pkg}/ may not include \"${inc_path}\" (${inc_pkg}/ is a higher layer)\n")
    endif()
  endforeach()

  # --- rule 3: system headers ---
  if(NOT pkg STREQUAL "platform")
    string(REGEX MATCHALL "#[ \t]*include[ \t]*<[^>]+>" includes "${content}")
    set(allowed ${SYSTEM_HEADERS_ALLOWED} ${SYSTEM_HEADERS_${pkg}})
    foreach(inc IN LISTS includes)
      string(REGEX REPLACE ".*<([^>]+)>" "\\1" inc_path "${inc}")
      list(FIND allowed "${inc_path}" found)
      if(found EQUAL -1)
        string(APPEND violations
               "  ${rel}: <${inc_path}> is not allowed in ${pkg}/ (OS access belongs in platform/)\n")
      endif()
    endforeach()
  endif()
endforeach()

if(violations)
  message(FATAL_ERROR "structural rule violations (see AGENTS.md):\n${violations}")
endif()
list(LENGTH files count)
message(STATUS "structural rules hold across ${count} files")
