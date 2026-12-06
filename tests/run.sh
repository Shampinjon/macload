#!/bin/bash
# Прогон тестов: каждую программу собираем нативно под Linux (эталон),
# затем запускаем Mach-O-версии через macload.exe в Wine и сравниваем
# stdout и код возврата. 4 варианта: {dyld info, chained} × {родной адрес, -s}.
cd "$(dirname "$0")/.."
export WINEDEBUG=-all LANG=C.UTF-8   # иначе Wine прочтёт argv/окружение как ASCII
: "${WINEPREFIX:=$HOME/.wine-macload}"; export WINEPREFIX
mkdir -p "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}" 2>/dev/null   # без него Wine 9 (Ubuntu) падает
B=build; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
export MACLOAD_ROOT="$(winepath -w "$W/root" 2>/dev/null)"
unset HOME_MAC TMPDIR
pass=0; fail=0
ok()  { echo "  ok    $1"; pass=$((pass+1)); }
bad() { echo "  FAIL  $1"; fail=$((fail+1)); }

run_mac() {  # $1=macho, остальные — аргументы macload
    local m=$1; shift
    (cd "$W" && wine "$OLDPWD/$B/vdk.exe" "$@" "$OLDPWD/$m" a "b c" "в") 2>"$W/err"
}

for src in tests/*.c; do
    t=$(basename "$src" .c)
    case $t in crash|missing|chkstk|paths|process|macfile|getopt|uid) continue;; esac
    gcc -O1 -w -pthread -o "$W/$t.native" "$src" -lm || { bad "$t: нативная сборка"; continue; }
    exp=$(cd "$W" && MACLOAD_TEST=привет ./"$t.native" a "b c" "в"); expc=$?
    for v in "$t.macho" "$t.chained.macho"; do
        for flags in "" "-s"; do
            got=$(MACLOAD_TEST=привет run_mac "$B/tests/$v" $flags); gotc=$?
            name="$v ${flags:-   }"
            if [ "$got" == "$exp" ] && [ $gotc == $expc ]; then ok "$name"
            else bad "$name (код $gotc, ждали $expc)"; diff <(echo "$exp") <(echo "$got") | head -10; cat "$W/err"; fi
        done
    done
done

# Процессы: программа запускает сама себя по argv[0], поэтому кладём её
# в рабочий каталог и вызываем по относительному пути (как .\prog в Windows)
gcc -O1 -w -o "$W/process.native" tests/process.c && exp=$(cd "$W" && ./process.native); expc=$?
for v in process.macho process.chained.macho; do
    cp "$B/tests/$v" "$W/$v"
    for flags in "" "-s"; do
        got=$(cd "$W" && timeout 300 wine "$OLDPWD/$B/vdk.exe" $flags "./$v" 2>"$W/err"); gotc=$?
        if [ "$got" == "$exp" ] && [ $gotc == $expc ]; then ok "$v ${flags:-   }"
        else bad "$v ${flags:-   } (код $gotc)"; diff <(echo "$exp") <(echo "$got") | head -10; cat "$W/err"; fi
    done
done

# FILE с раскладкой Apple (у Linux своя раскладка — сравниваем с ожидаемым)
exp_mf="fileno через поле: stdin 0, stdout 1, stderr 2
после записи: ошибка 0, eof 0, буфер не виден: 1
прочитано макросом getc: abc
после конца: eof по полю 1, feof() 1
после clearerr: eof по полю 0"
for v in macfile.macho macfile.chained.macho; do
    out=$(run_mac "$B/tests/$v"); c=$?
    [ "$out" == "$exp_mf" ] && [ $c == 0 ] && ok "$v" || { bad "$v (код $c)"; diff <(echo "$exp_mf") <(echo "$out"); cat "$W/err"; }
done

# Падение: должен быть понятный отчёт с символом и код 128+SIGSEGV
run_mac "$B/tests/crash.macho" >/dev/null; c=$?
grep -qE "_(main|walk_bad_pointer)\+0x" "$W/err" && [ $c == 139 ] && ok "crash: отчёт '$(head -c 90 < <(grep macload "$W/err"))…'" || { bad "crash (код $c)"; cat "$W/err"; }

# Нереализованная функция: заглушка называет её по имени
out=$(run_mac "$B/tests/missing.chained.macho"); c=$?
grep -q "нереализованная функция _swapon" "$W/err" && [ "$out" == "до swapon" ] && [ $c == 134 ] \
    && ok "missing: $(grep -o 'нереализованная.*' "$W/err")" || { bad "missing (код $c)"; cat "$W/err"; }

# Песочница путей macOS (корень — во временном каталоге)
exp_paths="/tmp и /private/tmp — одно место: 'через /tmp'
лежит в <корень>\\tmp: 1
удалён через /var/tmp: 1
realpath(/tmp) = /tmp
realpath(/tmp/../tmp/./) = /tmp
realpath(//usr/../../../tmp) = /tmp
realpath(/../../etc) = /etc
realpath(/) = /
chdir(/tmp) -> getcwd = /tmp
chdir(/) -> getcwd = /
chdir(/opt/local) -> getcwd = /opt/local
запуск снаружи -> старт в домашней папке: 1
cd в путь Windows снаружи -> getcwd с '/': 1
HOME = /Users/<USER>: 1, TMPDIR = /tmp/
HOME существует: 1, /Users — каталог: 1
файл из HOME лежит внутри корня: 1
/../../../../файл остался в корне: 1
cd .. из / -> getcwd = /
../../../файл из /tmp остался в корне: 1
openat(/, ../../файл) остался в корне: 1
снаружи: чтение 'не трогать'
снаружи: unlink -1 (EPERM 1), fopen w 0, open O_WRONLY 0, rename -1, chmod -1, новый файл 0, mkdir -1, access W_OK -1
снаружи файл цел: 'не трогать', outside2 нет: 1
внутрь переносить снаружи нельзя, наружу изнутри тоже: 1
через ссылку из песочницы наружу: запись 0
mkdir /usr/bin: -1 (EACCES 1), fopen /bin/x: 0, /BIN/x: 0, rmdir /usr: -1, /sbin/x: 0
/usr/local можно: 0, rmdir /usr/local: -1, /usr/localx: -1
корень песочницы удалить нельзя: 1, /dev/null пишется: 1
/Volumes нет (реальные диски недоступны): 1
/dev/null: открылся 1, запись 1"
for v in paths.macho paths.chained.macho; do
    printf 'не трогать' > "$W/outside.txt"; mkdir -p "$W/outdir" "$W/root/usr/local"; rm -f "$W/root/escape"
    ln -s "$W/outdir" "$W/root/escape"
    out=$(run_mac "$B/tests/$v"); c=$?
    [ -e "$W/outdir/x.txt" ] && out="$out
ЗАПИСАНО НАРУЖУ через ссылку"
    [ "$out" == "$exp_paths" ] && [ $c == 0 ] && ok "$v" || { bad "$v (код $c)"; diff <(echo "$exp_paths") <(echo "$out"); cat "$W/err"; }
done

# Библиотеки: @rpath, реэкспорт, слабые импорты, TLS в dylib, порядок конструкторов, dlopen
exp_dyl="конструктор libbase
конструктор libmid (libbase уже готова: base_counter=11)
конструктор программы
mid_twice(21) = 42
base_add через реэкспорт libre: 5, re_marker = 1
данные из dylib: base_name = libbase, base_counter = 11
слабый импорт из отсутствующей слабой библиотеки: NULL
колбэк из dylib в программу: 16
TLS в dylib: 5003 5006 5009 5012 | главный поток: 42
конструктор плагина
dlopen(plugin): ok
plugin_entry(3) = 307
повторный dlopen — тот же дескриптор: 1
dlsym(RTLD_DEFAULT, mid_twice) совпадает: 1
dlsym несуществующего: NULL, dlerror есть: 1, второй раз пусто: 1
dlopen несуществующего: NULL
dladdr(base_add): 1, файл libbase.dylib: 1, имя: base_add
образов загружено: 5
_NSGetExecutablePath: 0, оканчивается на .macho: 1"
for v in dyltest.macho dyltest.chained.macho; do
    for flags in "" "-s"; do
        out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" $flags "$OLDPWD/$B/tests/$v" 2>"$W/err"); c=$?
        [ "$out" == "$exp_dyl" ] && [ $c == 0 ] && ok "$v ${flags:-   }" || { bad "$v $flags (код $c)"; diff <(echo "$exp_dyl") <(echo "$out"); cat "$W/err"; }
    done
done

# Нет обязательной библиотеки — понятная ошибка, как у dyld
mkdir -p "$W/nolib" && cp "$B/tests/dyltest.macho" "$W/nolib/"
(cd "$W" && wine "$OLDPWD/$B/vdk.exe" "$W/nolib/dyltest.macho") >/dev/null 2>"$W/err"; c=$?
grep -q "Library not loaded: @rpath/libmid.dylib" "$W/err" && [ $c == 1 ] && ok "нет библиотеки: $(head -1 "$W/err" | cut -c1-60)" || { bad "нет библиотеки (код $c)"; cat "$W/err"; }

# getopt / getopt_long: поведение BSD (macOS)
exp_getopt="короткие: [a] [b=val] [c=file] | optind 5, остаток: x -a
склейка и --: [a] [b=-bz] | optind 4, остаток: -a
ошибки: [?] [?] | optind 3, остаток:
ошибки с ':': [?] [:] | optind 3, остаток:
одиночный -: | optind 1, остаток: - -a
длинные: [0 ] [111 =out] [67 ] [67 =auto] [111 =o2] [110 =3] [63 ] [63 ] | flag 7, optind 12, остаток: file1 file2 -z
long_only: [0 ] [111 =f] | flag 7"
for v in getopt.macho getopt.chained.macho; do
    out=$(run_mac "$B/tests/$v"); c=$?
    [ "$out" == "$exp_getopt" ] && [ $c == 0 ] && ok "$v" || { bad "$v (код $c)"; diff <(echo "$exp_getopt") <(echo "$out"); cat "$W/err"; }
done

# sudo песочницы: ставится сам, пароль alpine, под ним uid 0
mkdir -p "$W/root/usr/local/bin"; cp "$B/tests/uid.macho" "$W/root/usr/local/bin/uidtest"
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" uidtest 2>"$W/err")
[ "$out" == "uid=501 euid=501 gid=20 имя=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" uidtest 2>/dev/null | sed 's/.*имя=\([^ ]*\).*/\1/') SUDO_USER задан: 0" ] && [ -f "$W/root/usr/bin/sudo" ] \
    && ok "без sudo: uid 501, sudo поставлен в /usr/bin" || { bad "без sudo: '$out'"; cat "$W/err"; }
