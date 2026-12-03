#!/bin/bash
# Собирает релиз: tools/package.sh  ->  dist/macload-<версия>.zip и dist/macload.exe
# Версия берётся из файла VERSION; её же macload сообщает в --version и
# сравнивает с тегами релизов при --update.
set -e
cd "$(dirname "$0")/.."
V=${1:-$(cat VERSION)}; R=dist/macload-$V
make -s
rm -rf "$R" "dist/macload-$V.zip"; mkdir -p "$R/examples" "$R/sdk"
cp build/macload.exe "$R/" && x86_64-w64-mingw32-strip "$R/macload.exe"
for t in hello formats args files callbacks misc threads tls libc2 dirs paths crash missing; do
    cp "build/tests/$t.macho" "$R/examples/$t"; cp "tests/$t.c" "$R/examples/$t.c"
done
cp -r sdk/include "$R/sdk/"; cp build/libSystem.tbd "$R/sdk/"; cp README.md "$R/"
sed "s/@VERSION@/$V/" tools/release/ПРОЧТИ.txt > "$R/ПРОЧТИ.txt"
sed 's/$/\r/' tools/release/run_examples.bat > "$R/run_examples.bat"     # CRLF для cmd
(cd dist && zip -qr "macload-$V.zip" "macload-$V")
cp "$R/macload.exe" dist/macload.exe      # отдельным файлом — для macload --update
echo "dist/macload-$V.zip"
echo "dist/macload.exe"
