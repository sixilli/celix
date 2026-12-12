#include "editor/diagnostics.h"

#include "test.h"

static Diagnostic said(isize from, isize to, DiagnosticSeverity severity, const char *message) {
    Diagnostic d = {.from = from,
                    .to = to,
                    .severity = severity,
                    .message = {(const u8 *)message, (isize)strlen(message)},
                    .source = S_INIT("t")};
    return d;
}

void test_diagnostics(void) {
    Diagnostics d = {0};
    Arena a;
    ChangeSet cs = {0};
    char text[16];

    CHECK(arena_init(&a, MB(1)) == CX_OK);
    // Nothing said: nothing found, nowhere.
    CHECK(diagnostics_at(&d, 0) == NULL && diagnostics_next(&d, 0, false) == NULL);
    CHECK(diagnostics_worst_in(&d, 0, 100) == DIAGNOSTIC_SEVERITY_COUNT);
    diagnostics_clear(&d); // harmless before anything is reserved

    // Given out of order, kept in order; places beyond the text pulled in;
    // the messages copied, so that what they came from may go.
    {
        Diagnostic items[4];
        strcpy(text, "gone soon");
        items[0] = said(20, 25, DIAGNOSTIC_WARNING, "w");
        items[1] = said(2, 4, DIAGNOSTIC_HINT, text);
        items[2] = said(3, 3, DIAGNOSTIC_ERROR, "e");  // about no text: at a place
        items[3] = said(90, 80, DIAGNOSTIC_INFO, "i"); // past the end, and backwards
        CHECK(diagnostics_set(&d, 0, items, 4, 50) == CX_OK);
        memset(text, 'x', sizeof text - 1);
    }
    CHECK(d.count == 4 && d.items[0].from == 2 && d.items[1].from == 3 && d.items[2].from == 20);
    CHECK(d.items[3].from == 50 && d.items[3].to == 50);
    CHECK(str_eq(d.items[0].message, S("gone soon")) && str_eq(d.items[0].source, S("t")));
    CHECK(d.by_severity[DIAGNOSTIC_ERROR] == 1 && d.by_severity[DIAGNOSTIC_WARNING] == 1);
    CHECK(d.by_severity[DIAGNOSTIC_INFO] == 1 && d.by_severity[DIAGNOSTIC_HINT] == 1);

    // At a place: the most severe of those touching it.
    CHECK(diagnostics_at(&d, 2)->severity == DIAGNOSTIC_HINT);
    CHECK(diagnostics_at(&d, 3)->severity == DIAGNOSTIC_ERROR); // the hint is there too
    CHECK(diagnostics_at(&d, 4) == NULL);                       // the hint ends before 4
    CHECK(diagnostics_at(&d, 24)->severity == DIAGNOSTIC_WARNING && diagnostics_at(&d, 25) == NULL);
    CHECK(diagnostics_at(&d, 50)->severity == DIAGNOSTIC_INFO);

    // Next and previous, going round the ends.
    CHECK(diagnostics_next(&d, 0, false)->from == 2);
    CHECK(diagnostics_next(&d, 2, false)->from == 3);
    CHECK(diagnostics_next(&d, 20, false)->from == 50);
    CHECK(diagnostics_next(&d, 50, false)->from == 2);
    CHECK(diagnostics_next(&d, 20, true)->from == 3);
    CHECK(diagnostics_next(&d, 2, true)->from == 50);

    // The worst on some lines: by where they start.
    CHECK(diagnostics_worst_in(&d, 0, 10) == DIAGNOSTIC_ERROR);
    CHECK(diagnostics_worst_in(&d, 10, 30) == DIAGNOSTIC_WARNING);
    CHECK(diagnostics_worst_in(&d, 4, 20) == DIAGNOSTIC_SEVERITY_COUNT);

    // Carried along with edits: text put in before moves them; text put in
    // at either end of a stretch is not taken into it; a stretch deleted
    // whole becomes a place.
    {
        TextEdit edits[3] = {{0, 0, S_INIT("AB")}, {20, 20, S_INIT("xyz")}, {25, 25, S_INIT("!")}};
        CHECK(changeset_from_edits(&a, 50, edits, 3, &cs) == CX_OK);
        diagnostics_map(&d, &cs);
        CHECK(d.items[0].from == 4 && d.items[0].to == 6);
        CHECK(d.items[1].from == 5 && d.items[1].to == 5);
        CHECK(d.items[2].from == 25 && d.items[2].to == 30);
        CHECK(d.items[3].from == 56 && d.items[3].to == 56);
    }
    {
        TextEdit cut = {24, 31, {0}}; // the warning and a little round it
        CHECK(changeset_from_edits(&a, 56, &cut, 1, &cs) == CX_OK);
        diagnostics_map(&d, &cs);
        CHECK(d.items[2].from == 24 && d.items[2].to == 24 && d.items[3].from == 49);
    }

    // Where to start looking for those that reach a place: after every
    // item that ends before it, however long the ones before are.
    {
        Diagnostic items[4] = {said(0, 1000, DIAGNOSTIC_HINT, "long"),
                               said(100, 110, DIAGNOSTIC_ERROR, "a"),
                               said(600, 610, DIAGNOSTIC_ERROR, "b"),
                               said(900, 905, DIAGNOSTIC_ERROR, "c")};
        CHECK(diagnostics_set(&d, 0, items, 4, 2000) == CX_OK);
        CHECK(diagnostics_first_reaching(&d, 0) == 0 && diagnostics_first_reaching(&d, 500) == 0);
        CHECK(diagnostics_first_reaching(&d, 1200) == 2);
        CHECK(diagnostics_first_reaching(&d, 1990) == 4);
        CHECK(diagnostics_set(&d, 0, items + 1, 3, 2000) == CX_OK);
        CHECK(diagnostics_first_reaching(&d, 500) == 1 && diagnostics_first_reaching(&d, 110) == 1);
        CHECK(diagnostics_first_reaching(&d, 109) == 0);
        CHECK(diagnostics_set(&d, 0, items, 4, 2000) == CX_OK);
        {
            TextEdit cut = {10, 910, {0}}; // the long one is now 100 bytes, the rest places
            CHECK(changeset_from_edits(&a, 2000, &cut, 1, &cs) == CX_OK);
            diagnostics_map(&d, &cs);
            CHECK(diagnostics_first_reaching(&d, 500) == 4);
        }
    }

    // A new list replaces the old of its owner; an empty one empties it.
    // Another owner's list is kept beside it, in order with it, until its own
    // replaces it.
    {
        Diagnostic one = said(1, 2, DIAGNOSTIC_ERROR, "one");
        Diagnostic other[2] = {said(0, 1, DIAGNOSTIC_WARNING, "a"),
                               said(5, 9, DIAGNOSTIC_HINT, "b")};
        CHECK(diagnostics_set(&d, 0, &one, 1, 10) == CX_OK && d.count == 1);
        CHECK(d.by_severity[DIAGNOSTIC_WARNING] == 0 && d.by_severity[DIAGNOSTIC_ERROR] == 1);
        CHECK(diagnostics_set(&d, 3, other, 2, 10) == CX_OK && d.count == 3);
        CHECK(d.items[0].owner == 3 && d.items[1].owner == 0 && str_eq(d.items[2].message, S("b")));
        CHECK(d.by_severity[DIAGNOSTIC_ERROR] == 1 && d.by_severity[DIAGNOSTIC_HINT] == 1);
        CHECK(diagnostics_set(&d, 0, &one, 1, 10) == CX_OK && d.count == 3 && d.longest == 4);
        CHECK(str_eq(d.items[1].message, S("one")) && str_eq(d.items[0].message, S("a")));
        CHECK(diagnostics_set(&d, 3, NULL, 0, 10) == CX_OK && d.count == 1 && d.longest == 1);
        CHECK(d.by_severity[DIAGNOSTIC_WARNING] == 0 && str_eq(d.items[0].message, S("one")));
        CHECK(diagnostics_set(&d, 0, NULL, 0, 10) == CX_OK && d.count == 0 && d.by_severity[0] == 0);
    }
    diagnostics_destroy(&d);
    diagnostics_destroy(&d); // harmless twice
    arena_destroy(&a);
}