out=$(cd "$W" && printf 'alpine\n' | wine "$OLDPWD/$B/vdk.exe" sudo -S -k uidtest 2>"$W/err"); c=$?
[ "$out" == "uid=0 euid=0 gid=0 имя=root SUDO_USER задан: 1" ] && [ $c == 0 ] && ok "sudo с паролем alpine: root" \
    || { bad "sudo: '$out' код $c"; cat "$W/err"; }
out=$(cd "$W" && printf 'a\nb\nc\n' | wine "$OLDPWD/$B/vdk.exe" sudo -S -k uidtest 2>&1); c=$?
[ "$(echo "$out" | grep -c 'Sorry, try again.')" == 2 ] && echo "$out" | grep -q "3 incorrect password attempts" && \
    ! echo "$out" | grep -q uid= && [ $c == 1 ] && ok "sudo с неверным паролем: 3 попытки, отказ" || { bad "sudo неверный: '$out' код $c"; }
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" sudo -k -n uidtest 2>&1 </dev/null); c=$?
[ "$out" == "sudo: a password is required" ] && [ $c == 1 ] && ok "sudo -n без пароля: отказ" || bad "sudo -n: '$out' код $c"
# sysutils: xcode-select, plutil, arch, system_profiler
VDK="$OLDPWD/$B/vdk.exe"
mkdir -p "$W/root/tmp"
cat > "$W/root/tmp/t.plist" <<'PL'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Name</key>
	<string>a &amp; b</string>
	<key>List</key>
	<array>
		<integer>5</integer>
		<true/>
	</array>
	<key>Sub</key>
	<dict>
		<key>Path</key>
		<string>old</string>
	</dict>
