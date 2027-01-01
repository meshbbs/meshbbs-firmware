#!/bin/sh
# The whole thing in a simulation: test/bbs/run.sh <folder of the board>
set -e
cd "$(dirname "$0")/../.."
BOARD=${1:-../meshbbs-nano/board}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
# The two ways of keeping messages: a chip for a repeater, a file for a handheld
for kind in chip files; do
  (cd "$BOARD" && cargo rustc -q --release -p glue --features "$([ $kind = chip ] && echo flash)" --crate-type staticlib)
  cp "$BOARD/target/release/libglue.a" "$OUT/$kind.a"
done
FLAGS="-std=c++17 -O1 -g -w -include test/bbs/standins/Stream.h -fsanitize=address,undefined -DMAX_CONTACTS=8 -I test/bbs/standins -I src -I lib/ed25519"
for f in lib/ed25519/*.c; do ${CC:-cc} -O1 -w -c "$f" -o "$OUT/$(basename "$f").o" & done
for f in src/Dispatcher.cpp src/Mesh.cpp src/Packet.cpp src/Utils.cpp src/Identity.cpp src/helpers/BaseChatMesh.cpp src/helpers/RegionMap.cpp \
         src/helpers/TransportKeyStore.cpp src/helpers/IdentityStore.cpp src/helpers/AdvertDataHelpers.cpp src/helpers/StaticPoolPacketManager.cpp; do
  ${CXX:-c++} $FLAGS -c "$f" -o "$OUT/$(basename "$f").o" &
done
${CXX:-c++} $FLAGS -c test/bbs/end_to_end.cpp -o "$OUT/chip" &
${CXX:-c++} $FLAGS -DBBS_FILES -DBBS_LOG_BYTES=9000 -c test/bbs/end_to_end.cpp -o "$OUT/files" &
wait
for kind in chip files; do
  ${CXX:-c++} -fsanitize=address,undefined "$OUT"/*.o -x none "$OUT/$kind" "$OUT/$kind.a" -o "$OUT/run-$kind" &
done
wait
# And MeshCore's own repeater, for everything that has nothing to do with the board
mkdir "$OUT/repeater"
FLAGS="-std=c++17 -O1 -g -w -include test/bbs/standins/repeater/Adafruit_LittleFS.h -fsanitize=address,undefined -DNRF52_PLATFORM -DconfigTICK_RATE_HZ=1024
  -DHOURS_KEPT=720 -DMAX_NEIGHBOURS=8 -DADVERT_NAME=\"Test\" -DADMIN_PASSWORD=\"password\" -I test/bbs/standins/repeater -I test/bbs/standins -I src -I lib/ed25519"
for f in src/Dispatcher.cpp src/Mesh.cpp src/Packet.cpp src/Utils.cpp src/Identity.cpp src/helpers/ClientACL.cpp src/helpers/CommonCLI.cpp src/helpers/CommonGpsPrefs.cpp \
         src/helpers/CommonRadioPrefs.cpp src/helpers/ConfigSerializer.cpp src/helpers/DynamicConfigSerializer.cpp src/helpers/IdentityStore.cpp src/helpers/RegionMap.cpp \
         src/helpers/StaticPoolPacketManager.cpp src/helpers/TransportKeyStore.cpp src/helpers/TxtDataHelpers.cpp src/helpers/AdvertDataHelpers.cpp \
         examples/simple_repeater/MyMesh.cpp test/bbs/repeater.cpp; do
  ${CXX:-c++} $FLAGS -c "$f" -o "$OUT/repeater/$(basename "$f").o" &
done
wait
${CXX:-c++} -fsanitize=address,undefined "$OUT"/repeater/*.o "$OUT"/*.c.o -o "$OUT/run-own"
# MeshCore keeps its packets forever, which is fine
export ASAN_OPTIONS=detect_leaks=0
for t in chip:repeater chip:mailbox chip:letters chip:neighbours chip:behind chip:crowd chip:ways chip:regions chip:samebyte chip:stranger files:handheld files:far files:region files:menu own:adverts own:hours own:guest own:prove own:full own:erased own:months; do
  # The time at once, so that whoever stops this can see which ones were still running
  { start=$(date +%s); "$OUT/run-${t%:*}" "${t#*:}" > "$OUT/$t.txt" 2>&1 || touch "$OUT/failed"; echo "$t took $(($(date +%s) - start)) s"; } &
done
wait
cat "$OUT"/*.txt
test ! -e "$OUT/failed"
