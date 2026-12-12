#include "test.h"

#include "mem/arena.h"
#include "platform/os.h"

int g_test_checks;
int g_test_failures;

// The user's own git excludes file, themes and log are not the tests' to
// read or write: every standard directory, on every platform, is one that
// does not exist.
int main(void) {
    static const Str VARIABLES[] = {S_INIT("XDG_CONFIG_HOME"), S_INIT("XDG_DATA_HOME"),
                                    S_INIT("XDG_CACHE_HOME"), S_INIT("XDG_STATE_HOME"),
                                    S_INIT("APPDATA"), S_INIT("LOCALAPPDATA")};
    Arena env;
    usize i;
    CHECK(arena_init(&env, KB(64)) == CX_OK);
    for (i = 0; i < ARRAY_COUNT(VARIABLES); i++) {
        CHECK(os_env_set(&env, VARIABLES[i], S(TEST_FAKE_RG_DIR "/no-config"), NULL) == CX_OK);
    }
    arena_destroy(&env);
    test_base();
    test_arena();
    test_pool();
    test_sync_pool();
    test_array();
    test_bitset();
    test_hashmap();
    test_str_id();
    test_base64();
    test_str();
    test_strbuf();
    test_num();
    test_number();
    test_nvim_parsers();
    test_path();
    test_args();
    test_utf8();
    test_grapheme();
    test_regex();
    test_reflow();
    test_markdown();
    test_rope();
    test_snippet();
    test_sort();
    test_gitconfig();
    test_glob();
    test_ignore();
    test_fuzzy();
    test_selection();
    test_changeset();
    test_transaction();
    test_history();
    test_text();
    test_color();
    test_column_index();
    test_comment();
    test_editorconfig();
    test_encoding();
    test_diff();
    test_textobject();
    test_autopair();
    test_motion();
    test_jump_label();
    test_virtual_text();
    test_wrap();
    test_key();
    test_byte_ring();
    test_last_line();
    test_log();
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
    test_file_watch();
    test_job();
    test_process();
    test_tty();
    test_crash();
    test_watchdog();
    test_frame();
    test_position();
    test_edit();
    test_uri();
    test_settings();
    test_tokens();
    test_client();
    test_diagnostics();
    test_workspace_diagnostics();
    test_which_key();
    test_popup();
    test_panel();
    test_explorer();
    test_menu();
    test_snippet_session();
    test_language_servers();
    test_scope();
    test_language();
    test_syntax();
    test_locals();
    test_grammars();
    test_encode();
    test_config();
    test_document();
    test_keymap();
    test_key_reference();
    test_editor();
    test_buffers();
    test_file_load();
    test_file_style();
    test_file_walk();
    test_global_search();
    test_grammar_install();
    test_jumps();
    test_marks();
    test_recent_files();
    test_auto_save();
    test_picker_commands();
    test_macros();
    test_picker();
    test_preview();
    test_registers();
    test_recovery();
    test_search();
    test_disk_watch();
    test_shell();
    test_view();
    test_mouse();
    test_windows();
    test_workspace();
    test_git();
    test_date();
    test_vcs();
    test_theme();
    test_surround();
    test_line_ending();
    test_languages_file();
    test_tree_select();
    test_tree_indent();
    test_highlight();
    test_vcs_diff();
    test_health();
    test_inlay_hints();
    test_code_lens();
    test_semantic_tokens();
    test_fuzz_corpus();
    test_pty();
    printf("%d checks, %d failures\n", g_test_checks, g_test_failures);
    return g_test_failures ? 1 : 0;
}