</dict>
</plist>
PL
out=$(cd "$W" && wine "$VDK" plutil -lint /tmp/t.plist 2>&1)
[ "$out" == "/tmp/t.plist: OK" ] && ok "plutil -lint" || bad "plutil -lint: '$out'"
out=$(cd "$W" && wine "$VDK" plutil -p /tmp/t.plist 2>&1 | tr -d '\r')
echo "$out" | grep -q '"Name" => "a & b"' && echo "$out" | grep -q '0 => 5' && echo "$out" | grep -q '1 => true' && ok "plutil -p" || bad "plutil -p: '$out'"
(cd "$W" && wine "$VDK" plutil -replace Sub.Path -string 'Firmware/x.im4p' /tmp/t.plist >/dev/null 2>&1; wine "$VDK" plutil -insert Sub.New -integer 7 /tmp/t.plist >/dev/null 2>&1)
out=$(cd "$W" && wine "$VDK" plutil -extract Sub xml1 -o - /tmp/t.plist 2>&1 | tr -d '\r')
echo "$out" | grep -q '<string>Firmware/x.im4p</string>' && echo "$out" | grep -q '<integer>7</integer>' && ok "plutil -replace/-insert/-extract" || bad "plutil replace: '$out'"
out=$(cd "$W" && wine "$VDK" plutil -type List.0 /tmp/t.plist 2>&1 | tr -d '\r')
[ "$out" == "integer" ] && ok "plutil -type по пути с индексом" || bad "plutil -type: '$out'"
out=$(cd "$W" && wine "$VDK" xcode-select -p 2>&1); c=$?
[ $c == 2 ] && echo "$out" | grep -q "unable to get active developer directory" && ok "xcode-select -p без инструментов: код 2" || bad "xcode-select: '$out' код $c"
mkdir -p "$W/root/opt/local/bin"; : > "$W/root/opt/local/bin/clang-mp-18"
out=$(cd "$W" && wine "$VDK" xcode-select -p 2>&1 | tr -d '\r'); [ "$out" == "/opt/local" ] && ok "xcode-select -p видит компилятор MacPorts" || bad "xcode-select mp: '$out'"
rm -f "$W/root/opt/local/bin/clang-mp-18"
mkdir -p "$W/root/opt/local/var/vdk"; for pn in clang-18 gmake cctools ld64 git gawk; do : > "$W/root/opt/local/var/vdk/$pn.contents"; done
out=$(cd "$W" && wine "$VDK" xcode-select --install 2>&1); c=$?
[ $c == 1 ] && echo "$out" | grep -q "already installed" && ok "xcode-select --install: всё уже стоит -> код 1" || bad "xcode-select --install: '$out' код $c"
rm -f "$W"/root/opt/local/var/vdk/{clang-18,gmake,cctools,ld64,git,gawk}.contents
out=$(cd "$W" && wine "$VDK" arch 2>&1 | tr -d '\r'); [ "$out" == "i386" ] && ok "arch" || bad "arch: '$out'"
out=$(cd "$W" && wine "$VDK" system_profiler SPSoftwareDataType 2>&1); echo "$out" | grep -q "macOS 26.0" && ok "system_profiler SPSoftwareDataType" || bad "system_profiler: '$out'"
# port (MacPorts-совместимая команда) ставится как скрипт
(cd "$W" && wine "$VDK" sw_vers >/dev/null 2>&1)
cmp -s tools/port.sh "$W/root/opt/local/bin/port" && ok "port: скрипт установлен в /opt/local/bin" || bad "port: скрипт не совпадает"
# SDK для компилятора ставится с заголовками и libSystem.tbd
(cd "$W" && wine "$VDK" sw_vers >/dev/null 2>&1)
SDKD="$W/root/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"
[ -f "$SDKD/usr/include/stdio.h" ] && [ -f "$SDKD/usr/lib/libSystem.tbd" ] && [ -f "$SDKD/SDKSettings.json" ] && ok "SDK: заголовки и libSystem.tbd установлены" || bad "SDK не установлен"
# запись stdio в закрытый pipe: SIGPIPE (код 141, тихо), как на macOS
cat > "$W/pp.c" <<'PP'
#include <stdio.h>
int main(void){ for (int i=0;i<200000;i++) { if (printf("line %d\n", i) < 0) { fprintf(stderr, "write failed\n"); return 3; } } fflush(stdout); return 0; }
PP
clang -target x86_64-apple-macos11 -O1 -g0 -ffreestanding -nostdlibinc -isystem sdk/include -c "$W/pp.c" -o "$W/pp.o" && \
  ld64.lld-18 -arch x86_64 -platform_version macos 11.0 11.0 -L "$B" -lSystem -o "$W/pp.macho" "$W/pp.o"
