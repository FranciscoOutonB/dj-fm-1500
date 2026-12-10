#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# The computer as the drive: tools/fm1_drive.py makes an image of a rekordbox folder (the synthetic export) and its
# frames; app/pcdrive.c decodes them (app/tests/pcdrive_test.c), and fat_test reads the image back.
set -e
cd "$(dirname "$0")/.."
D=app/build/pcdrive
rm -rf "$D" && mkdir -p "$D"
python3 tools/make_export.py "$D/usb" --audio 60 >/dev/null
python3 tools/fm1_drive.py "$D/usb" --frames "$D/frames.txt"
cc -O1 -g -std=c99 -Wall -Wextra -fsanitize=address,undefined -Iapp app/tests/pcdrive_test.c -o "$D/pcdrive_test"
"$D/pcdrive_test" "$D/frames.txt" app/build/fm1_drive/drive.dmg
cc -O1 -g -std=c99 -Wall -Wextra -fsanitize=address,undefined -Iapp app/tests/fat_test.c app/fat.c -o "$D/fat_test"
(cd app/build/fm1_drive/drive && find . -type f | sed 's|^\.||') | tr '\n' '\0' |
    xargs -0 "$D/fat_test" app/build/fm1_drive/drive.dmg app/build/fm1_drive/drive
