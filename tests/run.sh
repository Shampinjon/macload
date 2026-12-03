#!/bin/bash
# Прогон тестов: каждую программу собираем нативно под Linux (эталон),
# затем запускаем Mach-O-версии через macload.exe в Wine и сравниваем
# stdout и код возврата. 4 варианта: {dyld info, chained} × {родной адрес, -s}.
cd "$(dirname "$0")/.."
export WINEDEBUG=-all LANG=C.UTF-8   # иначе Wine прочтёт argv/окружение как ASCII
: "${WINEPREFIX:=$HOME/.wine-macload}"; export WINEPREFIX
mkdir -p "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}" 2>/dev/null   # без него Wine 9 (Ubuntu) падает
B=build; W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
pass=0; fail=0
ok()  { echo "  ok    $1"; pass=$((pass+1)); }
bad() { echo "  FAIL  $1"; fail=$((fail+1)); }

run_mac() {  # $1=macho, остальные — аргументы macload
    local m=$1; shift
    (cd "$W" && wine "$OLDPWD/$B/macload.exe" "$@" "$OLDPWD/$m" a "b c" "в") 2>"$W/err"
}

for src in tests/*.c; do
    t=$(basename "$src" .c)
    case $t in crash|missing|chkstk) continue;; esac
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

# Падение: должен быть понятный отчёт с символом и код 128+SIGSEGV
run_mac "$B/tests/crash.macho" >/dev/null; c=$?
grep -qE "_(main|walk_bad_pointer)\+0x" "$W/err" && [ $c == 139 ] && ok "crash: отчёт '$(head -c 90 < <(grep macload "$W/err"))…'" || { bad "crash (код $c)"; cat "$W/err"; }

# Нереализованная функция: заглушка называет её по имени
out=$(run_mac "$B/tests/missing.chained.macho"); c=$?
grep -q "нереализованная функция _fork" "$W/err" && [ "$out" == "до fork" ] && [ $c == 134 ] \
    && ok "missing: $(grep -o 'нереализованная.*' "$W/err")" || { bad "missing (код $c)"; cat "$W/err"; }

# ___chkstk_darwin: регистры сохранены, 256 КБ стека прощупаны без падения
for v in chkstk.macho chkstk.chained.macho; do
    out=$(run_mac "$B/tests/$v"); c=$?
    [ "$out" == "chkstk: rax до=0x40000 после=0x40000" ] && [ $c == 0 ] && ok "$v" || { bad "$v: '$out' код $c"; cat "$W/err"; }
done

echo "итого: $pass ok, $fail fail"
[ $fail == 0 ]