(cd "$W" && wine "$OLDPWD/$B/vdk.exe" "$W/pp.macho" 2>"$W/pp.err" | head -n 1 >/dev/null; echo "${PIPESTATUS[0]}" > "$W/pp.code")
[ "$(cat "$W/pp.code")" == "141" ] && [ ! -s "$W/pp.err" ] && ok "stdio в закрытый pipe: SIGPIPE, код 141" || bad "pipe: код $(cat "$W/pp.code"), stderr '$(cat "$W/pp.err")'"
# профиль выделений памяти: MACLOAD_MEMPROF=1 показывает стек, который «сорит» памятью
cat > "$W/leak.c" <<'LK'
#include <stdlib.h>
#include <string.h>
static char *grow(size_t n) { char *p = malloc(n); memset(p, 1, n); return p; }
static void leaky(int i) { grow(1 << 20); (void)i; }
int main(void){ for (int i = 0; i < 100000; i++) leaky(i); return 0; }
LK
clang -target x86_64-apple-macos11 -O0 -fno-omit-frame-pointer -g0 -ffreestanding -nostdlibinc -isystem sdk/include -c "$W/leak.c" -o "$W/leak.o" && \
  ld64.lld-18 -arch x86_64 -platform_version macos 11.0 11.0 -L "$B" -lSystem -o "$W/leak.macho" "$W/leak.o"
