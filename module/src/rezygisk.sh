#!/system/bin/sh

set -e

# INFO: This script gets moved to /data/adb/post-fs-data.d/rezygisk.sh

# INFO: This script is utilized so that when ReZygisk is disabled or manually removed,
#         it cleans up module.prop and stale /data/adb/rezygisk traces before Zygote starts.

MODDIR=/data/adb/modules/rezygisk

# INFO: If module directory no longer exists (cancelled install / manual removal), clean up and self-delete.
if [ ! -d "$MODDIR" ]; then
  rm -rf /data/adb/rezygisk
  rm -f "$0"
  exit 0
fi

# INFO: If no disable file is present, ignore
if [ ! -f "$MODDIR/disable" ]; then
  exit 0
fi

# INFO: Resets ReZygisk's module.prop to its default state which is saved upon installation.
if [ -f "$MODDIR/module.prop.bak" ]; then
  cp "$MODDIR/module.prop.bak" "$MODDIR/module.prop"
fi

# INFO: Remove persistent runtime state/sockets while disabled so stale traces do not remain.
rm -rf /data/adb/rezygisk

exit 0
