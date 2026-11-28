/*
 * reLoad ISO - Rufus engine bridge
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Provides the globals and UI hooks that Rufus' engine files (iso.c, wue.c, vhd.c,
 * hash.c, ...) normally get from rufus.c / ui.c / drive.c / format.c, so that the
 * engine can run inside reLoad ISO. Parts adapted from Rufus (rufus.c: ImageScanThread,
 * GetBootladerInfo, MachineToArch), Copyright (C) Pete Batard, GPL-3.0.
 *
 * SAFETY: every Rufus function that would address a physical drive or a partition
 * (FormatPartition, GetPhysicalName, GetLogicalHandle, AltMountVolume, AnalyzeMBR, ...)
 * is implemented here as a hard refusal. The engine can therefore only ever write
 * files under the drive letter reLoad ISO passes in, which reLoad ISO has verified
 * to be its own 8 GB partition.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rufus.h"
#include "ui.h"
#include "vhd.h"
#include "drive.h"
#include "missing.h"
#include "resource.h"
#include "msapi_utf8.h"
#include "localization.h"
#include "cregex.h"
#include "wue.h"
#include "file.h"
#include "br.h"

#include "../../src/rufus_bridge.h"

/* ---------------------------------------------------------------- globals Rufus expects */
DWORD ErrorStatus = 0, LastWriteError = 0;
HWND hMainDialog = NULL, hDeviceList = NULL, hFileSystem = NULL, hLog = NULL, hProgress = NULL;
HINSTANCE hMainInstance = NULL;
char *image_path = NULL, *ini_file = NULL, *save_image_type = NULL;
char app_data_dir[MAX_PATH], sysnative_dir[MAX_PATH], temp_dir[MAX_PATH], system_dir[MAX_PATH], app_dir[MAX_PATH];
int force_update = 0, fs_type = FS_FAT32, boot_type = BT_IMAGE, default_thread_priority = THREAD_PRIORITY_NORMAL;
int partition_index[PI_MAX] = { 0 };
uint64_t persistence_size = 0;
uint16_t embedded_sl_version[2] = { 0, 0 };
char embedded_sl_version_str[2][12] = { "", "" };
BOOL large_drive = FALSE, usb_debug = FALSE, op_in_progress = FALSE, right_to_left_mode = FALSE;
BOOL use_own_c32[NB_OLD_C32] = { FALSE };
BOOL is_darkmode_enabled = TRUE, enable_ntfs_compression = FALSE, expert_mode = FALSE;
BOOL has_ffu_support = FALSE, ignore_boot_marker = FALSE, preserve_timestamps = FALSE, bcdboot_supports_ex = FALSE;
HANDLE format_thread = NULL;
RUFUS_DRIVE_INFO SelectedDrive = { 0 };
RUFUS_DRIVE rufus_drive[MAX_DRIVES] = { 0 };
RUFUS_UPDATE update = { 0 };
thumbprint_list_t *sb_active_certs = NULL, *sb_revoked_certs = NULL;
sbat_entry_t* sbat_entries = NULL;
char *sbat_level_txt = NULL, *sb_active_txt = NULL, *sb_revoked_txt = NULL;
OPENED_LIBRARIES_VARS;

static RlProgressFn g_progress = NULL;
static BOOL g_ready = FALSE;	// Rufus' message table loaded (the engine must not run without it)
extern char *unattend_xml_path, unattend_username[MAX_USERNAME_LENGTH];	// wue.c

/* ---------------------------------------------------------------- progress/UI hooks */
void InitProgress(BOOL bOnlyFormat) { (void)bOnlyFormat; }

void UpdateProgress(int op, float percent)
{
	if (g_progress && op >= 0)
		g_progress(op, percent < 0 ? -1.0 : percent / 100.0);
}

void _UpdateProgressWithInfo(int op, int msg, uint64_t processed, uint64_t total, BOOL force)
{
	static DWORD last = 0;
	DWORD now = GetTickCount();
	(void)msg;
	if (!g_progress || op < 0 || total == 0)
		return;
	if (!force && processed < total && now - last < 80)
		return;
	last = now;
	g_progress(op, (double)processed / (double)total);
}