out=$(cd "$W" && MACLOAD_MEMPROF=1 MACLOAD_MAX_MEM_MB=200 timeout 120 wine "$OLDPWD/$B/vdk.exe" "$W/leak.macho" 2>&1 | tr -d '\r')
echo "$out" | grep -q "заняла больше 200 МБ" && echo "$out" | grep -q "_leaky" && ok "потолок памяти и профиль выделений (стек _grow/_leaky)" || bad "memprof: '$(echo "$out" | head -8)'"
# глубина вложенных запусков: больше 200 — отказ (защита от размножения процессов)
out=$(cd "$W" && MACLOAD_DEPTH=200 wine "$VDK" sw_vers 2>&1 | tr -d '\r'); 
echo "$out" | grep -q "слишком глубокая" && ok "MACLOAD_DEPTH=200: запуск отклонён" || bad "depth: '$out'"
# xcrun: ld из MacPorts — скрипт-цикл на xcrun; подставляется ld64.lld, цикл обрывается
mkdir -p "$W/root/opt/local/bin" "$W/root/opt/local/libexec/llvm-18/bin"
printf '#!/bin/sh\nexec /usr/bin/xcrun ld "$@"\n' > "$W/root/opt/local/bin/ld"
cp "$B/tests/hello.macho" "$W/root/opt/local/libexec/llvm-18/bin/ld64.lld"
out=$(cd "$W" && wine "$VDK" xcrun --find ld 2>&1 | tr -d '\r')
[ "$out" == "/opt/local/libexec/llvm-18/bin/ld64.lld" ] && ok "xcrun --find ld -> ld64.lld из LLVM" || bad "xcrun find ld: '$out'"
rm -f "$W/root/opt/local/bin/ld"; rm -rf "$W/root/opt/local/libexec"
# sw_vers песочницы
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" sw_vers -productVersion 2>&1); c=$?
[ "$out" == "26.0" ] && ok "sw_vers -productVersion = 26.0" || bad "sw_vers: '$out' код $c"
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" sw_vers 2>&1)
echo "$out" | grep -q "ProductName:.*macOS" && echo "$out" | grep -q "BuildVersion:.*25A354" && ok "sw_vers без ключей: три строки" || bad "sw_vers 2: '$out'"
# sysctl песочницы: ставится сам, отвечает как Mac
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" sysctl -n hw.machine 2>&1); c=$?
[ "$out" == "x86_64" ] && [ -f "$W/root/usr/sbin/sysctl" ] && ok "sysctl: hw.machine = x86_64" || bad "sysctl: '$out' код $c"
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" sysctl kern.ostype nonexistent.key 2>&1); c=$?
echo "$out" | grep -q "kern.ostype: Darwin" && echo "$out" | grep -q "unknown oid" && [ $c == 1 ] && ok "sysctl: имя: значение и ошибка неизвестного" || bad "sysctl 2: '$out' код $c"
# смена пароля sudo: после неё alpine не подходит, новый подходит
out=$(cd "$W" && printf 'alpine\nнов1\nнов1\n' | wine "$OLDPWD/$B/vdk.exe" sudo -S -k --set-password 2>&1); c=$?
echo "$out" | grep -q "пароль изменён" && [ $c == 0 ] && ok "sudo --set-password: пароль изменён" || bad "set-password: '$out' код $c"
out=$(cd "$W" && printf 'alpine\nalpine\nalpine\n' | wine "$OLDPWD/$B/vdk.exe" sudo -S -k uidtest 2>&1); c=$?
! echo "$out" | grep -q uid= && [ $c == 1 ] && ok "после смены alpine не подходит" || bad "alpine после смены: '$out'"
out=$(cd "$W" && printf 'нов1\n' | wine "$OLDPWD/$B/vdk.exe" sudo -S -k uidtest 2>&1); c=$?
echo "$out" | grep -q "uid=0" && ok "новый пароль подходит" || bad "новый пароль: '$out' код $c"
rm -f "$W/root/usr/local/etc/macload-sudo"
# метка пароля общая для окна (MACLOAD_SESSION), а не для родителя: подоболочки скриптов не переспрашивают
out=$(cd "$W" && printf 'alpine\n' | MACLOAD_SESSION=4242 wine "$OLDPWD/$B/vdk.exe" sudo -S uidtest 2>&1)
out2=$(cd "$W" && MACLOAD_SESSION=4242 wine "$OLDPWD/$B/vdk.exe" sudo -n uidtest 2>&1 </dev/null)
echo "$out2" | grep -q "uid=0" && ok "sudo: пароль помнится на всё окно" || bad "метка окна: '$out2'"
(cd "$W" && MACLOAD_SESSION=4242 wine "$OLDPWD/$B/vdk.exe" sudo -K >/dev/null 2>&1 </dev/null)

