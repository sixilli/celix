cmake_minimum_required(VERSION 3.21)
project(celix VERSION 0.0.1 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Static C runtime: no CRT DLLs to locate and load at startup.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(CELIX_WERROR "Treat warnings as errors" ON)
option(CELIX_SANITIZE "Build with AddressSanitizer (and UBSan where available)" OFF)
option(CELIX_ANALYZE "Run the compiler's static analyzer (MSVC /analyze, GCC -fanalyzer)" OFF)
option(CELIX_CLANG_TIDY "Run clang-tidy on every source file" OFF)
option(CELIX_TRACY "Build with the Tracy profiler client (fetches Tracy)" OFF)
option(CELIX_FUZZ "Build the fuzz targets of fuzz/ as libFuzzer executables (needs Clang)" OFF)

include(CheckIPOSupported)
check_ipo_supported(RESULT celix_ipo OUTPUT celix_ipo_output LANGUAGES C)
if(celix_ipo)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

# ---------------------------------------------------------------------------
# Flags shared by every target of ours
# ---------------------------------------------------------------------------
add_library(celix_options INTERFACE)
target_compile_definitions(celix_options INTERFACE
  CELIX_VERSION="${PROJECT_VERSION}"
  $<$<CONFIG:Debug>:CELIX_DEBUG>)

# Warning policy: as strict as each compiler allows, and warnings are errors.
# A warning is fixed in the code. Disabling one needs a comment saying why.
if(MSVC)
  target_compile_options(celix_options INTERFACE
    /W4 /utf-8
    # System headers are not ours to fix.
    /external:anglebrackets /external:W0
    # Off-by-default warnings worth having:
    /w14061 /w14062   # enum value not handled in a switch
    /w14242 /w14254   # narrowing conversions
    /w14255           # function declared with () instead of (void)
    /w14287 /w14296   # suspicious unsigned comparisons
    /w14311 /w14826   # pointer truncation / sign-extended conversion
    /w14545 /w14546 /w14547 /w14549 /w14555  # expressions with no effect
    /w14619           # unknown warning number in a pragma
    /w14668           # undefined macro used in #if
    /w14777           # printf format / argument mismatch
    /w14905 /w14906   # string literal casts
    /w14928           # illegal copy-initialisation
    /we4013           # call to an undeclared function
    /we4133           # incompatible pointer types
    # 4204/4221: aggregate initialisers with non-constant values or addresses
    # of locals are standard C99; MSVC flags them as extensions.
    /wd4204 /wd4221)
  target_compile_definitions(celix_options INTERFACE _CRT_SECURE_NO_WARNINGS)
  if(CELIX_WERROR)
    target_compile_options(celix_options INTERFACE /WX)
    target_link_options(celix_options INTERFACE /WX)
  endif()
else()
  target_compile_options(celix_options INTERFACE
    -Wall -Wextra -Wpedantic
    -Wshadow -Wundef -Wvla -Walloca
    -Wconversion -Wsign-conversion -Wdouble-promotion -Wfloat-equal
    -Wformat=2
    -Wcast-qual -Wcast-align -Wbad-function-cast -Wpointer-arith -Wwrite-strings
    -Wstrict-prototypes -Wmissing-prototypes -Wmissing-declarations
    -Wold-style-definition -Wredundant-decls -Wnested-externs
    -Wswitch-enum -Wimplicit-fallthrough -Wnull-dereference
    -Wuninitialized -Winit-self
    -fno-common)
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(celix_options INTERFACE
      -Wlogical-op -Wduplicated-cond -Wduplicated-branches
      -Wjump-misses-init -Wformat-signedness -Wformat-overflow=2
      -Wformat-truncation=2 -Wstringop-overflow=4 -Warray-bounds=2
      -Wtrampolines)
  else() # Clang and AppleClang
    target_compile_options(celix_options INTERFACE
      -Wcomma -Wassign-enum -Wunreachable-code -Wconditional-uninitialized
      -Wmissing-variable-declarations -Wshorten-64-to-32 -Wextra-semi-stmt
      -Wnewline-eof)
  endif()
  if(CELIX_WERROR)
    target_compile_options(celix_options INTERFACE -Werror)
  endif()
endif()

# Static analysis built into the compilers (the "analyze" presets).
if(CELIX_ANALYZE)
  if(MSVC)
    # 28251: wants MUST_CHECK repeated on every definition. The declaration
    # in the header is the contract; repeating it adds nothing.
    target_compile_options(celix_options INTERFACE
      /analyze /analyze:external- /wd28251 /analyze:stacksize32768)
    # stacksize: C6262 reports a function whose frame is over 16 KB unless
    # told otherwise. Drawing the windows holds two copies of the theme
    # (about 22 KB) on the main thread's stack, once and not recursively;
    # 32 KB still catches a large struct put on the stack by mistake.
    # 6387 in the pseudo-terminal host: the analyzer does not know that a
    # CreateProcessW that succeeded filled in the process and thread
    # handles, and reports each later use of them as possibly zero.
    set_source_files_properties(tests/pty_host.c PROPERTIES COMPILE_OPTIONS /wd6387)
  elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(celix_options INTERFACE -fanalyzer)
    # tty_reopen_input makes the console/terminal descriptor 0 for the rest of
    # the process on purpose; the analyzer reports `dup2(fd, 0)` as a
    # descriptor that is never closed. pty_host.c does the same onto fds
    # 0/1/2 in the child right before execv.
    set_source_files_properties(src/platform/tty_win32.c src/platform/tty_posix.c tests/pty_host.c PROPERTIES
      COMPILE_OPTIONS -Wno-analyzer-fd-leak)
    # GCC 13 through 15 hit an internal compiler error in -fanalyzer
    # (get_or_create_widening_svalue) on path_normalize's decrementing loop;
    # path.c is still checked by GCC 16, MSVC /analyze, clang-tidy, ASan and UBSan.
    if(CMAKE_C_COMPILER_VERSION VERSION_LESS 16)
      set_source_files_properties(src/core/path.c PROPERTIES
        COMPILE_OPTIONS -fno-analyzer)
    endif()
  else()
    message(WARNING "CELIX_ANALYZE: use CELIX_CLANG_TIDY with Clang")
  endif()
endif()

# clang-tidy, configured by .clang-tidy at the repository root. It is run
# on our own targets only (set at the end of this file), not on vendored
# code, which keeps its own style. The compile commands it reads are the
# compiler's, so it is told to pass over warning flags that only GCC knows
# (-Wlogical-op and the like) rather than report each as unknown; and
# past clang's note on which of several installed GCCs it would take its
# headers from, which is about the machine, not the code.
if(CELIX_CLANG_TIDY)
  find_program(CELIX_CLANG_TIDY_EXE clang-tidy REQUIRED)
  set(CELIX_CLANG_TIDY_COMMAND "${CELIX_CLANG_TIDY_EXE};--warnings-as-errors=*;--extra-arg=-Wno-unknown-warning-option;--extra-arg=-Wno-gcc-install-dir-libstdcxx")
endif()

if(CELIX_SANITIZE)
  target_compile_definitions(celix_options INTERFACE CELIX_DEBUG)
  if(MSVC)
    target_compile_options(celix_options INTERFACE /fsanitize=address)
    # ASan objects cannot be linked incrementally; say so rather than be warned.
    target_link_options(celix_options INTERFACE /INCREMENTAL:NO)
  else()
    target_compile_options(celix_options INTERFACE
      -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(celix_options INTERFACE -fsanitize=address,undefined)
  endif()
endif()

# Coverage instrumentation for libFuzzer in everything the targets link.
if(CELIX_FUZZ)
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "CELIX_FUZZ needs Clang: libFuzzer is part of its runtime")
  endif()
  target_compile_definitions(celix_options INTERFACE CELIX_DEBUG)
  target_compile_options(celix_options INTERFACE -fsanitize=fuzzer-no-link)
endif()

# ---------------------------------------------------------------------------
# Vendored dependencies (see third_party/README.md). Built with their own
# warning settings; exposed to us as SYSTEM includes.
# ---------------------------------------------------------------------------
add_library(utf8proc STATIC third_party/utf8proc/utf8proc.c)
target_include_directories(utf8proc SYSTEM PUBLIC third_party/utf8proc)
target_compile_definitions(utf8proc PUBLIC UTF8PROC_STATIC)
if(MSVC)
  target_compile_options(utf8proc PRIVATE /W0)
else()
  target_compile_options(utf8proc PRIVATE -w)
endif()

add_library(tomlc17 STATIC third_party/tomlc17/tomlc17.c)
target_include_directories(tomlc17 SYSTEM PUBLIC third_party/tomlc17)
if(MSVC)
  target_compile_options(tomlc17 PRIVATE /W0)
  target_compile_definitions(tomlc17 PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(tomlc17 PRIVATE -w)
endif()

# PCRE2 brings its own CMake build too. The 8-bit library only, static,
# with the JIT; none of its tools or tests.
set(PCRE2_BUILD_PCRE2_8 ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_16 OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_32 OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_JIT ON CACHE BOOL "" FORCE)
set(PCRE2_SHOW_REPORT OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/pcre2 EXCLUDE_FROM_ALL)
# Not part of link-time optimisation: that would compile it again at link
# time, where its warnings cannot be turned off.
set_target_properties(pcre2-8-static PROPERTIES
  INTERPROCEDURAL_OPTIMIZATION OFF INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
if(MSVC)
  target_compile_options(pcre2-8-static PRIVATE /W0)
else()
  target_compile_options(pcre2-8-static PRIVATE -w)
endif()

# yyjson: JSON, for talking to language servers. One file.
add_library(yyjson STATIC third_party/yyjson/yyjson.c)
target_include_directories(yyjson SYSTEM PUBLIC third_party/yyjson)
set_target_properties(yyjson PROPERTIES
  INTERPROCEDURAL_OPTIMIZATION OFF INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
if(MSVC)
  target_compile_options(yyjson PRIVATE /W0)
else()
  target_compile_options(yyjson PRIVATE -w)
endif()

# Lua: the interpreter plugins run in (src/plugin). The library without its
# two programs. It is given its memory by us (mem/heap), so its own use of
# the C heap is never reached.
file(GLOB lua_sources CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/third_party/lua/src/*.c)
add_library(lua STATIC ${lua_sources})
target_include_directories(lua SYSTEM PUBLIC third_party/lua/src)
set_target_properties(lua PROPERTIES
  INTERPROCEDURAL_OPTIMIZATION OFF INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
if(MSVC)
  target_compile_options(lua PRIVATE /W0)
  target_compile_definitions(lua PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(lua PRIVATE -w)
endif()
if(NOT WIN32)
  # What its own Makefile defines for Linux and macOS, less readline: POSIX
  # for io.popen and temporary files, dlopen for modules written in C.
  # Strict C11 hides POSIX otherwise.
  target_compile_definitions(lua PRIVATE LUA_USE_POSIX LUA_USE_DLOPEN
    _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE _DARWIN_C_SOURCE)
  target_link_libraries(lua PRIVATE m ${CMAKE_DL_LIBS})
endif()

# tree-sitter's runtime is one translation unit that includes the rest.
add_library(tree_sitter STATIC third_party/tree-sitter/lib/src/lib.c)
target_include_directories(tree_sitter SYSTEM PUBLIC third_party/tree-sitter/lib/include)
target_include_directories(tree_sitter PRIVATE third_party/tree-sitter/lib/src)
# Not part of link-time optimisation, for the reason given for PCRE2.
set_target_properties(tree_sitter PROPERTIES
  INTERPROCEDURAL_OPTIMIZATION OFF INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
if(MSVC)
  target_compile_options(tree_sitter PRIVATE /W0)
else()
  # Optimised in a debug build too: nobody steps through it, and without
  # that the unit tests spend more time parsing than on anything else. Not
  # with MSVC, whose debug flags (/RTC1) do not go with optimisation.
  target_compile_options(tree_sitter PRIVATE -w $<$<CONFIG:Debug>:-O2>)
  # What its own Makefile defines; strict C11 hides POSIX otherwise.
  target_compile_definitions(tree_sitter PRIVATE
    _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE _DARWIN_C_SOURCE)
endif()

# The runtime directory: what celix loads when a feature first needs it,
# rather than carrying in its executable. It is put together beside the
# executable, which is one of the places celix looks for it.
#
#   runtime/grammars/<language>.<dll|so>   a tree-sitter grammar
#   runtime/queries/<language>/*.scm       what to make of its syntax trees
#   runtime/themes/<name>.toml             a theme
set(CELIX_RUNTIME_DIR ${CMAKE_BINARY_DIR}/runtime)
add_custom_target(celix_runtime)

# A grammar vendored under third_party/grammars/<name>, as a shared library
# of its own: none is linked into celix (see README, Grammars).
function(celix_grammar name)
  set(dir ${CMAKE_SOURCE_DIR}/third_party/grammars/${name})
  set(sources ${dir}/src/parser.c)
  if(EXISTS ${dir}/src/scanner.c)
    list(APPEND sources ${dir}/src/scanner.c)
  endif()
  add_library(grammar_${name} MODULE ${sources})
  target_include_directories(grammar_${name} PRIVATE ${dir}/src)
  set_target_properties(grammar_${name} PROPERTIES
    PREFIX "" OUTPUT_NAME ${name}
    LIBRARY_OUTPUT_DIRECTORY ${CELIX_RUNTIME_DIR}/grammars
    INTERPROCEDURAL_OPTIMIZATION OFF INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
  if(MSVC)
    target_compile_options(grammar_${name} PRIVATE /W0)
  else()
    target_compile_options(grammar_${name} PRIVATE -w $<$<CONFIG:Debug>:-O2>)
  endif()
  add_dependencies(celix_runtime grammar_${name})
endfunction()

celix_grammar(c)

# The queries, for every language whether its grammar is built here or
# installed by the user (`celix --grammar install`): the highlight queries
# vendored from nvim-treesitter (third_party/nvim-treesitter) and those
# written for celix (runtime/queries), which are kept apart from vendored
# files and win where both have a file. Some directories are no language's
# own: their queries are added to by others ("; inherits: ecma").
set(query_roots ${CMAKE_SOURCE_DIR}/third_party/nvim-treesitter/queries
                ${CMAKE_SOURCE_DIR}/runtime/queries)
set(query_copies "")
foreach(root IN LISTS query_roots)
  file(GLOB queries RELATIVE ${root} CONFIGURE_DEPENDS ${root}/*/*.scm)
  foreach(query IN LISTS queries)
    set(copied ${CELIX_RUNTIME_DIR}/queries/${query})
    if(NOT copied IN_LIST query_copies)
      list(APPEND query_copies ${copied})
    endif()
    set(query_source_${query} ${root}/${query})
  endforeach()
endforeach()
foreach(copied IN LISTS query_copies)
  file(RELATIVE_PATH query ${CELIX_RUNTIME_DIR}/queries ${copied})
  add_custom_command(OUTPUT ${copied}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${query_source_${query}} ${copied}
    DEPENDS ${query_source_${query}})
endforeach()
add_custom_target(celix_queries DEPENDS ${query_copies})
add_dependencies(celix_runtime celix_queries)

# The list of languages, beside the grammars.
add_custom_command(OUTPUT ${CELIX_RUNTIME_DIR}/languages.toml
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${CMAKE_SOURCE_DIR}/runtime/languages.toml ${CELIX_RUNTIME_DIR}/languages.toml
  DEPENDS ${CMAKE_SOURCE_DIR}/runtime/languages.toml)
add_custom_target(celix_languages DEPENDS ${CELIX_RUNTIME_DIR}/languages.toml)
add_dependencies(celix_runtime celix_languages)

# The theme files that come with celix, chosen by name: runtime/themes/<name>.toml.
file(GLOB theme_files CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/themes/*.toml)
set(theme_copies "")
foreach(theme IN LISTS theme_files)
  get_filename_component(theme_name ${theme} NAME)
  set(copied ${CELIX_RUNTIME_DIR}/themes/${theme_name})
  add_custom_command(OUTPUT ${copied}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${theme} ${copied}
    DEPENDS ${theme})
  list(APPEND theme_copies ${copied})
endforeach()
add_custom_target(celix_themes DEPENDS ${theme_copies})
add_dependencies(celix_runtime celix_themes)

# libuv brings its own CMake build. Static library only, no tests, and none
# of its targets are built unless something of ours links them.
set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_BENCH OFF CACHE BOOL "" FORCE)
set(ENABLE_CLANG_TIDY OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/libuv EXCLUDE_FROM_ALL)
# Its own build turns on many warnings; they are not ours to act on. Its
# warning flags are removed rather than overridden, so that the compiler
# does not complain about conflicting options.
get_target_property(celix_uv_options uv_a COMPILE_OPTIONS)
list(FILTER celix_uv_options EXCLUDE REGEX "^(/W[0-4]|-W.*)$")
set_target_properties(uv_a PROPERTIES COMPILE_OPTIONS "${celix_uv_options}")
if(MSVC)
  target_compile_options(uv_a PRIVATE /W0)
else()
  target_compile_options(uv_a PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# Everything except main, as a library, so tests and benchmarks can link it
# ---------------------------------------------------------------------------
set(CELIX_CORE_SOURCES
  src/base/base.c
  src/mem/arena.c
  src/mem/heap.c
  src/mem/pool.c
  src/prof/prof.c
  src/core/array.c
  src/core/bitset.c
  src/core/hashmap.c
  src/core/str_id.c
  src/core/autopair.c
  src/core/base64.c
  src/core/changeset.c
  src/core/color.c
  src/core/column_index.c
  src/core/comment.c
  src/core/date.c
  src/core/decoration.c
  src/core/editorconfig.c
  src/core/encoding.c
  src/core/diff.c
  src/core/fuzzy.c
  src/core/git.c
  src/core/gitconfig.c
  src/core/glob.c
  src/core/grapheme.c
  src/core/grid.c
  src/core/hash.c
  src/core/history.c
  src/core/history_log.c
  src/core/ignore.c
  src/core/input.c
  src/core/key.c
  src/core/byte_ring.c
  src/core/last_line.c
  src/core/layout.c
  src/core/log.c
  src/core/line_edit.c
  src/core/line_history.c
  src/core/markdown.c
  src/core/jump_label.c
  src/core/motion.c
  src/core/number.c
  src/core/nvim_parsers.c
  src/core/path.c
  src/core/args.c
  src/core/reflow.c
  src/core/regex.c
  src/core/substitute.c
  src/core/rope.c
  src/core/selection.c
  src/core/snippet.c
  src/core/sort.c
  src/core/str.c
  src/core/strbuf.c
  src/core/text.c
  src/core/textobject.c
  src/core/transaction.c
  src/core/utf8.c
  src/core/virtual_text.c
  src/core/wrap.c
  src/syntax/language.c
  src/syntax/locals.c
  src/syntax/scope.c
  src/syntax/syntax.c
  src/lsp/client.c
  src/lsp/edit.c
  src/lsp/frame.c
  src/lsp/position.c
  src/lsp/settings.c
  src/lsp/tokens.c
  src/lsp/uri.c
  src/term/encode.c
  src/term/screen.c
  src/editor/auto_save.c
  src/editor/command.c
  src/editor/config.c
  src/editor/cursor.c
  src/editor/diagnostics.c
  src/editor/document.c
  src/editor/editor.c
  src/editor/explorer.c
  src/editor/file_load.c
  src/editor/file_picker.c
  src/editor/file_style.c
  src/editor/file_walk.c
  src/editor/global_search.c
  src/editor/grammar_install.c
  src/editor/health.c
  src/editor/diagnostic_text.c
  src/editor/inlay_hints.c
  src/editor/code_lens.c
  src/editor/semantic_tokens.c
  src/editor/goto_file.c
  src/editor/jump_picker.c
  src/editor/register_picker.c
  src/editor/recovery.c
  src/editor/jumps.c
  src/editor/mark_picker.c
  src/editor/marks.c
  src/editor/recent_files.c
  src/editor/undo_log.c
  src/editor/palette.c
  src/editor/keymap.c
  src/editor/key_reference.c
  src/editor/disk_watch.c
  src/editor/info_box.c
  src/editor/language_servers.c
  src/editor/languages_file.c
  src/editor/menu.c
  src/editor/oil.c
  src/editor/panel.c
  src/editor/picker.c
  src/editor/popup.c
  src/editor/preview.c
  src/editor/registers.c
  src/editor/search.c
  src/editor/segments.c
  src/editor/shell.c
  src/editor/snippet_session.c
  src/editor/theme.c
  src/editor/topline.c
  src/editor/typed.c
  src/editor/vcs.c
  src/editor/vcs_diff.c
  src/editor/view.c
  src/editor/which_key.c
  src/editor/workspace.c
  src/editor/workspace_diagnostics.c
  src/plugin/api.c
  src/plugin/api_lsp.c
  src/plugin/api_syntax.c
  src/plugin/api_sys.c
  src/plugin/async.c
  src/plugin/interp.c
  src/plugin/plugin_install.c
  src/plugin/plugins.c
  src/plugin/schema.c
  src/plugin/ui_window.c)
set(CELIX_PLATFORM_SOURCES
  src/platform/file_util.c
  src/platform/os_util.c
  src/platform/file_watch.c
  src/platform/job.c
  src/platform/loop.c
  src/platform/process.c
  src/platform/shutdown.c
  src/platform/tty_guard.c
  src/platform/tty_input.c
  src/platform/uv_status.c
  src/platform/watchdog.c)
if(WIN32)
  list(APPEND CELIX_PLATFORM_SOURCES
    src/platform/clipboard_win32.c src/platform/crash_win32.c src/platform/dylib_win32.c
    src/platform/file_win32.c src/platform/os_win32.c src/platform/process_tree_win32.c
    src/platform/tty_win32.c)
else()
  list(APPEND CELIX_PLATFORM_SOURCES
    src/platform/clipboard_posix.c src/platform/crash_posix.c src/platform/dylib_posix.c
    src/platform/file_posix.c src/platform/os_posix.c src/platform/process_tree_posix.c
    src/platform/tty_posix.c)
  # We compile as strict C11, which hides everything POSIX. The platform
  # layer, and only it, asks for POSIX back. This has to come from the
  # command line: the macros must be seen before the first system header,
  # and our own headers include some.
  set_source_files_properties(${CELIX_PLATFORM_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS "_POSIX_C_SOURCE=200809L;_DEFAULT_SOURCE;_DARWIN_C_SOURCE")
endif()
list(APPEND CELIX_CORE_SOURCES ${CELIX_PLATFORM_SOURCES})

add_library(celix_core STATIC ${CELIX_CORE_SOURCES})
target_include_directories(celix_core PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(celix_core PUBLIC celix_options Threads::Threads PRIVATE utf8proc tomlc17 pcre2-8-static tree_sitter yyjson lua uv_a
  ${CMAKE_DL_LIBS})
# Repeated as SYSTEM so that libuv's headers are held to its standards, not ours.
target_include_directories(celix_core SYSTEM PRIVATE third_party/libuv/include)

# Startup: libuv imports USER32, WS2_32 and (for child processes) ADVAPI32,
# and Windows loading those before main costs about 2 ms (see bench/results.md). Delay-loading defers that to
# first use, which happens on the warm-up thread (platform/loop.h).
# 4199: a program that links us but uses no libuv has nothing to delay.
# MinGW has no equivalent switch; its builds are for development only.
if(MSVC)
  target_link_options(celix_core INTERFACE
    /DELAYLOAD:USER32.dll /DELAYLOAD:WS2_32.dll /DELAYLOAD:ADVAPI32.dll /IGNORE:4199)
  target_link_libraries(celix_core INTERFACE delayimp)
endif()

if(CELIX_TRACY)
  enable_language(CXX)
  include(FetchContent)
  FetchContent_Declare(tracy
    GIT_REPOSITORY https://github.com/wolfpld/tracy.git
    GIT_TAG v0.11.1
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(tracy)
  target_link_libraries(celix_core PUBLIC Tracy::TracyClient)
  target_compile_definitions(celix_core PUBLIC CELIX_TRACY)
endif()

add_executable(celix src/app/main.c)
set_target_properties(celix PROPERTIES OUTPUT_NAME cx)
target_link_libraries(celix PRIVATE celix_core)
add_dependencies(celix celix_runtime)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
enable_testing()

add_executable(celix_tests
  tests/test_main.c
  tests/test_util.c
  tests/test_util_os.c
  tests/base/test_base.c
  tests/mem/test_arena.c
  tests/mem/test_heap.c
  tests/mem/test_pool.c
  tests/mem/test_sync_pool.c
  tests/fuzz/test_fuzz_corpus.c
  tests/core/test_array.c
  tests/core/test_bitset.c
  tests/core/test_hashmap.c
  tests/core/test_str_id.c
  tests/core/test_autopair.c
  tests/core/test_base64.c
  tests/core/test_changeset.c
  tests/core/test_color.c
  tests/core/test_column_index.c
  tests/core/test_comment.c
  tests/core/test_date.c
  tests/core/test_decoration.c
  tests/core/test_editorconfig.c
  tests/core/test_encoding.c
  tests/core/test_diff.c
  tests/core/test_fuzzy.c
  tests/core/test_git.c
  tests/core/test_gitconfig.c
  tests/core/test_glob.c
  tests/core/test_grapheme.c
  tests/core/test_grid.c
  tests/core/test_hash.c
  tests/core/test_history.c
  tests/core/test_history_log.c
  tests/core/test_ignore.c
  tests/core/test_input.c
  tests/core/test_key.c
  tests/core/test_byte_ring.c
  tests/core/test_last_line.c
  tests/core/test_layout.c
  tests/core/test_log.c
  tests/core/test_line_edit.c
  tests/core/test_line_history.c
  tests/core/test_markdown.c
  tests/core/test_jump_label.c
  tests/core/test_motion.c
  tests/core/test_num.c
  tests/core/test_number.c
  tests/core/test_nvim_parsers.c
  tests/core/test_path.c
  tests/core/test_args.c
  tests/core/test_reflow.c
  tests/core/test_regex.c
  tests/core/test_substitute.c
  tests/core/test_rope.c
  tests/core/test_selection.c
  tests/core/test_snippet.c
  tests/core/test_sort.c
  tests/core/test_str.c
  tests/core/test_strbuf.c
  tests/core/test_text.c
  tests/core/test_textobject.c
  tests/core/test_transaction.c
  tests/core/test_utf8.c
  tests/core/test_virtual_text.c
  tests/core/test_wrap.c
  tests/platform/test_clipboard.c
  tests/platform/test_dylib.c
  tests/platform/test_file.c
  tests/platform/test_job.c
  tests/platform/test_process.c
  tests/platform/test_os.c
  tests/platform/test_loop.c
  tests/platform/test_file_watch.c
  tests/platform/test_tty.c
  tests/platform/test_crash.c
  tests/platform/test_watchdog.c
  tests/lsp/test_client.c
  tests/lsp/test_edit.c
  tests/lsp/test_frame.c
  tests/lsp/test_position.c
  tests/lsp/test_settings.c
  tests/lsp/test_tokens.c
  tests/lsp/test_uri.c
  tests/syntax/test_language.c
  tests/syntax/test_grammars.c
  tests/syntax/test_locals.c
  tests/syntax/test_scope.c
  tests/syntax/test_syntax.c
  tests/term/test_encode.c
  tests/editor/test_buffers.c
  tests/editor/test_config.c
  tests/editor/test_document.c
  tests/editor/test_editor.c
  tests/editor/test_editor_commands.c
  tests/editor/test_file_load.c
  tests/editor/test_file_style.c
  tests/editor/test_file_walk.c
  tests/editor/test_global_search.c
  tests/editor/test_grammar_install.c
  tests/editor/test_auto_save.c
  tests/editor/test_jumps.c
  tests/editor/test_marks.c
  tests/editor/test_recent_files.c
  tests/editor/test_undo_log.c
  tests/editor/test_picker_commands.c
  tests/editor/test_keymap.c
  tests/editor/test_key_reference.c
  tests/editor/test_languages_file.c
  tests/editor/test_macros.c
  tests/editor/test_picker.c
  tests/editor/test_preview.c
  tests/editor/test_registers.c
  tests/editor/test_recovery.c
  tests/editor/test_search.c
  tests/editor/test_segments.c
  tests/editor/test_disk_watch.c
  tests/editor/test_shell.c
  tests/editor/test_mouse.c
  tests/editor/test_windows.c
  tests/editor/test_view.c
  tests/editor/test_surround.c
  tests/editor/test_line_ending.c
  tests/editor/test_theme.c
  tests/editor/test_tree_select.c
  tests/editor/test_tree_indent.c
  tests/editor/test_vcs.c
  tests/editor/test_workspace.c
  tests/editor/test_workspace_diagnostics.c
  tests/editor/test_highlight.c
  tests/editor/test_diagnostics.c
  tests/editor/test_which_key.c
  tests/editor/test_popup.c
  tests/editor/test_panel.c
  tests/editor/test_explorer.c
  tests/editor/test_oil.c
  tests/editor/test_menu.c
  tests/editor/test_snippet_session.c
  tests/editor/test_language_servers.c
  tests/editor/test_vcs_diff.c
  tests/editor/test_health.c
  tests/editor/test_inlay_hints.c
  tests/editor/test_code_lens.c
  tests/editor/test_semantic_tokens.c
  tests/editor/test_topline.c
  tests/plugin/test_api.c
  tests/plugin/test_api_lsp.c
  tests/plugin/test_api_syntax.c
  tests/plugin/test_examples_pl5.c
  tests/plugin/test_interp.c
  tests/plugin/test_plugin_install.c
  tests/plugin/test_plugins.c
  tests/app/test_pty.c)
target_include_directories(celix_tests PRIVATE tests tests/editor .)

# The fuzz targets (see fuzz/fuzz.h). Here each is an object library whose
# entry point is renamed, so that one test can call them all.
set(CELIX_FUZZ_TARGETS key input config lsp_frame lsp_action utf8 snippet encoding history_log)
foreach(name IN LISTS CELIX_FUZZ_TARGETS)
  add_library(fuzz_obj_${name} OBJECT fuzz/${name}.c)
  target_include_directories(fuzz_obj_${name} PRIVATE . src)
  target_compile_definitions(fuzz_obj_${name} PRIVATE LLVMFuzzerTestOneInput=fuzz_${name})
  target_link_libraries(fuzz_obj_${name} PRIVATE celix_core tree_sitter tomlc17 yyjson)
  target_sources(celix_tests PRIVATE $<TARGET_OBJECTS:fuzz_obj_${name}>)
  if(CELIX_FUZZ)
    add_executable(fuzz_${name} fuzz/${name}.c)
    target_include_directories(fuzz_${name} PRIVATE .)
    target_link_libraries(fuzz_${name} PRIVATE celix_core tree_sitter tomlc17 yyjson)
    target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer)
  endif()
endforeach()
target_compile_definitions(celix_tests PRIVATE FUZZ_CORPUS_DIR="${CMAKE_SOURCE_DIR}/fuzz/corpus"
                                               DOCS_DIR="${CMAKE_SOURCE_DIR}/docs"
                                               EXAMPLES_DIR="${CMAKE_SOURCE_DIR}/examples")
target_link_libraries(celix_tests PRIVATE celix_core tree_sitter tomlc17 yyjson lua)
add_dependencies(celix_tests celix_runtime)
# A program for the process tests to run.
add_executable(test_child tests/child.c)
add_dependencies(celix_tests test_child)
# A program that dies on purpose, for the tests of dying well: linked with
# everything, so that it dies through the editor's own handlers.
add_executable(test_crash_child tests/crash_child.c)
target_link_libraries(test_crash_child PRIVATE celix_core)
target_compile_definitions(test_crash_child PRIVATE TEST_CHILD_PATH="$<TARGET_FILE:test_child>")
add_dependencies(test_crash_child test_child)
add_dependencies(celix_tests test_crash_child)
# A stand-in language server for the client's tests to talk to.
add_executable(test_lsp_server tests/lsp_server.c)
add_dependencies(celix_tests test_lsp_server)
# A stand-in for ripgrep, built as `rg` in a directory of its own so that a
# test can put that directory on PATH.
add_executable(fake_rg tests/fake_rg.c)
set_target_properties(fake_rg PROPERTIES OUTPUT_NAME rg
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/fake_rg)
add_dependencies(celix_tests fake_rg)
# Runs a program in a pseudo-terminal, for the tests of the editor itself in
# one (tests/app/test_pty.c).
add_executable(test_pty_host tests/pty_host.c)
target_link_libraries(test_pty_host PRIVATE celix_options)
if(WIN32)
  target_link_libraries(test_pty_host PRIVATE shell32)
else()
  target_compile_definitions(test_pty_host PRIVATE
    _XOPEN_SOURCE=700 _DEFAULT_SOURCE _DARWIN_C_SOURCE)
endif()
add_dependencies(celix_tests test_pty_host celix)
# Runs a scripted session of the editor in that pseudo-terminal and prints
# the screen (tests/pty_session.c); the scripts are in tests/sessions.
add_executable(test_pty_session tests/pty_session.c)
target_link_libraries(test_pty_session PRIVATE celix_core)
add_dependencies(test_pty_session test_pty_host celix test_lsp_server fake_rg)
add_dependencies(celix_tests test_pty_session)
target_compile_definitions(celix_tests PRIVATE
  TEST_PTY_HOST_PATH="$<TARGET_FILE:test_pty_host>"
  TEST_CELIX_PATH="$<TARGET_FILE:celix>"
  TEST_FAKE_RG_DIR="$<TARGET_FILE_DIR:fake_rg>"
  TEST_RUNTIME_DIR="${CELIX_RUNTIME_DIR}"
  TEST_CHILD_PATH="$<TARGET_FILE:test_child>"
  TEST_CRASH_CHILD_PATH="$<TARGET_FILE:test_crash_child>"
  TEST_LSP_SERVER_PATH="$<TARGET_FILE:test_lsp_server>")

# Every unit test, each test function in a process and a directory of its
# own, several at once (see tests/test_main.c): half the processors, and
# eight at most, as other builds and tests are usually going on beside this
# one and some tests measure time. `celix_tests` alone runs them in one
# process, one after another, which is what a debugger wants.
include(ProcessorCount)
ProcessorCount(celix_processors)
math(EXPR celix_test_jobs "(${celix_processors} + 1) / 2")
if(celix_test_jobs GREATER 8)
  set(celix_test_jobs 8)
elseif(celix_test_jobs LESS 1)
  set(celix_test_jobs 1)
endif()
set(CELIX_TEST_JOBS ${celix_test_jobs} CACHE STRING "Unit test functions run at once by CTest")
add_test(NAME unit COMMAND celix_tests --jobs ${CELIX_TEST_JOBS})
# The sessions that check for themselves what only the built editor in a
# terminal shows. The others in tests/sessions are for a person to run and
# read, in the same way:
#   test_pty_session <test_pty_host> <celix> <source root> <script>
# from the build directory, where each leaves celix_sessions/<name>.
# A session ends without releasing its memory (src/app/main.c), and what
# only arenas point to, such as a loaded grammar's compiled regexes, the
# leak checker takes for lost: under a sanitizer it is not asked.
foreach(name IN ITEMS lsp first_frame release_matrix)
  add_test(NAME session-${name}
    COMMAND test_pty_session $<TARGET_FILE:test_pty_host> $<TARGET_FILE:celix>
            ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/tests/sessions/${name}.session
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
  set_tests_properties(session-${name} PROPERTIES SKIP_RETURN_CODE 77
    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
endforeach()
add_test(NAME structural-rules
  COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${CMAKE_SOURCE_DIR}/src
          -DFUZZ_DIR=${CMAKE_SOURCE_DIR}/fuzz
          -P ${CMAKE_SOURCE_DIR}/tools/check_rules.cmake)
add_test(NAME third-party-inventory
  COMMAND ${CMAKE_COMMAND} -DTHIRD_PARTY_DIR=${CMAKE_SOURCE_DIR}/third_party
          -P ${CMAKE_SOURCE_DIR}/tools/check_third_party.cmake)
add_test(NAME smoke-version COMMAND celix --version)
add_test(NAME smoke-health
  COMMAND celix --health --config ${CMAKE_SOURCE_DIR}/tests/data/empty.toml)
# A configuration with a plugins directory beside it: --health reads the
# entry files and loads every plugin. Its log and the place installed
# plugins would be are kept inside the build directory.
add_test(NAME smoke-health-plugins
  COMMAND celix --health --config ${CMAKE_SOURCE_DIR}/tests/data/with_plugins/config.toml)
set_tests_properties(smoke-health-plugins PROPERTIES
  PASS_REGULAR_EXPRESSION "hello +loaded"
  ENVIRONMENT "LOCALAPPDATA=${CMAKE_BINARY_DIR}/health-plugins;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/health-plugins;XDG_STATE_HOME=${CMAKE_BINARY_DIR}/health-plugins")
# The test runner provides no terminal. With --exit-when-ready celix goes as
# far as building its first frame and stops; without it, it must refuse to
# start and say why.
# Each names a configuration file, so that the result does not depend on
# what is in the home directory of whoever runs the tests.
set(CELIX_TEST_CONFIG --config ${CMAKE_SOURCE_DIR}/tests/data/empty.toml)
add_test(NAME smoke-first-frame
  COMMAND celix --startup-time --exit-when-ready ${CELIX_TEST_CONFIG})
add_test(NAME smoke-first-frame-with-file
  COMMAND celix --exit-when-ready ${CELIX_TEST_CONFIG} ${CMAKE_SOURCE_DIR}/README.md)
add_test(NAME smoke-first-frame-with-files
  COMMAND celix --exit-when-ready ${CELIX_TEST_CONFIG} ${CMAKE_SOURCE_DIR}/README.md
          ${CMAKE_SOURCE_DIR}/ROADMAP.md ${CMAKE_SOURCE_DIR}/no-such-file-yet.txt)
add_test(NAME smoke-first-frame-with-config
  COMMAND celix --exit-when-ready --config ${CMAKE_SOURCE_DIR}/bench/config_typical.toml)
set_tests_properties(
  smoke-first-frame smoke-first-frame-with-file smoke-first-frame-with-files
  smoke-first-frame-with-config
  PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
add_test(NAME smoke-no-terminal COMMAND celix ${CELIX_TEST_CONFIG})
set_tests_properties(smoke-no-terminal PROPERTIES WILL_FAIL TRUE)
# The benchmark's configuration must itself be free of mistakes, or it
# would be measuring the error path.
add_test(NAME bench-config-is-valid
  COMMAND celix --health --config ${CMAKE_SOURCE_DIR}/bench/config_typical.toml)
set_tests_properties(bench-config-is-valid PROPERTIES
  FAIL_REGULAR_EXPRESSION "line [0-9]+ ;not present")
add_test(NAME bench-plugins-config-is-valid
  COMMAND celix --health --config ${CMAKE_SOURCE_DIR}/bench/plugins_config/config.toml)
set_tests_properties(bench-plugins-config-is-valid PROPERTIES
  PASS_REGULAR_EXPRESSION "found +8 in 1 files"
  FAIL_REGULAR_EXPRESSION "problems|FAILED|SWITCHED OFF"
  ENVIRONMENT "LOCALAPPDATA=${CMAKE_BINARY_DIR}/bench-plugins-health;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/bench-plugins-health;XDG_STATE_HOME=${CMAKE_BINARY_DIR}/bench-plugins-health")
add_test(NAME smoke-bad-option COMMAND celix --no-such-option)
set_tests_properties(smoke-bad-option PROPERTIES WILL_FAIL TRUE)
# docs/SETTINGS.md and docs/KEYS.md are what celix --settings and --keys print.
add_test(NAME reference-settings-is-current
  COMMAND ${CMAKE_COMMAND} -DCELIX=$<TARGET_FILE:celix> -DOPTION=--settings
          -DREFERENCE=${CMAKE_SOURCE_DIR}/docs/SETTINGS.md
          -P ${CMAKE_SOURCE_DIR}/tools/check_reference.cmake)
add_test(NAME reference-keys-is-current
  COMMAND ${CMAKE_COMMAND} -DCELIX=$<TARGET_FILE:celix> -DOPTION=--keys
          -DREFERENCE=${CMAKE_SOURCE_DIR}/docs/KEYS.md
          -P ${CMAKE_SOURCE_DIR}/tools/check_reference.cmake)
add_test(NAME reference-plugins-is-current
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/src/plugin
          -DREFERENCE=${CMAKE_SOURCE_DIR}/docs/PLUGINS.md
          -P ${CMAKE_SOURCE_DIR}/tools/check_plugin_docs.cmake)
# What the release executable loads before main: anything new is delay-loaded
# above (with the libuv DLLs) or added here on purpose. Only MSVC delay-loads,
# and only its release build is what users get. The api-ms-win-* name is an
# API set (libuv's pipes use WaitOnAddress): the loader resolves it to
# KERNELBASE, which every process has, so it reads no file.
if(MSVC AND CMAKE_BUILD_TYPE STREQUAL "Release")
  get_filename_component(celix_linker_dir "${CMAKE_LINKER}" DIRECTORY)
  find_program(CELIX_DUMPBIN dumpbin HINTS "${celix_linker_dir}" REQUIRED)
  add_test(NAME release-load-time-dlls
    COMMAND ${CMAKE_COMMAND} -DDUMPBIN=${CELIX_DUMPBIN} -DEXE=$<TARGET_FILE:celix>
            -DALLOWED=KERNEL32.dll,api-ms-win-core-synch-l1-2-0.dll
            -P ${CMAKE_SOURCE_DIR}/tools/check_dlls.cmake)
endif()

# ---------------------------------------------------------------------------
# Benchmarks: `cmake --build --preset release --target bench`
# ---------------------------------------------------------------------------
add_executable(bench_floor bench/floor.c)
target_link_libraries(bench_floor PRIVATE celix_options)

add_executable(startup_bench bench/startup.c)
target_link_libraries(startup_bench PRIVATE celix_core)

add_executable(micro_bench bench/micro.c)
target_link_libraries(micro_bench PRIVATE celix_core)
target_compile_definitions(micro_bench PRIVATE
  BENCH_CONFIG_PATH="${CMAKE_SOURCE_DIR}/bench/config_typical.toml"
  BENCH_REPO_ROOT="${CMAKE_SOURCE_DIR}"
  BENCH_FIXTURE_DIR="${CMAKE_BINARY_DIR}/bench-fixtures"
  BENCH_RUNTIME_DIR="${CELIX_RUNTIME_DIR}")
add_dependencies(micro_bench celix_runtime)

add_custom_target(bench-startup
  COMMAND startup_bench $<TARGET_FILE:bench_floor>
  COMMAND startup_bench $<TARGET_FILE:celix> --exit-when-ready
          --config ${CMAKE_SOURCE_DIR}/tests/data/empty.toml
  COMMAND startup_bench $<TARGET_FILE:celix> --exit-when-ready
          --config ${CMAKE_SOURCE_DIR}/bench/config_typical.toml ${CMAKE_SOURCE_DIR}/README.md
  COMMAND startup_bench $<TARGET_FILE:celix> --exit-when-ready
          --config ${CMAKE_SOURCE_DIR}/bench/plugins_config/config.toml ${CMAKE_SOURCE_DIR}/README.md
  COMMAND startup_bench $<TARGET_FILE:celix> --health
          --config ${CMAKE_SOURCE_DIR}/tests/data/empty.toml
  COMMAND $<TARGET_FILE:celix> --startup-time --exit-when-ready
          --config ${CMAKE_SOURCE_DIR}/bench/config_typical.toml ${CMAKE_SOURCE_DIR}/README.md
  DEPENDS startup_bench bench_floor celix
  USES_TERMINAL
  COMMENT "Startup benchmark (floor = empty program built with the same flags)")

add_custom_target(bench-micro
  COMMAND micro_bench
  DEPENDS micro_bench
  USES_TERMINAL
  COMMENT "Micro-benchmarks")

add_custom_target(bench DEPENDS bench-startup bench-micro)

# ---------------------------------------------------------------------------
# Tools run by hand
# ---------------------------------------------------------------------------
# Shows what the terminal sends for each key: tools/key_probe.c.
add_executable(key_probe tools/key_probe.c)
target_link_libraries(key_probe PRIVATE celix_core)

# clang-tidy on our own targets (see CELIX_CLANG_TIDY above).
if(CELIX_CLANG_TIDY)
  set_target_properties(celix_core celix celix_tests test_child test_crash_child test_lsp_server test_pty_host test_pty_session bench_floor
    startup_bench micro_bench key_probe PROPERTIES C_CLANG_TIDY "${CELIX_CLANG_TIDY_COMMAND}")
endif()

# ---------------------------------------------------------------------------
# Installing, and the release archives
#
#   cmake --install build/release --prefix <prefix> [--strip]
#   cmake --build --preset release --target package
#
# celix finds what it comes with in the `runtime` directory beside its
# executable (editor_runtime_dirs), so the executable and that directory
# are installed side by side, and what is installed can be moved anywhere.
#
#   Windows                    elsewhere
#   <prefix>/cx.exe            <prefix>/lib/celix/cx
#   <prefix>/runtime/          <prefix>/lib/celix/runtime/
#                              <prefix>/bin/cx -> ../lib/celix/cx
#   <prefix>/LICENSE           <prefix>/share/doc/celix/LICENSE
#   <prefix>/docs/             <prefix>/share/doc/celix/
#   <prefix>/licenses/         <prefix>/share/doc/celix/licenses/
#
# The link in bin/ is what goes on PATH: the system's own answer to "which
# file is this program" (os_exe_path) is the file the link leads to.
#
# Only what is listed here is installed: the vendored libraries' own install
# rules are left out with their directories (EXCLUDE_FROM_ALL above).
# ---------------------------------------------------------------------------
if(WIN32)
  set(CELIX_INSTALL_APP .)
  set(CELIX_INSTALL_LICENSE .)
  set(CELIX_INSTALL_DOC docs)
  set(CELIX_INSTALL_LICENSES licenses)
else()
  set(CELIX_INSTALL_APP lib/celix)
  set(CELIX_INSTALL_LICENSE share/doc/celix)
  set(CELIX_INSTALL_DOC share/doc/celix)
  set(CELIX_INSTALL_LICENSES share/doc/celix/licenses)
endif()

install(TARGETS celix RUNTIME DESTINATION ${CELIX_INSTALL_APP})
if(NOT WIN32)
  install(CODE "
    file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin\")
    file(CREATE_LINK ../lib/celix/cx \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/cx\" SYMBOLIC)
    list(APPEND CMAKE_INSTALL_MANIFEST_FILES \"\${CMAKE_INSTALL_PREFIX}/bin/cx\")
    message(STATUS \"Installing: \$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/cx -> ../lib/celix/cx\")")
endif()

# The runtime directory, from the same sources the build's copy is made of
# and not from that copy, which may hold what a test or a person put there.
# Prebuilt grammars staged by `package-grammars` (and their upstream licences)
# are included automatically when present.
add_custom_target(package-grammars
  COMMAND ${CMAKE_COMMAND}
          -DCELIX_EXE=$<TARGET_FILE:celix>
          -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
          -DOUT_DIR=${CMAKE_BINARY_DIR}/package_grammars
          -P ${CMAKE_SOURCE_DIR}/tools/package_grammars.cmake
  DEPENDS celix celix_runtime
  USES_TERMINAL)
install(TARGETS grammar_c LIBRARY DESTINATION ${CELIX_INSTALL_APP}/runtime/grammars)
install(DIRECTORY ${CMAKE_BINARY_DIR}/package_grammars/grammars/
  DESTINATION ${CELIX_INSTALL_APP}/runtime/grammars OPTIONAL)
install(FILES runtime/languages.toml DESTINATION ${CELIX_INSTALL_APP}/runtime)
install(FILES ${theme_files} DESTINATION ${CELIX_INSTALL_APP}/runtime/themes)
foreach(copied IN LISTS query_copies)
  file(RELATIVE_PATH query ${CELIX_RUNTIME_DIR}/queries ${copied})
  get_filename_component(query_language ${query} DIRECTORY)
  install(FILES ${query_source_${query}}
    DESTINATION ${CELIX_INSTALL_APP}/runtime/queries/${query_language})
endforeach()

# The licence, the pages for people using celix, and the licence of
# everything vendored, each under the path third_party/README.md gives it.
install(FILES LICENSE DESTINATION ${CELIX_INSTALL_LICENSE})
file(GLOB doc_files CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/docs/*.md)
install(FILES ${doc_files} DESTINATION ${CELIX_INSTALL_DOC})
install(FILES third_party/README.md DESTINATION ${CELIX_INSTALL_LICENSES})
file(GLOB_RECURSE third_party_licences RELATIVE ${CMAKE_SOURCE_DIR}/third_party CONFIGURE_DEPENDS
  ${CMAKE_SOURCE_DIR}/third_party/LICENSE* ${CMAKE_SOURCE_DIR}/third_party/LICENCE*
  ${CMAKE_SOURCE_DIR}/third_party/COPYING ${CMAKE_SOURCE_DIR}/third_party/AUTHORS*)
foreach(licence IN LISTS third_party_licences)
  get_filename_component(licence_dir ${licence} DIRECTORY)
  install(FILES third_party/${licence} DESTINATION ${CELIX_INSTALL_LICENSES}/${licence_dir})
endforeach()
install(DIRECTORY ${CMAKE_BINARY_DIR}/package_grammars/licenses/
  DESTINATION ${CELIX_INSTALL_LICENSES}/grammars OPTIONAL)

# One archive of what is installed: celix-<version>-<system>-<processor>,
# a zip on Windows and a tar.gz elsewhere, with its SHA-256 beside it, in
# <build>/package.
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" celix_processor)
if(celix_processor STREQUAL "amd64")
  set(celix_processor x86_64)
elseif(celix_processor STREQUAL "aarch64")
  set(celix_processor arm64)
endif()
if(WIN32)
  set(celix_system windows)
  set(CPACK_GENERATOR ZIP)
elseif(APPLE)
  set(celix_system macos)
  set(CPACK_GENERATOR TGZ)
else()
  string(TOLOWER "${CMAKE_SYSTEM_NAME}" celix_system)
  set(CPACK_GENERATOR TGZ)
  # Not on macOS, where stripping undoes the signature the linker gives an
  # arm64 program, without which it is not run.
  set(CPACK_STRIP_FILES ON)
endif()
set(CPACK_PACKAGE_NAME celix)
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_FILE_NAME celix-${PROJECT_VERSION}-${celix_system}-${celix_processor})
set(CPACK_PACKAGE_DIRECTORY ${CMAKE_BINARY_DIR}/package)
set(CPACK_PACKAGE_CHECKSUM SHA256)
include(CPack)
