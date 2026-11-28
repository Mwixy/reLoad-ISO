#!/bin/bash
# Builds the Rufus engine (GPL-3.0, https://github.com/pbatard/rufus) as static
# libraries for reLoad ISO, using Rufus' own compiler flags.
# Usage: bash tools/build-rufus.sh   (from the project root, MinGW gcc on PATH)
set -e
ROOT=$(pwd)
RS="$ROOT/rufus-master/src"
OUT="$ROOT/build/rufus"
mkdir -p "$OUT"
JOBS=${JOBS:-8}

# Rufus' delay-load trick: make import declarations hidden so delaylibs bind them.
cat > "$OUT/pre.h" <<'EOF'
#undef DECLSPEC_IMPORT
#define DECLSPEC_IMPORT __attribute__((visibility("hidden")))
EOF

COMMON=(-Os -std=gnu11 -include "$OUT/pre.h"
  -DWINVER=0x0A00 -D_WIN32_WINNT=0x0A00 -D_WIN32_IE=0x0A00 -D_GNU_SOURCE
  -D_FILE_OFFSET_BITS=64 -D_OFF_T_ -D_off_t=off64_t -Doff_t=off64_t -Doff32_t=long
  -DUNICODE -D_UNICODE -UNDEBUG -DCOBJMACROS -D__USE_MINGW_ANSI_STDIO=0
  -w -fstack-protector-strong
  -Wno-error=incompatible-pointer-types -Wno-error=int-conversion -Wno-error=implicit-function-declaration)

