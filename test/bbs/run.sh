#!/bin/sh
# The whole thing in a simulation: test/bbs/run.sh <folder of the board>
set -e
cd "$(dirname "$0")/../.."
BOARD=${1:-../meshbbs-nano/board}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
(cd "$BOARD" && cargo rustc -q --release -p glue --features flash --crate-type staticlib)
LIB=$(ls "$BOARD"/target/release/libglue.a)
for f in lib/ed25519/*.c; do ${CC:-cc} -O1 -w -c "$f" -o "$OUT/$(basename "$f").o" & done
for f in src/Dispatcher.cpp src/Mesh.cpp src/Packet.cpp src/Utils.cpp src/Identity.cpp src/helpers/BaseChatMesh.cpp \
         src/helpers/AdvertDataHelpers.cpp src/helpers/RegionMap.cpp src/helpers/TransportKeyStore.cpp src/helpers/IdentityStore.cpp src/helpers/StaticPoolPacketManager.cpp test/bbs/end_to_end.cpp; do
  ${CXX:-c++} -std=c++17 -O1 -g -w -include test/bbs/standins/Stream.h -fsanitize=address,undefined -DMAX_CONTACTS=8 -I test/bbs/standins -I src -I lib/ed25519 \
    -c "$f" -o "$OUT/$(basename "$f").o" &
done
wait
${CXX:-c++} -fsanitize=address,undefined "$OUT"/*.o "$LIB" -o "$OUT/run"
# MeshCore keeps its packets forever, which is fine
export ASAN_OPTIONS=detect_leaks=0
for t in handheld far region repeater; do
  { "$OUT/run" $t > "$OUT/$t.txt" 2>&1 || touch "$OUT/failed"; } &
done
wait
cat "$OUT"/*.txt
test ! -e "$OUT/failed"
