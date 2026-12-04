#!/bin/sh
# bin2c.sh файл имя > файл.c — массив байтов для встраивания в macload.exe
set -e
echo "/* создано tools/bin2c.sh из $1 */"
echo "const unsigned char $2[] = {"
od -An -v -tu1 "$1" | sed 's/^ *//; s/  */,/g; s/$/,/'
echo "};"
echo "const unsigned $2_len = sizeof $2;"
