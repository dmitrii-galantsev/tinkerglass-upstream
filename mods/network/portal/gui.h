// SPDX-License-Identifier: AGPL-3.0-or-later
/* The network GUI's status and settings backend: the installed settings schema and the same
 * normalised, locked, atomic config files as the console and core.link, plus link, battery and
 * Screen Cast readings for the GUI. */
#ifndef TG_GUI_H
#define TG_GUI_H

#include <stddef.h>

#include "portal.h"

/* Appends the state fields except apps: version, battery, network, screencast. */
int gui_status_json(const portal_opts_t *o, char *buf, size_t cap, size_t *at);

/* GET /control/api/config: {"ok":true,"mods":[...]} with secret values and the PIN left out.
 * Hosted responses also omit the Network mod and all of its values. */
int gui_config_json(const portal_opts_t *o, char *buf, size_t cap, size_t *len, int hosted);

typedef struct {
    int status;
    char error[96];
    int reload_needed, reloading;
    int changed;
    char changed_keys[32][40];
} gui_cfg_result_t;

/* POST /control/api/config: mod, field keys and optional apply. With hosted (the hosted web app),
 * secret values, PINs, the Network mod's own settings and reload requests are refused. */
void gui_config_set(const portal_opts_t *o, const char *body, size_t len, int hosted, gui_cfg_result_t *res);

/* 1 when the installed menu has a non-hidden entry of that mod. */
int gui_menu_has_mod(const portal_opts_t *o, const char *mod);

/* The configured Screen Cast HTTP port, or the contract default. */
int gui_screencast_http_port(const portal_opts_t *o);

#endif
