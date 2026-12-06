#!/bin/sh
# port — MacPorts-совместимая команда песочницы vdk: ставит пакеты через `vdk install`
while [ $# -gt 0 ]; do
    case "$1" in -*) shift ;; *) break ;; esac
done
cmd=$1
[ $# -gt 0 ] && shift
case "$cmd" in
install)
    rc=0
    for p in "$@"; do
        case "$p" in
        +* | -* | *=*) ;;
        *) "${VDK_EXE:-vdk}" install "$p" || rc=$? ;;
        esac
    done
    exit $rc ;;
installed)
    # весь список — одной записью: если читатель (GNU grep > /dev/null) закроет pipe на первой же строке,
    # мы уже закончили писать и не получим SIGPIPE (иначе `set -o pipefail` в скрипте считает порт непоставленным)
    out=
    for f in /opt/local/var/vdk/*.contents; do
        [ -e "$f" ] || continue
        b=${f##*/}
        out="$out  ${b%.contents} @installed (active)
"
    done
    if [ -n "$out" ]; then
        printf 'The following ports are currently installed:\n%s' "$out"
    else
        echo "None of the specified ports are installed."
    fi
    exit 0 ;;
version) echo "Version: 2.10.0" ;;
selfupdate | sync | clean | upgrade | select | reclaim | rev-upgrade | "") exit 0 ;;
*) echo "port: command '$cmd' is not supported in vdk" >&2; exit 1 ;;
esac
