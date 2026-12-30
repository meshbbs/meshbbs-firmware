# What our firmware is called, so that people can tell it from MeshCore's own. For the
# build scripts, which run this with `.` in the folder of the repository.
#
#   $NAME            1.19.0-meshbbs-1: MeshCore's version, and ours from the file VERSION,
#                    which goes up with every release. Files are meshcore-$NAME-<radio>.*
#   version_flags    makes the radio say it too, as v1.19.0-meshbbs-1. With the folder of
#                    the board it also says what exactly it was built from. Only a repeater
#                    has room for that, the app doesn't
CORE=$(sed -n 's/.*define FIRMWARE_VERSION *"v\([0-9.]*\)".*/\1/p' examples/simple_repeater/MyMesh.h)
NAME="$CORE-meshbbs-$(cat variants/meshbbs/VERSION)"
# The app shows 19 letters, with the v
[ -n "$CORE" ] && [ ${#NAME} -le 18 ] || { echo "Can't use the version $NAME"; exit 1; }

commit() { git -C "$1" describe --always --dirty=+ --exclude '*' 2>/dev/null || echo unknown; }
OTHER_FLAGS=${PLATFORMIO_BUILD_FLAGS:-}
version_flags() {
  local built
  built=$(LC_ALL=C date +%d-%b-%Y)
  # PlatformIO would split this at a comma
  [ -z "${1:-}" ] || built="$built $(commit .) board $(commit "$1")"
  export PLATFORMIO_BUILD_FLAGS="$OTHER_FLAGS -DFIRMWARE_VERSION='\"v$NAME\"' -DFIRMWARE_BUILD_DATE='\"$built\"'"
}
