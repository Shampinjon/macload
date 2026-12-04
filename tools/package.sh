#!/bin/bash
# Собирает релиз: tools/package.sh  ->  dist/vdk-<версия>.zip, dist/vdk.exe и dist/macload.exe
# Версия берётся из файла VERSION; её же macload сообщает в --version и
# сравнивает с тегами релизов при --update.
set -e
cd "$(dirname "$0")/.."
V=${1:-$(cat VERSION)}; R=dist/vdk-$V
make -s
rm -rf "$R" "dist/vdk-$V.zip"; mkdir -p "$R/examples" "$R/sdk"
cp build/vdk.exe "$R/" && x86_64-w64-mingw32-strip "$R/vdk.exe"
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
(cd dist && zip -qr "vdk-$V.zip" "vdk-$V")
cp "$R/vdk.exe" dist/vdk.exe              # отдельным файлом — для vdk update
cp "$R/vdk.exe" dist/macload.exe          # то же под старым именем: его ищет --update версий до 0.0.6
echo "dist/vdk-$V.zip"
echo "dist/vdk.exe"; echo "dist/macload.exe"
