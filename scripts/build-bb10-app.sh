#!/usr/bin/env bash
# Build and test the BB10 app that starts Linux without a computer (bb10-app/).
# Run in WSL. Needs Docker, gcc, python3-pil and fonts-dejavu-core.
#   bash scripts/build-bb10-app.sh        -> artifacts/rainier-sysadmin/bb10/start-linux.bar
#
# Uses the handoff tools that build-q5-bb10-tools.sh made, and bb2droid's drawing
# code, start-up code and BAR packer from artifacts/upstream/bb2droid.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
APP="$REPO/bb10-app"
UP="$REPO/artifacts/upstream/bb2droid/bb10"
TOOLS="$REPO/artifacts/rainier-sysadmin/bb10"
FONTS="${FONTS:-/usr/share/fonts/truetype/dejavu}"
IMAGE=ghcr.io/xiazy/blackberry10-toolchain:latest
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/src" "$W/stage" "$W/shots"

# one flat source folder with LF line ends
for f in "$APP"/{main.c,ui.c,ui.h,start-linux.sh,bar-descriptor.xml,make-icon.py} \
         "$UP"/boot-chooser-app/{gfx.c,gfx.h,font.h,make-font.py,make-bar.py,FONT-LICENSE.txt} \
         "$UP"/common/{build-start.sh,start.S,start-libc.c,check-no-sdk-code.py}; do
    sed 's/\r$//' "$f" > "$W/src/$(basename "$f")"
done
# make-font.py insists on the font release bb2droid ships; this app takes the installed one
(cd "$FONTS" && sha256sum DejaVuSans.ttf DejaVuSans-Bold.ttf) > "$W/src/dejavu-2.33.sha256"
python3 "$W/src/make-font.py" "$FONTS" "$W/src/font_data.c"
python3 "$W/src/make-icon.py" "$W/stage/icon.png"

echo "=== tests on this PC ==="
mkdir -p "$W/src/test"; sed 's/\r$//' "$APP/test/uitest.c" > "$W/src/test/uitest.c"
(cd "$W/src" && gcc -std=c17 -O2 -Wall -Wextra -Werror -Wno-format-truncation -o "$W/uitest" test/uitest.c ui.c gfx.c font_data.c)
"$W/uitest" "$W/shots"
bash "$APP/test/script-test.sh"
if [[ -n "${SHOTS:-}" ]]; then
    python3 - "$W/shots" "$SHOTS" <<'PY'
import glob, sys
from PIL import Image
f = sorted(glob.glob(sys.argv[1] + '/*.ppm'))
sheet = Image.new('RGB', (4 * 368, (len(f) + 3) // 4 * 368), (90, 90, 90))
for i, p in enumerate(f):
    sheet.paste(Image.open(p).resize((360, 360), Image.LANCZOS), (i % 4 * 368, i // 4 * 368))
sheet.save(sys.argv[2])
PY
fi

echo "=== BB10 build ==="
docker run --rm --network none --entrypoint /bin/bash -v "$W:/w" "$IMAGE" -euc '
Q=/opt/bbndk/target_10_3_1_995/qnx6
cd /w/src
for u in main ui gfx font_data; do
    clang -x c --target=armv7-none-linux-gnueabi -march=armv7-a -marm -mfloat-abi=softfp \
        -U__linux__ -U__linux -D__QNXNTO__ -D__ARM__ -D__LITTLEENDIAN__ -D_QNX_SOURCE -D_C99 \
        -std=gnu17 -O2 -Wall -Wextra -fPIE -nostdlibinc -I. -isystem $Q/usr/include -c $u.c -o $u.o
done
bash build-start.sh /usr/bin /w/src
/opt/bb10-toolchain/bin/arm-unknown-nto-qnx6.5.0eabi-ld.bfd -pie --no-undefined --hash-style=both --build-id=none \
    -z relro -z now -z noexecstack -z max-page-size=4096 --dynamic-linker=/usr/lib/ldqnx.so.2 \
    -Map app.map -o /w/stage/start-linux-app bb2droid-start.o bb2droid-start-libc.o \
    main.o ui.o gfx.o font_data.o $Q/armle-v7/lib/libc.so.3
python3 -I check-no-sdk-code.py app.map $Q/armle-v7/lib $Q/armle-v7/lib
llvm-readelf -d -l /w/stage/start-linux-app | grep -E "NEEDED|interpreter"
chown -R '"$(id -u):$(id -g)"' /w
'
cp "$W/src/start-linux.sh" "$W/src/FONT-LICENSE.txt" "$W/stage/"
for f in NOTICE LICENSE-Apache-2.0.txt; do sed 's/\r$//' "$APP/$f" > "$W/stage/${f%.txt}.txt"; done
cp "$TOOLS"/{pmem-object,tzwdt-state,handoff-loader} "$W/stage/"
python3 "$W/src/make-bar.py" "$W/src/bar-descriptor.xml" "$W/stage" "$W/start-linux.bar" --date "$(date +%F)"
cp "$W/start-linux.bar" "$TOOLS/start-linux.bar"
ls -l "$TOOLS/start-linux.bar"
sha256sum "$TOOLS/start-linux.bar"
