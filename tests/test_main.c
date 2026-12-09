#include "test.h"

#include "mem/arena.h"
#include "platform/os.h"

int g_test_checks;
int g_test_failures;

// The user's own git excludes file is not the tests' to read: the file walk
// is pointed at a configuration directory that does not exist.
int main(void) {
    Arena env;
    CHECK(arena_init(&env, KB(64)) == CX_OK);
    CHECK(os_env_set(&env, S("XDG_CONFIG_HOME"), S(TEST_FAKE_RG_DIR "/no-config"), NULL) == CX_OK);
    arena_destroy(&env);
    test_base();
    test_arena();
    test_pool();
    test_sync_pool();
    test_array();
    test_base64();
    test_str();
    test_strbuf();
    test_num();
    test_number();
    test_path();
    test_args();
    test_utf8();
    test_grapheme();
    test_regex();
    test_reflow();
    test_rope();
    test_sort();
    test_glob();
    test_ignore();
    test_fuzzy();
    test_selection();
    test_changeset();
    test_transaction();
    test_history();
    test_text();
    test_comment();
    test_textobject();
    test_autopair();
    test_motion();
    test_wrap();
    test_key();
    test_last_line();
    test_layout();
    test_line_edit();
    test_line_history();
    test_input();
    test_grid();
    test_os();
    test_file();
    test_clipboard();
    test_dylib();
    test_loop();
    test_job();
    test_process();
    test_tty();
    test_frame();
    test_position();
    test_uri();
    test_client();
    test_diagnostics();
    test_which_key();
    test_language_servers();
    test_scope();
    test_language();
    test_syntax();
    test_grammars();
    test_encode();
    test_config();
    test_document();
    test_keymap();
    test_editor();
    test_buffers();
    test_file_walk();
    test_global_search();
    test_grammar_install();
    test_jumps();
    test_picker_commands();
    test_macros();
    test_picker();
    test_registers();
    test_search();
    test_view();
    test_mouse();
    test_windows();
    test_workspace();
    test_theme();
    test_surround();
    test_line_ending();
    test_languages_file();
    test_tree_select();
    test_highlight();
    test_health();
    printf("%d checks, %d failures\n", g_test_checks, g_test_failures);
    return g_test_failures ? 1 : 0;
}
