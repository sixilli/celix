// Registers: named places that hold text.
//
// A register is named by one character and holds a list of strings: one
// per selection at the time it was written, so that what was yanked from
// several places can be pasted back to several places.
//
// This module is only the store. What particular names mean (the default
// register, the clipboard, the read-only ones) is decided by the commands
// that read and write them; see the README, "Registers".
#ifndef CELIX_EDITOR_REGISTERS_H
#define CELIX_EDITOR_REGISTERS_H

#include "base/base.h"
#include "mem/arena.h"

// More names than anyone uses: the letters, the digits and the handful
// with a special meaning come to under seventy.
#define REGISTERS_MAX 128

// The history of yanks is kept in slots of its own, named from this above
// the last code point so that no register can have such a name. It is a ring
// of REGISTERS_HISTORY_MAX entries; an entry is a register's whole list of
// values. The newest entries are kept while their text comes to no more than
// REGISTERS_HISTORY_BYTES; one larger than that is not kept at all.
#define REGISTERS_HISTORY_BASE 0x110000U
#define REGISTERS_HISTORY_MAX 16
#define REGISTERS_HISTORY_BYTES MB(1)

typedef struct RegisterSlot {
    u32 name; // a code point
    Str *values;
    isize count;
} RegisterSlot;

typedef struct Registers {
    RegisterSlot slots[REGISTERS_MAX];
    isize len;
    // The text lives in one of two arenas. Writing a register leaves its
    // old contents behind as waste; when the waste outweighs what is in
    // use, everything live is copied to the other arena and this one is
    // emptied.
    Arena arena[2];
    i32 live;         // which of the two holds the text
    usize live_bytes; // how much of it is in use
    u64 history_pushes; // entries ever pushed; entry n is in the slot named base + n % max
    isize history_len;  // entries still held, at most REGISTERS_HISTORY_MAX
} Registers;

MUST_CHECK Status registers_init(Registers *r);
void registers_destroy(Registers *r);

// Replaces the contents of register `name` with copies of `values`, which
// may be the contents of another register, or of this one. With no values
// the register becomes empty. CX_ERR_OVERFLOW if REGISTERS_MAX different
// names are already in use.
MUST_CHECK Status registers_set(Registers *r, u32 name, const Str *values, isize count);

// The contents of register `name`; false, and nothing, if it is empty or
// has never been written. The values stay valid until the next
// registers_set.
bool registers_get(const Registers *r, u32 name, const Str **out_values, isize *out_count);

// Adds `values` to the history of yanks as its newest entry, forgetting the
// oldest as the bounds say. Text equal to the newest entry, empty text and
// text over REGISTERS_HISTORY_BYTES are not added, and that is not an
// error. The text is copied into the same arenas as the registers', which
// live as long as `r`.
MUST_CHECK Status registers_history_push(Registers *r, const Str *values, isize count);

// The history's entry `index`, 0 being the newest; false, and nothing, past
// the oldest. The values stay valid until the next registers_set or
// registers_history_push.
bool registers_history_get(const Registers *r, isize index, const Str **out_values,
                           isize *out_count);

// The first value of register `name`, or an empty string.
Str registers_first(const Registers *r, u32 name);

#endif
