#!/bin/bash
# Packs out/n3ds/kh1-arm as a CIA and a CCI: package.sh OUTDIR.  BIG=1: a test title of its own beside them, in the 178 MB mode (kh1-3ds-178).  Needs what host/n3ds/testapp/build.sh needs.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd); out=$(mkdir -p "$1" && cd "$1" && pwd)
cp "$root/host/n3ds/art/icon.png" "$root/host/n3ds/art/banner.bnr" "$out/" # (the banner: a moving one, made ready, with its sound)
docker run --rm -v "$root/out/n3ds/kh1-arm:/in.elf:ro" -v "$out:/out" "${DEVKITARM_IMAGE:-devkitpro/devkitarm:latest}" bash -lc '$DEVKITARM/bin/arm-none-eabi-strip -o /out/kh1.elf /in.elf'
docker run --rm --platform linux/amd64 -v "$out:/out" -v "$BANNERTOOL:/b/bannertool:ro" debian:trixie-slim bash -c '
  set -e; /b/bannertool makesmdh -s "Kingdom Hearts Final Mix 3D" -l "Kingdom Hearts Final Mix 3D" -p "KH1 3DS project" -i /out/icon.png -f visible,nosavebackups,new3ds -o /out/icon.icn' > /dev/null
for f in cia cci; do "$MAKEROM" -f $f -o "$out/kh1-3ds.$f" -elf "$out/kh1.elf" -rsf "$root/host/n3ds/app.rsf" -icon "$out/icon.icn" -banner "$out/banner.bnr" -exefslogo -target t; done
if [ "${BIG:-}" = 1 ]; then
  sed -e 's/SystemModeExt: 124MB/SystemModeExt: 178MB/' -e 's/UniqueId: 0xF4B32/UniqueId: 0xF4B33/' -e 's/Title: KH1N3DS/Title: KH1BIG/' -e 's/CTR-H-KH1F/CTR-H-KH1G/' "$root/host/n3ds/app.rsf" > "$out/big.rsf"
  grep -q 'SystemModeExt: 178MB' "$out/big.rsf"; grep -q 0xF4B33 "$out/big.rsf"
  docker run --rm --platform linux/amd64 -v "$out:/out" -v "$BANNERTOOL:/b/bannertool:ro" debian:trixie-slim bash -c '
    set -e; /b/bannertool makesmdh -s "KH1 test 178 MB" -l "KH1 test 178 MB" -p "KH1 3DS project" -i /out/icon.png -f visible,nosavebackups,new3ds -o /out/icon-big.icn' > /dev/null
  for f in cia cci; do "$MAKEROM" -f $f -o "$out/kh1-3ds-178.$f" -elf "$out/kh1.elf" -rsf "$out/big.rsf" -icon "$out/icon-big.icn" -banner "$out/banner.bnr" -exefslogo -target t; done
fi
ls -la "$out"/kh1-3ds*.c??
