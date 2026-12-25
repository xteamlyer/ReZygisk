#!/system/bin/sh

set -e

export TMP_PATH=/data/adb/rezygisk
rm -rf "$TMP_PATH"

rm -f /data/adb/post-fs-data.d/rezygisk.sh
rm -f /data/adb/service.d/rezygisk.sh

# INFO: Only removes if dir is empty
rmdir /data/adb/post-fs-data.d 2>/dev/null || true
rmdir /data/adb/service.d 2>/dev/null || true

exit 0
