# Changelog

What each version of the mod SDK and of the core modules adds, so a mod can require it in its
manifest's `sdk` and `requires` ([docs/mods.md](docs/mods.md)). Newest first.

## Unreleased

### SDK 1.2.0

- Contract keys for several Screen Cast viewers, a bridge HTTP stream and the Network mod's captive
  portal: the `screencast_net` caps (`viewers_max`, `nv12_viewers_max`, `client_slots` now 8,
  `viewer_lag_ms`, `linger_ms`, `mem_floor_mb`, `http_port`, `http_head_bytes`, `http_head_ms`),
  `files.screencast_req` and `files.portal_entry`, `limits.screencast_viewer_bytes`, the
  `network.portal_*` values and `wifi.portal_names`.
- `client_slots` 4 → 8: the bridge keeps that many connections with a thread so a refusal can still
  be answered while the network viewers watch.

### SDK 1.1.0

- [tg_request.h](device/sdk/tg_request.h): launch requests, one file each.
- [tg_status.h](device/sdk/tg_status.h): a mod's status file.
- Manifest: the `home` block, and `kind` and `state` on a `menu` entry.
- UI toolkit: console panes, icons and the mono font.
- Removed from the UI toolkit: `tg_ui_list`, `tg_ui_note` and `TG_ITEM_LINK` (now `TG_ITEM_SUBMENU`). A
  mod that used them builds again only after porting; mods already built keep working.
- Mod release archives built with an older SDK of the same major are accepted.

### core.settings 1.3.0

- The console: Home with rows, cards and pills from `home`; Apps with `app`, `toggle`, `action` and
  `hidden` entries; Logs.

### core.menu 1.1.0

- Launch requests through tg_request.h: several at once, none replacing another.
- The More menu lists only core entries.

### core.display 1.1.0

- Status pills next to DJI's readouts, from `home.pills`, and the `status_icons` setting.

### core.link 1.1.1

- `Launch` writes its request through tg_request.h.
