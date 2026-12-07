# Template (`template`)

The smallest useful tinkerglass mod; copy it to start a new one.
Set `platforms` in `mod.json` to the DJI platforms the mod supports, each with a SemVer range of firmware versions.

```sh
cp -r mods/template mods/my_mod        # then set "id" in mod.json and TG_MOD("my_mod")
./tg dev build                             # includes local mods regardless of maturity
./tg dev push my_mod                       # RAM install on the goggles, gone after a reboot
./tg logs -f --mod my_mod
```

Rules for code that runs inside `dji_glasses` are in [docs/mods.md](../../docs/mods.md).