void EnableControls(BOOL enable, BOOL remove_checkboxes) { (void)enable; (void)remove_checkboxes; }
void CenterDialog(HWND hDlg, HWND hParent) { (void)hDlg; (void)hParent; }
void ResizeButtonHeight(HWND hDlg, int id) { (void)hDlg; (void)id; }
void ResizeMoveCtrl(HWND hDlg, HWND hCtrl, int dx, int dy, int dw, int dh, float scale)
{ (void)hDlg; (void)hCtrl; (void)dx; (void)dy; (void)dw; (void)dh; (void)scale; }
void SetDarkModeForChild(HWND hParent) { (void)hParent; }
void SetDarkTitleBar(HWND hWnd) { (void)hWnd; }
void SubclassCtlColor(HWND hWnd) { (void)hWnd; }
INT_PTR MyDialogBox(HINSTANCE hInstance, int Dialog_ID, HWND hWndParent, DLGPROC lpDialogFunc)
{ (void)hInstance; (void)Dialog_ID; (void)hWndParent; (void)lpDialogFunc; return -1; }
char* FileDialog(BOOL save, char* path, const ext_t* ext, UINT* selected_ext)
{ (void)save; (void)path; (void)ext; (void)selected_ext; return NULL; }

// Rufus' engine prompts are answered conservatively ("No") and logged.
int NotificationEx(int type, const char* dont_display_setting, const notification_info* more_info,
	const char* title, const char* format, ...)
{
	char buf[1024];
	va_list args;
	(void)dont_display_setting; (void)more_info;
	va_start(args, format);
	vsnprintf(buf, sizeof(buf), format, args);
	va_end(args);
	buf[sizeof(buf) - 1] = 0;
	uprintf("[Rufus] %s: %s", title ? title : "", buf);
	return ((type & 0x0F) == MB_YESNO || (type & 0x0F) == MB_YESNOCANCEL) ? IDNO : IDOK;
}

int SelectionDialog(char* title, char* message, selection_dialog_options_t* options)
{
	(void)title; (void)message; (void)options;
	return 1;	// first entry
}

/* ---------------------------------------------------------------- no network */
uint64_t DownloadToFileOrBufferEx(const char* url, const char* file, const char* user_agent,
	BYTE** buffer, HWND hProgressDialog, BOOL bTaskBarProgress)
{
	(void)file; (void)user_agent; (void)buffer; (void)hProgressDialog; (void)bTaskBarProgress;
	uprintf("Note: network download of '%s' skipped (reLoad ISO works offline)", url ? url : "");
	return 0;
}

BOOL UseLocalDbx(int arch) { (void)arch; return FALSE; }	// use the DBX embedded in this exe

/* ---------------------------------------------------------------- disk access: REFUSED */
#define REFUSE(name) uprintf("reLoad ISO: refused Rufus disk operation %s()", name)
char* GetPhysicalName(DWORD DriveIndex) { (void)DriveIndex; REFUSE("GetPhysicalName"); return NULL; }
HANDLE GetLogicalHandle(DWORD DriveIndex, uint64_t PartitionOffset, BOOL bLockDrive, BOOL bWriteAccess, BOOL bWriteShare)
{ (void)DriveIndex; (void)PartitionOffset; (void)bLockDrive; (void)bWriteAccess; (void)bWriteShare;
  REFUSE("GetLogicalHandle"); return INVALID_HANDLE_VALUE; }
char* AltMountVolume(DWORD DriveIndex, uint64_t PartitionOffset, BOOL bSilent)
{ (void)DriveIndex; (void)PartitionOffset; (void)bSilent; REFUSE("AltMountVolume"); return NULL; }
BOOL AltUnmountVolume(const char* drive_name, BOOL bSilent) { (void)drive_name; (void)bSilent; return FALSE; }
// Read-only boot marker check. Allowed ONLY on regular files (Rufus uses it on the image
// file to detect ISOHybrids); refused for disk/volume handles.
BOOL AnalyzeMBR(HANDLE hPhysicalDrive, const char* TargetName, BOOL bSilent)
{
	FAKE_FD fake_fd = { 0 };
	wchar_t path[MAX_PATH];
	if (GetFinalPathNameByHandleW(hPhysicalDrive, path, MAX_PATH, FILE_NAME_NORMALIZED) == 0) {
		REFUSE("AnalyzeMBR");
		return FALSE;
	}
	fake_fd._handle = (char*)hPhysicalDrive;
	set_bytes_per_sector(512);
	if (!is_br((FILE*)&fake_fd)) {
		if (!bSilent) uprintf("%s does not have a Boot Marker", TargetName);
		return FALSE;
	}
	if (!bSilent) uprintf("%s has a Boot Marker (ISOHybrid)", TargetName);
	return TRUE;
}
BOOL FormatPartition(DWORD DriveIndex, uint64_t PartitionOffset, DWORD UnitAllocationSize, USHORT FSType, LPCSTR Label, DWORD Flags)
{ (void)DriveIndex; (void)PartitionOffset; (void)UnitAllocationSize; (void)FSType; (void)Label; (void)Flags;
  REFUSE("FormatPartition"); return FALSE; }
