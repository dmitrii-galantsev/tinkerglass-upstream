#include <assert.h>
#include "../../../../mods/foxhunt/radio/fh_coord.h"

int select_fox(void) {
    uint64_t grant;
    int dir = fh_data();
    assert(dir >= 0);
    int rc = fh_select(dir, &grant);
    close(dir);
    return rc != 0;
}

void close_fox(uint64_t grant) {
    int dir = fh_data();
    assert(dir >= 0);
    fh_yield_orphan(dir, grant);
    close(dir);
}
