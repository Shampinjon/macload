#!/bin/sh
# Генерирует libSystem.tbd из таблиц F(...) в исходниках (список файлов — первый аргумент).
# Так линковщик ld64.lld знает, какие символы «экспортирует» наша libSystem.
# Второй аргумент (необязательный): лишние символы через запятую — для
# проверки, что вызов нереализованной функции ловится заглушкой.
set -e
src="$1"
syms=$(sed -n 's/^[[:space:]]*F(\([A-Za-z0-9_]*\),.*/\1/p' $src | paste -sd, - | sed 's/,/, /g')
cat <<TBD
--- !tapi-tbd
tbd-version: 4
targets: [ x86_64-macos ]
install-name: '/usr/lib/libSystem.B.dylib'
current-version: 1311
exports:
  - targets: [ x86_64-macos ]
    symbols: [ dyld_stub_binder, $syms${2:+, $2} ]
...
TBD
