#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# fat.c on real filesystems: the synthetic rekordbox export (tools/make_export.py) in drive images made by macOS's
# hdiutil (FAT32 with an MBR, exFAT with a GPT, FAT16 with no partition table), every file read back and compared.
set -e
cd "$(dirname "$0")/.."
D=app/build/disks
rm -rf "$D" && mkdir -p "$D"
python3 tools/make_export.py "$D/usb" --audio 60 >/dev/null
hdiutil create -quiet -srcfolder "$D/usb" -fs "MS-DOS FAT32" -layout MBRSPUD -format UDRW -volname FOTONUSB "$D/fat32_mbr.dmg"
hdiutil create -quiet -srcfolder "$D/usb" -fs ExFAT -layout GPTSPUD -format UDRW -volname FOTONEX "$D/exfat_gpt.dmg"
hdiutil create -quiet -srcfolder "$D/usb" -fs "MS-DOS FAT16" -layout NONE -format UDRW -volname FOTON16 "$D/fat16_none.dmg"
cc -O1 -g -std=c99 -Wall -Wextra -fsanitize=address,undefined -Iapp app/tests/fat_test.c app/fat.c -o app/build/fat_test
fail=0
for img in "$D"/*.dmg; do
    (cd "$D/usb" && find . -type f ! -name '._*' | sed 's|^\.||') | tr '\n' '\0' |
        xargs -0 app/build/fat_test "$img" "$D/usb" || fail=1
done
exit $fail
