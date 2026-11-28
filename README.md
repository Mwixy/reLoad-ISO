# reLoad ISO

Install an OS from your own drive, no USB stick needed.

reLoad ISO takes exactly **8 GB** from a drive you pick (C:, D:, … any fixed NTFS drive on a GPT disk), turns it
into a FAT32 partition labelled `RELOADISO`, writes an ISO to it with the **Rufus engine**, and adds a one-time
UEFI boot entry. Restart, and your PC boots the ISO (Windows Setup, a Linux installer, …) from the internal disk.

It's a native C++/Win32 app plus Rufus' C engine, compiled into one ~2.8 MB `.exe`. There's no runtime, and no
Python, JS, .NET or web view. The window has a fixed size, a dark UI, is DPI-aware, supports drag-and-drop, and
shows progress on the taskbar.

## The Rufus engine inside

reLoad ISO compiles the [Rufus](https://github.com/pbatard/rufus) 4.17 source in `rufus-master/` (GPL-3.0,
© Pete Batard) and runs its image code unmodified:

| Rufus part | What it does in reLoad ISO |
|---|---|
| `iso.c` + **libcdio** (ISO9660/UDF/Joliet/Rock Ridge) | Analyses the ISO (GRUB/Shim/Syslinux versions, bootloaders, Windows install images) and extracts it file by file, without relying on Windows' ISO mounting |
| `iso.c` config patching | Rewrites GRUB/Syslinux/BSD configs from the ISO label to `RELOADISO`, so Linux ISOs that search for their own volume label (Fedora, Arch, …) still boot |
| **wimlib** (`vhd.c`) | Splits a `>4 GB` `install.wim` for FAT32 |
| `hash.c`/`pki.c` + DBX databases | Secure Boot check of every UEFI bootloader: signer, DBX/SBAT/SVN revocation |
| `wue.c` | Rufus' "Customize Windows installation" options: no TPM/Secure Boot/RAM check, no online account, local account, regional settings, no data collection, no automatic BitLocker. It patches `boot.wim` and adds `unattend.xml` and the 24H2 `setup.exe` wrapper (built from `res/setup/setup.c`) |
| Rufus' DLL delay-loading | Side-loading prone system DLLs are delay-loaded, as in Rufus |

**Not included:** Rufus' `format.c`/`drive.c`, which repartition and format *whole physical drives*. reLoad ISO
replaces them with its own guarded partition code. [src/rufus_bridge.c](src/rufus_bridge.c) supplies the
symbols the engine expects, and every Rufus function that would address a disk (`FormatPartition`,
`GetPhysicalName`, `GetLogicalHandle`, `AltMountVolume`, …) is a hard refusal. The engine can only write files
under the one drive letter reLoad ISO gives it, after reLoad ISO has verified that letter is its own partition.

## How a write works

| Step | Who | What happens |
|---|---|---|
| Create | reLoad ISO | Shrinks the chosen drive by exactly 8 GiB (Storage Management API) and creates an 8 GiB GPT basic-data partition there |
| Analyse | Rufus | `ExtractISO` scan, ISOHybrid check, bootloader + Secure Boot analysis |
| Format | reLoad ISO | Quick FAT32 format, label `RELOADISO`, after the safety check |
| Extract | Rufus | `ExtractISO` into a temporary drive letter that has been verified to map to the reLoad partition |
| Customize | Rufus | Windows only, the options you ticked (`CreateUnattendXml` + `ApplyWindowsCustomization`) |
| Verify | reLoad ISO | Byte compare against the ISO. Files Rufus deliberately changed (patched configs, split WIM, customization) are listed, not failed |
| Boot | reLoad ISO | "reLoad ISO" UEFI entry → `\EFI\BOOT\BOOTX64.EFI`, set as one-time **BootNext** |
| Remove | reLoad ISO | Deletes only the verified partition, removes the boot entry, gives the space back to the source drive |

## Safety model: it can only touch its own 8 GB partition

* **One gatekeeper.** Every format, write and delete first calls `VerifyTarget()` ([src/guard.cpp](src/guard.cpp)).
  It asks the disk driver (IOCTLs, not names or drive letters) and refuses unless *all* of these match what was
  recorded when reLoad ISO created the partition: GPT unique partition GUID, disk number, byte offset, exact
  length, a size of 8 GiB ±16 MiB, the basic-data type (never EFI/MSR/Recovery), a single simple extent, the
  disk it was created on, not the Windows volume or the source drive, and no overlap with either.
  Writes also require FAT32 + label `RELOADISO`.
* **Rufus is sandboxed to that partition.** See above: the engine's disk functions are refusals.
* **Drive letters are verified.** The temporary letter given to Rufus/bcdedit is checked to map back to the
  verified volume, re-verified right before extraction, and removed afterwards.
* **Exact addressing.** Partitions are created and deleted by `(disk, offset)` and checked against the GPT GUID.
  No diskpart scripts are generated.
* **The record lives in `HKLM\SOFTWARE\reLoadISO`**, which only administrators can write. If the partition is
  changed outside the app, reLoad ISO **locks itself** and only offers "Forget", which never touches a disk.
* **Process hardening.** DLLs load from System32 only, prone DLLs are delay-loaded, child processes are
  started by absolute System32 path, and the build uses ASLR/DEP/high-entropy VA plus a stack protector.
* **Works offline.** Rufus' network downloads are disabled; the embedded DBX/SBAT data is used.

## Requirements and limits

* Windows 10/11 x64, booted in **UEFI** mode from a **GPT** disk.
* At least 13 GB free on the chosen drive. If the shrink is blocked by the NTFS change journal, the app
  offers to run `fsutil usn deletejournal /d X:` (history only, no files).
* The image needs an x64 UEFI bootloader and must fit in 8 GB. Images Rufus would only write in **DD mode**
  can't live inside a partition and are refused. UEFI only, no legacy BIOS boot.
* **BitLocker:** keep your recovery key at hand before shrinking an encrypted drive.
* **When installing Windows, don't delete or format `RELOADISO`** in Setup's disk list; Setup is reading from it.
* If the firmware ignores BootNext, use your PC's boot menu (F12/F8/F11/Esc) and pick "reLoad ISO".

## Building

Requires MinGW-w64 GCC (for example `winget install BrechtSanders.WinLibs.POSIX.UCRT`) and Git for Windows
(its `bash` runs `tools/build-rufus.sh`, which compiles the Rufus engine with Rufus' own flags).

```
build.cmd
```

Output: `reLoadISO.exe` (asks for administrator rights at launch). `set OUTEXE=other.exe` builds under another name.

## License

GNU GPL v3 or later, the same as Rufus. See [LICENSE](LICENSE) and `rufus-master/LICENSE.txt`.
