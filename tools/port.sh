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
    n=0
    for f in /opt/local/var/vdk/*.contents; do
        [ -e "$f" ] || continue
        [ $n = 0 ] && echo "The following ports are currently installed:"
        n=1
        b=${f##*/}
        echo "  ${b%.contents} @installed (active)"
    done
    [ $n = 0 ] && echo "None of the specified ports are installed."
    exit 0 ;;
version) echo "Version: 2.10.0" ;;
selfupdate | sync | clean | upgrade | select | reclaim | rev-upgrade | "") exit 0 ;;
*) echo "port: command '$cmd' is not supported in vdk" >&2; exit 1 ;;
esac
