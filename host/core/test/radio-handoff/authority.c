#include <assert.h>
#include <poll.h>
#include "../../../../device/runtime/tgd/session.c"

void serve_authority(int gate) {
    assert(!radio_start(1));
    assert(write(gate, "R", 1) == 1);
    struct pollfd p = { .fd = gate, .events = POLLIN };
    while (!poll(&p, 1, TG_LIMIT_RADIO_POLL_MS)) assert(!radio_beat());
    char c;
    assert(read(gate, &c, 1) == 1 && c == 'D');
    assert(tgd_radio_drain() < 0 && errno == ETIMEDOUT);
    radio_revoke();
}
