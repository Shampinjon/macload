#!/bin/bash
# Собирает архив релиза: tools/package.sh 0.0.2-prealpha  ->  dist/macload-<версия>.zip
set -e
cd "$(dirname "$0")/.."
V=${1:?укажите версию}; R=dist/macload-$V
make -s
rm -rf "$R" "dist/macload-$V.zip"; mkdir -p "$R/examples" "$R/sdk"
cp build/macload.exe "$R/" && x86_64-w64-mingw32-strip "$R/macload.exe"
for t in hello formats args files callbacks misc crash missing; do
    cp "build/tests/$t.macho" "$R/examples/$t"; cp "tests/$t.c" "$R/examples/$t.c"
done
cp -r sdk/include "$R/sdk/"; cp build/libSystem.tbd "$R/sdk/"; cp README.md "$R/"
sed "s/@VERSION@/$V/" tools/release/ПРОЧТИ.txt > "$R/ПРОЧТИ.txt"
sed 's/$/\r/' tools/release/run_examples.bat > "$R/run_examples.bat"     # CRLF для cmd
(cd dist && zip -qr "macload-$V.zip" "macload-$V")
echo "dist/macload-$V.zip"
