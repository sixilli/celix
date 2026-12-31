# Fetches, builds and verifies all built-in tree-sitter grammars for a release
# archive, staging the compiled libraries (other than C, which CMake builds)
# and each upstream repository's licence files under OUT_DIR so CMake install
# and CPack bundle them.
#
# Usage:
#   cmake -DCELIX_EXE=<path> -DSOURCE_DIR=<repo> -DOUT_DIR=<staging> -P tools/package_grammars.cmake

if(NOT CELIX_EXE OR NOT SOURCE_DIR OR NOT OUT_DIR)
  message(FATAL_ERROR "CELIX_EXE, SOURCE_DIR and OUT_DIR must all be set")
endif()

set(work_dir "${OUT_DIR}/work")
set(home_dir "${OUT_DIR}/home")
set(grammars_out "${OUT_DIR}/grammars")
set(licenses_out "${OUT_DIR}/licenses")

file(REMOVE_RECURSE "${grammars_out}" "${licenses_out}")
file(MAKE_DIRECTORY "${work_dir}" "${home_dir}" "${grammars_out}" "${licenses_out}")
file(COPY_FILE "${SOURCE_DIR}/runtime/languages.toml" "${work_dir}/languages.toml")

set(ENV{CELIX_RUNTIME} "${work_dir}")
set(ENV{HOME} "${home_dir}")
set(ENV{USERPROFILE} "${home_dir}")
set(ENV{APPDATA} "${home_dir}")
set(ENV{LOCALAPPDATA} "${home_dir}")
set(ENV{XDG_CONFIG_HOME} "${home_dir}")
set(ENV{XDG_DATA_HOME} "${home_dir}")
set(ENV{XDG_STATE_HOME} "${home_dir}")
set(ENV{XDG_CACHE_HOME} "${home_dir}")

message(STATUS "Installing built-in grammars into ${work_dir}")
execute_process(
  COMMAND "${CELIX_EXE}" --grammar install --config "${SOURCE_DIR}/tests/data/empty.toml"
  RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "celix --grammar install failed (exit ${rc})")
endif()

execute_process(
  COMMAND "${CELIX_EXE}" --health --config "${SOURCE_DIR}/tests/data/empty.toml"
  RESULT_VARIABLE health_rc
  OUTPUT_VARIABLE health_out
  ERROR_VARIABLE health_err)
set(health_all "${health_out}\n${health_err}")
if(NOT health_rc EQUAL 0)
  message(FATAL_ERROR "celix --health failed (exit ${health_rc}):\n${health_all}")
endif()
if(health_all MATCHES "(^|\n) +(broken|missing|queries) " OR health_all MATCHES "languages\\.toml:")
  message(FATAL_ERROR "Prebuilt grammars failed health check:\n${health_all}")
endif()

file(GLOB built_libs "${work_dir}/grammars/*")
set(copied_libs 0)
foreach(lib IN LISTS built_libs)
  if(IS_DIRECTORY "${lib}")
    continue()
  endif()
  get_filename_component(fname "${lib}" NAME)
  # Skip versioned build copies (name@rev.ext) and c (built by CMake's grammar_c).
  if(fname MATCHES "@" OR fname MATCHES "^c\\.(dll|so|dylib)$")
    continue()
  endif()
  if(fname MATCHES "\\.(dll|so|dylib)$")
    file(COPY_FILE "${lib}" "${grammars_out}/${fname}")
    math(EXPR copied_libs "${copied_libs} + 1")
  endif()
endforeach()

if(copied_libs LESS 40)
  message(FATAL_ERROR "Expected at least 40 non-C grammar libraries, found ${copied_libs} in ${work_dir}/grammars")
endif()

file(GLOB source_dirs "${work_dir}/grammars/sources/*")
set(copied_licences 0)
foreach(src_dir IN LISTS source_dirs)
  if(NOT IS_DIRECTORY "${src_dir}")
    continue()
  endif()
  get_filename_component(dir_name "${src_dir}" NAME)
  string(REGEX REPLACE "@.*$" "" lang_name "${dir_name}")
  if(lang_name STREQUAL "c")
    continue()
  endif()
  file(GLOB root_licences
    "${src_dir}/LICENSE*" "${src_dir}/LICENCE*" "${src_dir}/COPYING*" "${src_dir}/NOTICE*")
  set(found_for_repo 0)
  foreach(lic IN LISTS root_licences)
    if(IS_DIRECTORY "${lic}")
      continue()
    endif()
    get_filename_component(lic_name "${lic}" NAME)
    file(MAKE_DIRECTORY "${licenses_out}/${lang_name}")
    file(COPY_FILE "${lic}" "${licenses_out}/${lang_name}/${lic_name}")
    math(EXPR found_for_repo "${found_for_repo} + 1")
    math(EXPR copied_licences "${copied_licences} + 1")
  endforeach()
  if(found_for_repo EQUAL 0)
    message(FATAL_ERROR "No licence file found in grammar source ${src_dir}")
  endif()
endforeach()

message(STATUS "Staged ${copied_libs} prebuilt grammar libraries and ${copied_licences} licence files in ${OUT_DIR}")
