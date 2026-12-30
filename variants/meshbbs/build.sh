#!/bin/bash
# variants/meshbbs/build.sh <folder of the board> [environment...]
#
# Needs PlatformIO (pio), Rust, and `rustup target add thumbv7em-none-eabihf`.
# The files end up in out/, as meshcore-1.19.0-meshbbs-1-<radio>.uf2 and .zip: see version.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
BOARD=${1:-../meshbbs-nano/board}
shift || true
[ $# -gt 0 ] || set -- meshbbs_repeater_xiao_nrf52 meshbbs_repeater_sensecap_solar meshbbs_companion_wio_l1
TARGET=thumbv7em-none-eabihf
# A repeater has a chip to itself and memory to spare. A phone's radio keeps the
# messages in a file, and most of its memory is taken.
library() {
  (cd "$BOARD" && cargo rustc --locked --release -p glue --features "$2" --crate-type staticlib --target $TARGET)
  mkdir -p "variants/meshbbs/lib/$1"
  cp "$BOARD/target/$TARGET/release/libglue.a" "variants/meshbbs/lib/$1/"
}
library chip medium,flash
library files ""
. variants/meshbbs/version.sh
mkdir -p out
for e in "$@"; do
  case $e in *repeater*) version_flags "$BOARD" ;; *) version_flags ;; esac
  # First everything, which makes the .zip for updates over Bluetooth, then the .uf2
  pio run -e "$e"
  pio run -t create_uf2 -e "$e"
  radio=$(echo "${e#meshbbs_}" | tr _ -)
  for kind in uf2 zip; do cp ".pio/build/$e/firmware.$kind" "out/meshcore-$NAME-$radio.$kind"; done
  # What is left for everything that asks for memory while running. Not later: the
  # next one may have other flags, and then PlatformIO throws all of this away
  python3 - ".pio/build/$e/firmware.elf" "$e" <<'PY'
import sys
from elftools.elf.elffile import ELFFile
with open(sys.argv[1], "rb") as f:
    s = {x.name: x["st_value"] for x in ELFFile(f).get_section_by_name(".symtab").iter_symbols() if x.name.startswith("__Heap") or x.name == "__StackLimit"}
free = s.get("__HeapLimit", s.get("__StackLimit", 0)) - s["__HeapBase"]
print(f"{sys.argv[2]}: {free} bytes of memory free")
sys.exit(free < 40000)
PY
done
