// SPDX-License-Identifier: AGPL-3.0-or-later
/* The links the modes bring up. A USB Ethernet link (the goggles as a CDC NCM device) is not here yet: it
 * would add a mode (usb), its config keys, and an entry whose up adds the NCM function to the USB gadget
 * and addresses its interface, whose down removes it, and whose alive checks the function is still bound.
 * The state file, the CLI and the holder stay as they are (README "Links"). */
#include "net_internal.h"

static const net_link_t WIFI = { "wifi", wifi_up, wifi_down, wifi_alive };

const net_link_t *link_of(net_mode_t mode) {
    switch (mode) {
    case NET_AP:
    case NET_JOIN:
        return &WIFI;
    default:
        return NULL;
    }
}

void links_down(void) { WIFI.down(); }
