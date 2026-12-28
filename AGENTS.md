# Agent instructions

This repository owns sheng board configuration, peripherals, firmware
selection, partition layout, power policy, and packaging. Shared SM8550
resources and operations belong to `UniXNU-sm8550-common`. The documentation
site, component catalog, and common build tools belong to `UniXNU`.

Read the following before editing:

| Task | Required reading |
| --- | --- |
| Every port | [Porting](https://unixnu.com/porting/), [repository format](https://unixnu.com/porting/device-repository), [component catalog](https://unixnu.com/reference/components) |
| Hardware | [Device trees](https://unixnu.com/porting/device-tree), [matching](https://unixnu.com/drivers/device-tree-matching), selected SoC README and DTSI |
| Components | Selected component README, catalog metadata, build interface, relevant source |
| Kernel | Selected OS profile, XNU source, [patch reference](https://unixnu.com/xnu/source-and-patches), ordered patch series |
| Images | [Prelink](https://unixnu.com/concepts/prelink), [payload](https://unixnu.com/concepts/payload), [UEFI firmware](https://unixnu.com/porting/uefi-firmware) |
| Verification | [Building](https://unixnu.com/building), [bring-up](https://unixnu.com/porting/bring-up) |
| Migration | [Migration guide](https://unixnu.com/porting/migration) |

Search UniXNU's `components.toml` and read existing implementations before
adding a capability. Select components by interface, hardware scope, OS
ABI, and board dependencies. Use canonical component names in sources,
paths, build commands, and dependencies. Preserve source filenames,
runtime classes, bundle IDs, plugin filenames, symbols, and protocol IDs.

Use `dts/sheng.dts` for board hardware and include the selected SoC DTSI.
Keep GPU votes and signed ZAP firmware inputs with the board. Inspect
`local.toml` and CLI overrides before changing source pins.

Run from the UniXNU checkout:

```sh
./unixnu defconfig sheng_defconfig --device ../UniXNU-sheng
./unixnu status --device ../UniXNU-sheng --json
./unixnu tree --device ../UniXNU-sheng
./unixnu build kernel --device ../UniXNU-sheng
```

Use the README for firmware and payload inputs. Run existing checks
relevant to the change. Report commands, outputs, missing inputs, and
hardware observations separately. Record device boot, storage, display,
input, and GPU checkpoints.

Update relevant English and Chinese site pages in UniXNU. Write concise
English for this repository. Describe current behavior with direct
statements and ordinary punctuation.

## Porting record

## Device Boot & Flashing Safety Rules (Mandatory)

- **Never use `fastboot boot`** for UniXNU/UEFI images; **only boot UniXNU/UEFI by flashing `boot_b`**.
- **Exception for `fastboot-boot-only` Linux images**: `fastboot-boot-only` Linux 镜像（如 `linux-log.img`）可通过 `fastboot boot` 启动，且**严禁**刷入 `boot_b`（ABL 会叠加 `vendor_boot_b`/`dtbo_b`，导致主线 USB gadget 与自动退回 fastboot 失效）。常规读取上一轮 XNU `BootLog` 仍优先通过 UEFI `ShengUsbLogDxe`。
- **Never touch `dtbo_b`** (do not flash, erase, or modify `dtbo_b`).
- **Never flash, erase, or modify any partition or content on `slot_a`** (all `*_a` partitions must remain completely untouched).

Read the device's `porting.toml` and the
[record guide](https://unixnu.com/porting/records) before implementation.
For storage, also read the [UFS guide](https://unixnu.com/porting/ufs).
Update each affected area's findings or evidence with its code change.
The documentation site renders this same record. Follow its schema and
completion levels for both maintainer and agent work.

## Documentation & Tracking Update Rules (Mandatory)

- **Every time code is modified**, update all four of the following in the same task (plus any affected submodule `README.md`):
  - `README.md` (and `README.zh-CN.md` when status/behavior changes)
  - `porting.toml` (update the affected area's `findings` / `evidence`; validate with `tomllib`)
  - `TRACKING.md` (record known issues, pending-verification fixes, TODOs, and move verified items to completed with evidence)
  - `tools/unattended-console/features.toml` (register any new/changed `sysctl`, host check, build action, or shell preset; validate with `python3 scripts/check-console-sync.py`)

## Local Build Arguments (Mandatory)

- When running `./unixnu payload`, `./unixnu bootimg`, or `./unixnu kernel` locally for `sheng` iPadOS 27.3.1 (`24C101`), always pass:
  - `--uefi /Users/chenjin1494/Documents/UniXNU/uefi-sheng`
  - `--ipsw /Users/chenjin1494/Documents/UniXNU/iPad17,1,iPad17,2,iPad17,3,iPad17,4_27.3.1_24C101_Restore.ipsw`
  - `--os ipados-27.3.1-24C101`
  - `--unique-chip-id 00000001` (for `payload`)
  - For `payload`, reuse clean base inputs `runtime/gpuaddon.bin` and `runtime/owner-trust.bundle` (never pass an already-merged `firmware-stage-video-firmware-addon.bin` or `bluetooth-owner-trust.bundle` back into `--gpu-addon` / `--owner-trust-cache`).
