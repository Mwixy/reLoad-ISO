<p align="center">
  <img src="docs/assets/logo.png" alt="reLoad ISO logo" width="96" height="96">
</p>

<h1 align="center">reLoad ISO</h1>

<p align="center">Install Windows or Linux from your own drive, no USB stick needed. reLoad ISO writes your ISO to an 8 GB partition with the <a href="https://github.com/pbatard/rufus">Rufus</a> engine and boots it.</p>

<p align="center">
  <a href="src"><img src="https://img.shields.io/badge/Built_with-C%2B%2B%20%2F%20Win32-3b82f6" alt="Built with C++ / Win32"></a>
  <a href="https://github.com/pbatard/rufus"><img src="https://img.shields.io/badge/Powered_by-Rufus_4.17-8b5cf6" alt="Powered by Rufus 4.17"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-111114" alt="GPL-3.0 license"></a>
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0078d4" alt="Windows 10 | 11 x64">
</p>

<p align="center">
  <a href="../../releases/latest"><strong>⬇ Download the latest release</strong></a>
  · one portable <code>.exe</code>, no installer, works offline
</p>

<p align="center">
  <img src="docs/assets/screenshot.png" alt="reLoad ISO main window" width="440">
</p>

## How it works

1. **Create** takes exactly 8 GB from a drive you pick (C:, D:, …) and makes a FAT32 partition named `RELOADISO`.
2. **Select** a Windows or Linux ISO, or drop it on the window, and press **START**. The Rufus engine writes it.
3. **Restart into ISO.** Your PC boots the image once; Windows stays the default afterwards.
4. Install your OS, then click **Remove** to delete the partition and get the space back.

## Install

Download `reLoadISO-x.y.z-x64.exe` from the [releases page](../../releases) and run it. It asks for administrator
rights, because it manages partitions. Check the file against `SHA256SUMS.txt` if you like:

```powershell
Get-FileHash .\reLoadISO-1.0.0-x64.exe -Algorithm SHA256
```

Windows SmartScreen may warn because the exe isn't code-signed: **More info → Run anyway**.

## Features

### Rufus engine inside
- Rufus' own ISO extraction with **libcdio** (ISO9660, UDF, Joliet, Rock Ridge); no Windows ISO mounting needed
- **Boot config patching**: GRUB / Syslinux / BSD configs are rewritten from the ISO's label to `RELOADISO`, so Linux ISOs that look for their own disk label (Fedora, Arch, …) still boot
- **wimlib** splits a Windows `install.wim` over 4 GB for FAT32
- **Secure Boot analysis** of every UEFI bootloader: signer, plus DBX / SBAT / SVN revocation checks, using Rufus' embedded databases
- Rufus' DLL delay-loading against side-loading attacks

### Windows setup options
<img src="docs/assets/windows-options.png" alt="Windows setup options dialog" width="420" align="right">

Rufus' "Customize Windows installation" options, applied by patching `boot.wim`:

- Remove the 4 GB+ RAM, Secure Boot and TPM 2.0 requirement
- Remove the online Microsoft account requirement
- Create a local account with your user name
- Copy this PC's regional settings
- Skip the data collection questions
- Disable automatic BitLocker device encryption

The Windows 11 24H2 in-place upgrade wrapper (`setup.exe`) is built from Rufus' source, not taken prebuilt.

<br clear="right">

### Partition and boot
- Choose which drive the 8 GB comes from; drives that can't be used are greyed out with the reason
- One-time UEFI boot entry (BootNext), so Windows stays the default
- **Restart into ISO** button: no boot menus to dig through
- If the shrink is blocked by the NTFS change journal, it offers to clear it (`fsutil usn deletejournal`, deletes history only, not files)
- **Remove** deletes only its own partition and boot entry, and gives the space back when it's adjacent
- Optional byte-by-byte verification after writing

### Interface
- Native Win32: dark, fixed-size, per-monitor DPI aware window
- Drag-and-drop ISOs, live progress with speed and ETA, taskbar progress
- Rufus' own analysis and write log, shown live in the app

## Safety

reLoad ISO can **only** touch the one 8 GB partition it created.

- **One gatekeeper.** Before every format, write or delete, [`VerifyTarget()`](src/guard.cpp) asks the disk driver about the target and refuses unless *all* of these match what was recorded at creation: the GPT partition GUID, disk, byte offset, exact length (8 GiB), basic-data type (never EFI / MSR / Recovery), single extent, and no overlap with Windows or the source drive.
- **Rufus is sandboxed.** Rufus' whole-disk code (`format.c`, `drive.c`) isn't compiled in. In [`rufus_bridge.c`](src/rufus_bridge.c), every engine function that would open a disk (`FormatPartition`, `GetPhysicalName`, `GetLogicalHandle`, …) is a hard refusal, so the engine can only write files into the verified partition.
- **Verified drive letters.** The temporary letter given to the engine is checked to map back to the verified volume, re-checked right before extraction, and removed afterwards.
- **No scripts.** Partitions are created and deleted through the Windows Storage API by exact position, with no diskpart scripts.
- **Locks itself.** If the partition is changed by something else, the app refuses to write and only offers "Forget", which never touches a disk.

## Requirements

- Windows 10 / 11 **x64**, booted in **UEFI** mode from a **GPT** disk
- At least **13 GB free** on the drive you take the space from
- An ISO with an x64 UEFI bootloader that fits in 8 GB (Windows 10/11, Ubuntu and most modern Linux ISOs)

> [!WARNING]
> - **During Windows Setup, don't delete or format the `RELOADISO` partition.** Setup is reading from it.
> - **BitLocker:** have your recovery key ready before shrinking an encrypted drive.
> - Back up important data before changing partitions.

### Known limits
- Images Rufus can only write in **DD (raw) mode** can't be used inside a partition and are refused
- Legacy BIOS boot isn't supported
- If an OS installer puts its own partitions next to the reLoad partition, **Remove** leaves the 8 GB as unallocated space instead of merging it back

## Build from source

Requirements: [MinGW-w64 GCC](https://winlibs.com) (`winget install BrechtSanders.WinLibs.POSIX.UCRT`) and
[Git for Windows](https://git-scm.com), whose `bash` compiles the Rufus engine.

```powershell
.\build.cmd
```

The output is `reLoadISO.exe`. `tools/build-rufus.sh` compiles Rufus' libraries (libcdio, wimlib, bled, ms-sys,
syslinux) and engine with Rufus' own flags; `build.cmd` compiles reLoad ISO and links everything into one exe.
To build under another name: `$env:OUTEXE="other.exe"; .\build.cmd`.

| Path | Contents |
|---|---|
| [`src/`](src) | reLoad ISO: UI, partition guard, Storage API, writer, boot entry, Rufus bridge |
| [`rufus-master/`](rufus-master) | Rufus 4.17 source (unmodified engine) |
| [`res/`](res) | Icon, manifest, version info, Rufus resource table |
| [`tools/`](tools) | Rufus engine build script, icon generator |

## Support Me
https://ko-fi.com/mwixys

## Credits and license

reLoad ISO is powered by the [Rufus](https://github.com/pbatard/rufus) engine, © Pete Batard and contributors.
It isn't affiliated with or endorsed by the Rufus project.

Licensed under the [GNU GPL v3 or later](LICENSE), the same license as Rufus. Rufus and its bundled libraries
keep their own copyright and license notices in [`rufus-master/`](rufus-master).

This software changes disk partitions. It's provided without warranty; use it at your own risk.