# команды vdk: version, help, info, старые ключи; обёртка /usr/bin/vdk
V=$(cat VERSION)
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" version 2>&1 | tr -d '\r' | head -1)
[[ "$out" == "vdk $V"* ]] && ok "vdk version" || bad "vdk version: '$out'"
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" --version 2>&1 | tr -d '\r' | head -1)
[[ "$out" == "macload $V"* ]] && ok "--version по-старому (для --update версий до 0.0.6)" || bad "--version: '$out'"
out=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" help 2>&1 | tr -d '\r'); c=$?
echo "$out" | grep -q "vdk install пакет" && echo "$out" | grep -q "vdk update" && ok "vdk help" || bad "vdk help: '$out'"
a=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" info "$OLDPWD/$B/tests/hello.macho" 2>&1 | tr -d '\r')
b=$(cd "$W" && wine "$OLDPWD/$B/vdk.exe" --dump "$OLDPWD/$B/tests/hello.macho" 2>&1 | tr -d '\r')
[ -n "$a" ] && [ "$a" == "$b" ] && ok "vdk info = --dump" || bad "vdk info"
grep -q 'exec "$VDK_EXE"' "$W/root/usr/bin/vdk" && ok "/usr/bin/vdk поставлен в песочницу" || bad "нет /usr/bin/vdk"
# файл после обновления старой версией называется macload.exe: переименуется в vdk.exe
mkdir -p "$W/old"; cp "$B/vdk.exe" "$W/old/macload.exe"
(cd "$W/old" && wine ./macload.exe info "$OLDPWD/$B/tests/hello.macho" >/dev/null 2>&1) || true
[ -f "$W/old/vdk.exe" ] && [ ! -f "$W/old/macload.exe" ] && ok "macload.exe переименовывается в vdk.exe" || bad "переименование macload.exe: $(ls $W/old)"