FAILED=0
# compile <lib-name> <src-dir> <files...>   (extra flags in global EXTRA array)
compile() {
    local name=$1 dir=$2; shift 2
    local obj="$OUT/$name"
    mkdir -p "$obj"
    local n=0
    for f in "$@"; do
        local o="$obj/$(basename "$f" .c).o"
        if [ ! -f "$o" ] || [ "$dir/$f" -nt "$o" ]; then
            ( gcc "${COMMON[@]}" -I"$RS/$dir" "${EXTRA[@]}" -c "$dir/$f" -o "$o" 2> "$o.log" || { echo "FAILED: $name/$f"; cat "$o.log" | head -20; } ) &
            n=$((n + 1))
            if [ $((n % JOBS)) -eq 0 ]; then wait; fi
        fi
    done
    wait
    for f in "$@"; do [ -f "$obj/$(basename "$f" .c).o" ] || FAILED=1; done
    rm -f "$OUT/lib$name.a"
    ar rcs "$OUT/lib$name.a" "$obj"/*.o
    echo "  built lib$name.a"
}

cd "$RS"

EXTRA=(-I"$RS" -DBLED_EXPECT_DISK_IMAGE)
compile bled bled \
  bled.c bled_size.c crc32.c data_align.c data_extract_all.c data_skip.c decompress_bunzip2.c \
  decompress_gunzip.c decompress_uncompress.c decompress_unlzma.c decompress_unxz.c decompress_unzip.c \
  decompress_unzstd.c decompress_vtsi.c filter_accept_all.c filter_accept_list.c filter_accept_reject_list.c \
  find_list_entry.c fse_decompress.c header_list.c header_skip.c header_verbose_list.c huf_decompress.c \
  init_handle.c open_transformer.c seek_by_jump.c seek_by_read.c xz_dec_bcj.c xz_dec_lzma2.c xz_dec_stream.c \
  xxhash.c zstd_common.c zstd_decompress.c zstd_decompress_block.c zstd_ddict.c zstd_entropy_common.c \
  zstd_error_private.c

EXTRA=(-DHAVE_CONFIG_H -I"$RS/libcdio/iso9660" -I"$RS/libcdio" -I"$RS/libcdio/driver")
compile iso9660 libcdio/iso9660 iso9660.c iso9660_fs.c rock.c xa.c
EXTRA=(-DHAVE_CONFIG_H -I"$RS/libcdio/udf" -I"$RS/libcdio" -I"$RS/libcdio/driver")
compile udf libcdio/udf udf.c udf_file.c udf_fs.c udf_time.c filemode.c
EXTRA=(-DHAVE_CONFIG_H -I"$RS/libcdio/driver" -I"$RS/libcdio")
compile driver libcdio/driver disc.c ds.c logging.c memory.c read.c sector.c track.c util.c _cdio_stdio.c _cdio_stream.c utf8.c

EXTRA=(-I"$RS" -I"$RS/libcdio" -DHAVE_CONFIG_H -D_RUFUS -D__SSE2__ -D_POSIX -D_POSIX_THREAD_SAFE_FUNCTIONS -D__MINGW_USE_VC2005_COMPAT)
compile wim wimlib \
  avl_tree.c blob_table.c compress.c compress_common.c compress_parallel.c \
  compress_serial.c cpu_features.c decompress.c decompress_common.c dentry.c divsufsort.c \
  encoding.c error.c export_image.c extract.c file_io.c header.c inode.c inode_fixup.c \
  inode_table.c integrity.c iterate_dir.c lcpit_matchfinder.c lzms_common.c lzms_compress.c \
  lzms_decompress.c lzx_common.c lzx_compress.c lzx_decompress.c metadata_resource.c \
  pathlist.c paths.c pattern.c progress.c registry.c reparse.c resource.c scan.c security.c \
  sha1.c solid.c split.c tagged_items.c textfile.c threads.c timestamp.c update_image.c \
  util.c wim.c wimboot.c win32_apply.c win32_capture.c win32_common.c win32_replacements.c \
  win32_vss.c write.c xml.c xmlproc.c xml_windows.c xpress_compress.c xpress_decompress.c

EXTRA=(-I"$RS/ms-sys/inc")
compile mssys ms-sys fat12.c fat16.c fat32.c ntfs.c partition_info.c br.c file.c

EXTRA=()
compile fat syslinux/libfat cache.c fatchain.c open.c searchdir.c dumpdir.c
EXTRA=(-Wno-address-of-packed-member)
compile installer syslinux/libinstaller fs.c setadv.c syslxmod.c
EXTRA=()
compile slwin syslinux/win ntfssect.c

# Rufus core: the image engine only. format.c / drive.c (whole-disk repartitioning) are
# deliberately NOT built; reLoad ISO supplies its own guarded partition code.
EXTRA=(-I"$RS" -I"$RS/ms-sys/inc" -I"$RS/syslinux/libfat" -I"$RS/syslinux/libinstaller" -I"$RS/syslinux/win"
  -I"$RS/libcdio" -I"$RS/wimlib" -I"$ROOT/rufus-master/res" -DEXT2_FLAT_INCLUDES=0 -D_RUFUS -DSOLUTION=rufus)
compile rcore . ${RCORE_FILES:-iso.c wue.c vhd.c hash.c pki.c stdio.c stdfn.c parser.c xml.c \
  localization.c cregex_compile.c cregex_parse.c cregex_vm.c process.c syslinux.c}

# reLoad ISO <-> Rufus bridge (globals, UI hooks, refused disk functions, scan/extract API)
compile rlbridge ../../src rufus_bridge.c

# Rufus' embedded English message table (same sed rule as res/loc/Makefile.am)
sed -f "$ROOT/rufus-master/res/loc/embedded.sed" "$ROOT/rufus-master/res/loc/rufus.loc" > "$OUT/embedded.loc"

# Rufus' Windows 11 24H2 setup.exe wrapper, built from its source instead of using the prebuilt exe
gcc -Os -s -mwindows -DUNICODE -D_UNICODE "$ROOT/rufus-master/res/setup/setup.c" -o "$OUT/setup_x64.exe" -lshell32 -ladvapi32
echo "  built setup_x64.exe (from res/setup/setup.c)"

# Delay-loaded import libraries (Rufus' DLL side-loading protection).
cd "$ROOT/rufus-master/.mingw"
for d in crypt32 dwmapi setupapi uxtheme version virtdisk wininet wintrust cfgmgr32; do
    sed "s/@.*//" "$d.def" > "$OUT/$d.def64"
    dlltool --input-def "$OUT/$d.def64" --output-delaylib "$OUT/lib$d-delaylib.a" --dllname "$d.dll"
done
echo "  built delay-load import libraries"
[ $FAILED -eq 0 ] || { echo "SOME FILES FAILED"; exit 1; }
