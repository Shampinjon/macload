#!/bin/sh
# Генерирует libSystem.tbd из таблиц F(...) в исходниках (список файлов — первый аргумент).
# Так линковщик ld64.lld знает, какие символы «экспортирует» наша libSystem.
# Второй аргумент (необязательный): лишние символы через запятую — для
# проверки, что вызов нереализованной функции ловится заглушкой.
set -e
src="$1"
syms=$(grep -ohE 'F\(_[A-Za-z0-9_$]+,' $src | sed 's/^F(//; s/,$//' | sort -u | sed "s/.*/'&'/" | paste -sd, - | sed 's/,/, /g')
# Варианты Apple с суффиксами: загрузчик сводит их к базовой функции,
# но линковщику нужно знать сами имена (их используют заголовки SDK).
aliases="'_fopen\$DARWIN_EXTSN', '_fdopen\$DARWIN_EXTSN', '_realpath\$DARWIN_EXTSN', '_select\$1050', '_pselect\$1050'"

cat <<TBD
--- !tapi-tbd
tbd-version: 4
targets: [ x86_64-macos ]
install-name: '/usr/lib/libSystem.B.dylib'
current-version: 1311
exports:
  - targets: [ x86_64-macos ]
    symbols: [ dyld_stub_binder, $syms, $aliases${2:+, $2} ]
...
TBD
