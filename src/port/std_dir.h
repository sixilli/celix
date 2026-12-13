// Standard directories: where celix keeps what it keeps for the user, in the
// places each system's conventions give. Declared here, implemented in
// platform/ (os_win32.c, os_posix.c).
#ifndef CELIX_PORT_STD_DIR_H
#define CELIX_PORT_STD_DIR_H

#include "base/base.h"

typedef struct Arena Arena;

typedef enum StdDir {
    STD_DIR_CONFIG, // what the user writes: config.toml, themes, a runtime of their own
    STD_DIR_DATA,   // what celix makes and keeps
    STD_DIR_CACHE,  // what celix makes and could make again
    STD_DIR_LOG,    // the log
    STD_DIR_STATE   // what celix keeps between sessions that is not worth a backup: undo logs
} StdDir;

// celix's own directory of the kind `which`, allocated in `a`. It need not
// exist yet.
//
//   Windows   config  %APPDATA%\celix
//             data    %LOCALAPPDATA%\celix\data
//             cache   %LOCALAPPDATA%\celix\cache
//             log     %LOCALAPPDATA%\celix\log
//             state   %LOCALAPPDATA%\celix\state
//   elsewhere config  $XDG_CONFIG_HOME/celix  (~/.config/celix)
//             data    $XDG_DATA_HOME/celix    (~/.local/share/celix)
//             cache   $XDG_CACHE_HOME/celix   (~/.cache/celix)
//             log     $XDG_STATE_HOME/celix   (~/.local/state/celix)
//             state   $XDG_STATE_HOME/celix   (~/.local/state/celix)
//
// An XDG variable that is unset or not a full path is not used, as the XDG
// specification says; the place in brackets is used instead. macOS follows
// the XDG layout, as Helix and Neovim do there: a terminal program's files
// are where the shell tools keep theirs, not under ~/Library.
// CX_ERR_NOT_FOUND if the environment gives no answer (no %APPDATA% or
// %LOCALAPPDATA%, no $HOME).
MUST_CHECK Status std_dir_get(Arena *a, StdDir which, Str *out);

#endif