BOOL GetDriveLabel(DWORD DriveIndex, char* letters, char** label, BOOL bSilent)
{ (void)DriveIndex; (void)letters; (void)label; (void)bSilent; return FALSE; }
BOOL GetDriveLetters(DWORD DriveIndex, char* drive_letters)
{ (void)DriveIndex; if (drive_letters) drive_letters[0] = 0; return FALSE; }
BOOL GetOpticalMedia(IMG_SAVE* img_save) { (void)img_save; return FALSE; }

/* ---------------------------------------------------------------- from rufus.c */
enum ArchType MachineToArch(WORD machine)
{
	switch (machine) {
	case IMAGE_FILE_MACHINE_I386: return ARCH_X86_32;
	case IMAGE_FILE_MACHINE_AMD64: return ARCH_X86_64;
	case IMAGE_FILE_MACHINE_ARM: return ARCH_ARM_32;
	case IMAGE_FILE_MACHINE_ARM64: return ARCH_ARM_64;
	case IMAGE_FILE_MACHINE_IA64: return ARCH_IA_64;
	case IMAGE_FILE_MACHINE_RISCV64: return ARCH_RISCV_64;
	case IMAGE_FILE_MACHINE_LOONGARCH64: return ARCH_LOONGARCH_64;
	case IMAGE_FILE_MACHINE_EBC: return ARCH_EBC;
	default: return ARCH_UNKNOWN;
	}
}

// Rufus' UEFI bootloader Secure Boot / revocation analysis (rufus.c GetBootladerInfo)
static void BootloaderInfo(void)
{
	static const char* revocation_type[] = { "UEFI DBX", "Windows SSP", "Linux SBAT", "Windows SVN", "Cert DBX" };
	int r;
	BOOL sb_signed;
	uint32_t i, len;
	uint8_t* buf = NULL;

	if (!IS_EFI_BOOTABLE(img_report))
		return;
	uprintf("UEFI bootloaders analysis:");
	for (i = 0; i < ARRAYSIZE(img_report.efi_boot_entry) && img_report.efi_boot_entry[i].path[0] != 0; i++) {
		len = ReadISOFileToBuffer(image_path, img_report.efi_boot_entry[i].path, &buf);
		if (len == 0) {
			uprintf("  Warning: Failed to extract '%s' to check for UEFI Secure Boot info", img_report.efi_boot_entry[i].path);
			continue;
		}
		if (len > MAX_PE_SIZE) {
			safe_free(buf);
			continue;
		}
		sb_signed = IsSignedBySecureBootAuthority(buf, len);
		if (sb_signed)
			img_report.has_secureboot_bootloader |= 1;
		uprintf("  • %s%s", img_report.efi_boot_entry[i].path, sb_signed ? "*" : "");
		r = IsBootloaderRevoked(buf, len);
		if (r > 0 && r <= (int)ARRAYSIZE(revocation_type)) {
			uprintf("  WARNING: '%s' has been revoked by %s", img_report.efi_boot_entry[i].path, revocation_type[r - 1]);
			img_report.has_secureboot_bootloader |= 1 << r;
		}
		safe_free(buf);
	}
}

/* ---------------------------------------------------------------- bridge API */
int rl_init(HINSTANCE inst, HWND log_edit, RlProgressFn progress)
{
	char loc_file[MAX_PATH] = "";
	BYTE* loc_data;
	DWORD loc_size, written;
	HANDLE h;
	loc_cmd* locale;

	hMainInstance = inst;
	hLog = NULL;	// keep the locale-loading chatter out of the log; attached below
	g_progress = progress;

	if (GetTempPathU(sizeof(temp_dir), temp_dir) == 0)
		static_strcpy(temp_dir, "C:\\Windows\\Temp\\");
	if (GetSystemDirectoryU(system_dir, sizeof(system_dir)) == 0)
		static_strcpy(system_dir, "C:\\Windows\\System32");
	static_strcpy(sysnative_dir, system_dir);
	{
		wchar_t w[MAX_PATH];
		char* u;
		DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, MAX_PATH);
		u = (n && n < MAX_PATH) ? wchar_to_utf8(w) : NULL;
		if (u) { static_strcpy(app_data_dir, u); free(u); } else static_strcpy(app_data_dir, temp_dir);
		n = GetModuleFileNameW(NULL, w, MAX_PATH);
		while (n > 0 && w[n - 1] != L'\\') w[--n] = 0;
		u = n ? wchar_to_utf8(w) : NULL;
		if (u) { static_strcpy(app_dir, u); free(u); } else static_strcpy(app_dir, temp_dir);
	}

	// Rufus' English message table (embedded, extracted to a temp file like Rufus does)
	init_localization();
	loc_data = (BYTE*)GetResource(hMainInstance, MAKEINTRESOURCEA(IDR_LC_RUFUS_LOC), _RT_RCDATA, "embedded.loc", &loc_size, FALSE);
	if (loc_data == NULL || GetTempFileNameU(temp_dir, APPLICATION_NAME, 0, loc_file) == 0)
		return 0;
	h = CreateFileU(loc_file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return 0;
	if (!WriteFile(h, loc_data, loc_size, &written, NULL) || written != loc_size) {
		CloseHandle(h);
		DeleteFileU(loc_file);
		return 0;
	}
	CloseHandle(h);
	g_ready = get_supported_locales(loc_file) && (locale = get_locale_from_name("en-US", TRUE)) != NULL &&
		get_loc_data_file(loc_file, locale);
	DeleteFileU(loc_file);
	hLog = log_edit;	// from now on Rufus' uprintf() log goes straight into reLoad ISO's log panel
	if (g_ready)
		uprintf("Rufus engine ready (Rufus %d.%d image engine, ISO mode).", 4, 17);
	return g_ready;
}