# MacPorts: поддельное зеркало (листинг каталога + .tbz2): зависимость @pkgdep, ссылки как копии, +CONTENTS
M="$W/mirror"; mkdir -p "$M/pkg" "$M/dep" "$W/mpk/opt/local/bin" "$W/mpk/opt/local/lib" "$W/mpd/opt/local/lib"
printf 'dep-payload' > "$W/mpd/opt/local/lib/libdep.1.dylib"
ln -sf libdep.1.dylib "$W/mpd/opt/local/lib/libdep.dylib"
printf '@name dep-2.0_1\n@pkgdep none-0_0\n' > "$W/mpd/+CONTENTS"
printf '@name pkg-1.0_0\n@pkgdep dep-2.0_1\n' > "$W/mpk/+CONTENTS"
cp "$B/tests/hello.macho" "$W/mpk/opt/local/bin/hello"
ln -sf hello "$W/mpk/opt/local/bin/hi"
ln -sf /opt/local/lib/libdep.dylib "$W/mpk/opt/local/lib/libabs.dylib"
(cd "$W/mpd" && tar -cjf "$M/dep/dep-2.0_1.darwin_25.x86_64.tbz2" ./+CONTENTS ./opt)
(cd "$W/mpk" && tar -cjf "$M/pkg/pkg-1.0_0.darwin_25.x86_64.tbz2" ./+CONTENTS ./opt)
(cd "$W/mpk" && tar -cjf "$M/pkg/pkg-0.9_0.darwin_25.x86_64.tbz2" ./+CONTENTS ./opt)
(cd "$M" && for d in pkg dep; do (cd $d; { echo '<html><body>'; for f in *.tbz2; do echo "<a href=\"${f//+/%2B}\">$f</a>"; done; echo '</body></html>'; } > index.html); done)
PORT=$((20000 + RANDOM % 20000))
(cd "$M" && exec python3 -m http.server $PORT --bind 127.0.0.1 >/dev/null 2>&1) & SRV=$!
for i in 1 2 3 4 5 6 7 8 9 10; do curl -s -o /dev/null "http://127.0.0.1:$PORT/pkg/" && break; sleep 0.3; done
out=$(cd "$W" && MACLOAD_MACPORTS_MIRROR="http://127.0.0.1:$PORT" wine "$OLDPWD/$B/vdk.exe" install pkg 2>&1 | tr -d '\r'); c=$?
R="$W/root/opt/local"
[ -f "$R/bin/hello" ] && [ -f "$R/bin/hi" ] && [ -f "$R/lib/libdep.1.dylib" ] && [ -f "$R/lib/libdep.dylib" ] && [ -f "$R/lib/libabs.dylib" ] \
    && [ ! -e "$R/+CONTENTS" ] && [ -f "$R/var/vdk/pkg.contents" ] && [ -f "$R/var/vdk/dep.contents" ] \
    && echo "$out" | grep -q "версия 1.0_0" && ok "MacPorts: пакет, зависимость, ссылки-копии, самая новая версия" \
    || { bad "MacPorts install: код $c"; echo "$out"; ls -R "$R" 2>&1 | head -20; }
out=$(cd "$W" && MACLOAD_BREW_REGISTRY="http://127.0.0.1:$PORT" MACLOAD_MACPORTS_MIRROR="http://127.0.0.1:$PORT" wine "$OLDPWD/$B/vdk.exe" install nosuch 2>&1 | tr -d '\r')
echo "$out" | grep -q "нет в MacPorts" && ok "MacPorts: несуществующий порт определяется" || bad "MacPorts nosuch: '$out'"
kill $SRV 2>/dev/null; wait $SRV 2>/dev/null

# ___chkstk_darwin: регистры сохранены, 256 КБ стека прощупаны без падения
for v in chkstk.macho chkstk.chained.macho; do
    out=$(run_mac "$B/tests/$v"); c=$?
    [ "$out" == "chkstk: rax до=0x40000 после=0x40000" ] && [ $c == 0 ] && ok "$v" || { bad "$v: '$out' код $c"; cat "$W/err"; }
done

echo "итого: $pass ok, $fail fail"
[ $fail == 0 ]
