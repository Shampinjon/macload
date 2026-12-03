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
for t in hello formats args files callbacks misc threads tls libc2 dirs paths process unixapi crash missing; do
    cp "build/tests/$t.macho" "$R/examples/$t"; cp "tests/$t.c" "$R/examples/$t.c"
done
# пример с библиотеками: программа + lib/ рядом (rpath @executable_path/lib)
mkdir -p "$R/examples/lib"
cp build/tests/dyltest.macho "$R/examples/dyltest"
cp build/tests/lib/libbase.dylib build/tests/lib/libmid.dylib build/tests/lib/libre.dylib build/tests/lib/plugin.dylib "$R/examples/lib/"
cp tests/dylib/*.c "$R/examples/lib/"
cp -r sdk/include "$R/sdk/"; cp build/libSystem.tbd "$R/sdk/"; cp README.md "$R/"
sed "s/@VERSION@/$V/" tools/release/ПРОЧТИ.txt > "$R/ПРОЧТИ.txt"
sed 's/$/\r/' tools/release/run_examples.bat > "$R/run_examples.bat"     # CRLF для cmd
(cd dist && zip -qr "macload-$V.zip" "macload-$V")
cp "$R/macload.exe" dist/macload.exe      # отдельным файлом — для macload --update
echo "dist/macload-$V.zip"
echo "dist/macload.exe"