void rl_cancel(void) { ErrorStatus = RUFUS_ERROR(ERROR_CANCELLED); }
int rl_cancelled(void) { return IS_ERROR(ErrorStatus) && SCODE_CODE(ErrorStatus) == ERROR_CANCELLED; }

// Rufus' image analysis (adapted from rufus.c ImageScanThread)
int rl_scan(const wchar_t* iso, RlImageInfo* out)
{
	const char* redhat8_derivative[] = { "^AlmaLinux-[8-9].*", "^Fedora.*-3[3-9].*", "^CentOS.*-[8-9].*",
		"^Circle.*-[8-9].*", "^OL-[8-9].*", "^RHEL-[8-9].*", "^Rocky-[8-9].*", "^MIRACLE-LINUX-[8-9].*" };
	const char* suse_derivative[] = { "Install-SUSE", "Install-LEAP", "openSUSE-Tumbleweed" };
	const char* matches[REGEX_VM_MAX_MATCHES];
	cregex_node_t* node;
	cregex_program_t* program;
	size_t i;

	memset(out, 0, sizeof(*out));
	if (!g_ready)
		return 0;
	ErrorStatus = 0;
	safe_free(image_path);
	image_path = wchar_to_utf8(iso);
	if (image_path == NULL)
		return 0;

	memset(&img_report, 0, sizeof(img_report));
	img_report.is_iso = (BOOLEAN)ExtractISO(image_path, "", TRUE);
	img_report.is_bootable_img = IsBootableImage(image_path);
	if (img_report.wininst_index > 0 || img_report.is_windows_img)
		PopulateWindowsVersion();
	if (rl_cancelled() || img_report.image_size == 0 || !img_report.is_iso) {
		out->dd_only = IS_DD_BOOTABLE(img_report);
		return 0;
	}

	BootloaderInfo();
	for (i = 0; i < ARRAYSIZE(redhat8_derivative) && !img_report.rh8_derivative; i++) {
		node = cregex_parse(redhat8_derivative[i]);
		program = node ? cregex_compile_node(node) : NULL;
		if (node) cregex_parse_free(node);
		if (program == NULL) break;
		if (cregex_program_run(program, img_report.label, matches, ARRAYSIZE(matches)) > 0)
			img_report.rh8_derivative = TRUE;
		cregex_compile_free(program);
	}
	for (i = 0; i < ARRAYSIZE(suse_derivative); i++)
		if (strncmp(img_report.label, suse_derivative[i], strlen(suse_derivative[i])) == 0)
			img_report.disable_iso = TRUE;
	if (img_report.has_grub2 & 0x80) {
		if (!(img_report.has_grub2_fs & 0x7) || (img_report.has_4GB_file && !(img_report.has_grub2_fs & 0x6)))
			img_report.disable_iso = TRUE;
	}
	if (IS_DD_BOOTABLE(img_report) && (img_report.disable_iso || (!IS_BIOS_BOOTABLE(img_report) && !IS_EFI_BOOTABLE(img_report)))) {
		uprintf("Note: Rufus would use DD image mode for this ISOHybrid (not ISO mode compatible).");
		img_report.is_iso = FALSE;
	}

	static_strcpy(out->label, img_report.label);
	out->image_size = img_report.image_size;
	out->is_iso = img_report.is_iso;
	out->dd_only = !img_report.is_iso && IS_DD_BOOTABLE(img_report);
	out->efi = IS_EFI_BOOTABLE(img_report);
	// Rufus: bit 0 = bootmgr.efi, bit (1 + arch) = boot<arch>.efi, 0x4000/0x8000 = loaders inside an EFI image
	out->efi_x64 = (img_report.has_efi & ((2 << ARCH_X86_64) | 0x4000 | 0x8000)) != 0 || HAS_WIN7_EFI(img_report);
	out->windows = HAS_WINDOWS(img_report) || HAS_WININST(img_report);
	out->win_major = img_report.win_version.major;
	out->win_build = img_report.win_version.build;
	out->wim_split = (img_report.has_4GB_file == 0x11);
	out->big_file_unsupported = (img_report.has_4GB_file != 0 && img_report.has_4GB_file != 0x11);
	out->has_grub2 = img_report.has_grub2 != 0;
	out->has_syslinux = HAS_SYSLINUX(img_report);
	out->sb_signed = img_report.has_secureboot_bootloader & 1;
	out->sb_revoked = (img_report.has_secureboot_bootloader & 0xFE) != 0;
	out->arch = img_report.has_efi ? _log2(img_report.has_efi >> 1) : ARCH_X86_64;
	if (out->windows)
		static_sprintf(out->kind, "Windows%s%s", out->win_major ? " " : "", out->win_major ? (out->win_major >= 11 ? "11" : "10") : "");
	else if (img_report.uses_casper)
		static_strcpy(out->kind, "Linux (casper)");
	else if (out->has_grub2)
		static_strcpy(out->kind, "Linux (GRUB)");
	else if (out->has_syslinux)
		static_strcpy(out->kind, "Linux (Syslinux)");
	else
		static_strcpy(out->kind, "UEFI image");
	return 1;
}

