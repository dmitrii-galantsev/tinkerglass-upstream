# Radio Manager

This optional dependency has no preload or background service. Analog FPV and Fox Hunt call its executable synchronously under their own supervisor's exclusive radio lease. Only the supervisor may confirm recovery and yield the foreground. The manager never clears a marker or changes the journal.

`load` and Analog's `quiet` require a live selected owner with no handoff, drain or recovery in progress. `restore` accepts all three conditions but still requires the live same-boot session, matching owner and obligations, inherited locked descriptor and current client safety sample. The Analog guard contains the grant, sample time in boot milliseconds and safe bit; a separate flying marker vetoes it. Fox Hunt publishes connection, motor and boot state in its guard.

## What a successful restore means

The manager checks USB before and after stopping the SDR agent. If a failed load left no device, both scans must still find a readable topology with a root hub. An ambiguous or unreadable scan is not evidence of absence. After resetting the chip, the manager requires a **fresh boot-ROM device while the agent is stopped**. Only then does it start DJI's agent. A rejected start request gets one retry only if the same ROM is still present, the agent is still stopped and the safety checks still pass.

The supported Goggles 3 receiver changes USB buses with speed. The ROM and optional intermediate bootloader belong on the boot port in `contract.json`; the configured runtime belongs on its SuperSpeed companion. A device number identifies a generation only within its own bus. A runtime seen before reset must have a different number afterward. During enumeration the manager waits for incomplete attributes and configuration, but rejects competing receivers, wrong ports and out-of-order stages. Neither absence nor a partial scan satisfies a transition. The configured runtime and running agent must then remain stable. Analog also requires a successful remote agent start request and running readback.

This is evidence of a local restart, not firmware attestation or proof of pairing. The previous RAM hook's USB generation must be gone. The manager does not claim a DJI interface, send a hook ping to stock firmware, or interpret a timeout or busy interface as a negative response. An unknown generation, failed readback or stale guard leaves recovery unconfirmed. Do not fly until you have checked the stock links.

## Recovery after a reboot

`reconcile` is a passive observation for tgd, not a reset path. It accepts only a drained admission gate with an owner from a different boot, that owner's original lease and obligations, the exclusively held radio lock and no active authority or pending journal. It checks the journal and lock before and after observing the configured runtime and running agents. It does not need the old UI guard, send commands, start services, touch USB interfaces, or clear recovery state. Only tgd can resolve the journal after checking the rest of the installation. Success does not authorize a flight or launch an app.

## On hardware

On Goggles 3 (01.00.1600, disconnected bench) `c38a28be` passed passive reconciliation after a power cycle, a local return after a Fox Hunt Phase log, and handoffs both ways between Fox Hunt and Analog FPV with a confirmed local return each time. Every reset showed the boot ROM and bootloader on USB `1-1` (`rm_usb.boot_port`), then the runtime on `2-1` (`rm_usb.runtime_port`). Not tested: a cold boot of this release, any DJI air link (video, remote, pairing), Analog FPV's exit through DJI's aircraft selection. See [the hardware record](../../docs/safety.md) for the failed earlier trial. Verify stock links with the aircraft before flight.

## Source The receive images and transport are from the Analog FPV sources; see `view/LICENSE.OpenDJI`.
