// SPDX-License-Identifier: GPL-3.0-or-later
//
// C bridge between reLoad ISO and the Rufus engine (https://github.com/pbatard/rufus).
// Rufus' image code (ISO/UDF extraction via libcdio, config patching, WIM splitting
// via wimlib, Secure Boot revocation checks, Windows User Experience customization)
// runs unmodified; reLoad ISO only hands it an already-verified target folder.
#pragma once
#include <windows.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Windows User Experience flags (identical values to Rufus' UNATTEND_* in rufus.h)
#define RL_WUE_BYPASS_TPM_SB_RAM   0x00001  // Remove TPM 2.0 / Secure Boot / 4GB+ RAM requirement
#define RL_WUE_NO_ONLINE_ACCOUNT   0x00004  // Remove the requirement for an online Microsoft account
#define RL_WUE_NO_DATA_COLLECTION  0x00008  // Decline data collection questions
#define RL_WUE_DUPLICATE_LOCALE    0x00020  // Use this PC's regional settings
#define RL_WUE_SET_USER            0x00040  // Create a local account with this user name
#define RL_WUE_DISABLE_BITLOCKER   0x00080  // Disable automatic BitLocker device encryption

typedef void (*RlProgressFn)(int op, double fraction);   // fraction < 0 = indeterminate

typedef struct {
    char label[192];                 // UTF-8 ISO volume label
    uint64_t image_size;
    int is_iso;                      // Rufus can use "ISO mode" (file extraction)
    int dd_only;                     // Rufus would force DD mode: cannot live in a partition
    int efi;                         // has any UEFI bootloader
    int efi_x64;                     // has an x86_64 UEFI bootloader
    int windows;                     // Windows installer
    int win_major, win_build;
    int wim_split;                   // install.wim > 4 GB, Rufus will split it for FAT32
    int big_file_unsupported;        // a >4GB file Rufus cannot split (not FAT32 compatible)
    int has_grub2, has_syslinux;
    int sb_signed;                   // a bootloader is Secure Boot signed (Microsoft UEFI CA)
    int sb_revoked;                  // a bootloader is revoked (DBX/SBAT/SVN): won't boot with Secure Boot on
    int arch;                        // Rufus arch id for the Windows image (for unattend.xml)
    char kind[64];                   // human readable kind
} RlImageInfo;

int  rl_init(HINSTANCE inst, HWND log_edit, RlProgressFn progress);
int  rl_scan(const wchar_t* iso, RlImageInfo* out);          // Rufus image analysis
int  rl_extract(const wchar_t* iso, char drive_letter);      // Rufus ExtractISO into "<L>:"
int  rl_customize(char drive_letter, int flags, const char* username_utf8); // Rufus WUE
void rl_cancel(void);
int  rl_cancelled(void);

#ifdef __cplusplus
}
#endif