// Rufus' ISO-mode extraction (format.c's BT_IMAGE path, without any disk partitioning)
int rl_extract(const wchar_t* iso, char drive_letter)
{
	char drive_name[] = "?:";
	char efi_dst[] = "?:\\efi\\boot\\bootx64.efi";

	if (!g_ready)
		return 0;
	ErrorStatus = 0;
	safe_free(image_path);
	image_path = wchar_to_utf8(iso);
	if (image_path == NULL)
		return 0;
	drive_name[0] = drive_letter;
	fs_type = FS_FAT32;
	boot_type = BT_IMAGE;

	// Refresh the target label: Rufus patches GRUB/Syslinux configs from the ISO label to this one
	{
		char root[] = "?:\\";
		root[0] = drive_letter;
		if (!GetVolumeInformationU(root, img_report.usb_label, ARRAYSIZE(img_report.usb_label), NULL, NULL, NULL, NULL, 0))
			uprintf("WARNING: Failed to refresh label: %s", WindowsErrorString());
	}

	UpdateProgress(OP_FILE_COPY, 0.0f);
	if (!ExtractISO(image_path, drive_name, FALSE))
		return 0;

	// Windows 7 x64: UEFI boot through bootmgr.efi extracted from install.wim
	if (HAS_WIN7_EFI(img_report)) {
		uprintf("Win7 EFI boot setup");
		img_report.wininst_path[0][0] = drive_letter;
		efi_dst[0] = drive_letter;
		efi_dst[sizeof(efi_dst) - sizeof("\\bootx64.efi")] = 0;
		if (CreateDirectoryA(efi_dst, 0) || GetLastError() == ERROR_ALREADY_EXISTS) {
			efi_dst[sizeof(efi_dst) - sizeof("\\bootx64.efi")] = '\\';
			if (!WimExtractFile(img_report.wininst_path[0], 1, "Windows\\Boot\\EFI\\bootmgfw.efi", efi_dst))
				uprintf("Failed to setup Win7 EFI boot");
		}
	}
	return !IS_ERROR(ErrorStatus);
}

// Rufus' Windows User Experience customization (unattend.xml + boot.wim patching)
int rl_customize(char drive_letter, int flags, const char* username_utf8)
{
	int arch;
	if (flags == 0)
		return 1;
	if (!g_ready)
		return 0;
	ErrorStatus = 0;
	if (username_utf8 != NULL)
		static_strcpy(unattend_username, username_utf8);
	arch = img_report.has_efi ? _log2(img_report.has_efi >> 1) : ARCH_X86_64;
	unattend_xml_path = CreateUnattendXml(arch, flags);
	if (unattend_xml_path == NULL)
		return 0;
	return ApplyWindowsCustomization(drive_letter, flags);
}
