#!/bin/bash
# Stops the block updater, the explorer website and litedoged, in that order.
# Installed by contrib/setup-explorer-vm.sh.
DAEMON=@DAEMON@
DATA="@DATA_DIR@"
EXP="@EXPLORER_DIR@"

cd "$EXP" || exit 1

stop_group() {   # $1 = pid file, $2 = name
    if [ -f "$1" ] && kill -0 "$(cat "$1")" 2>/dev/null; then
        local pid
        pid=$(cat "$1")
        # each was started in its own process group, so this stops its children too
        kill -INT -- -"$pid" 2>/dev/null || kill -INT "$pid"
        for i in $(seq 1 30); do kill -0 "$pid" 2>/dev/null || break; sleep 1; done
        kill -0 "$pid" 2>/dev/null && kill -9 -- -"$pid" 2>/dev/null
        echo "$2 stopped"
    else
        echo "$2 not running"
    fi
    rm -f "$1"
}

stop_group updater.pid  "updater:   "
rm -f tmp/index.pid tmp/peers.pid
stop_group explorer.pid "explorer:  "

NAME=$(basename "$DAEMON")
if pgrep -u "$USER" -x "$NAME" >/dev/null; then
    echo -n "litedoged:  stopping (it saves its data first, this can take a minute)..."
    "$DAEMON" -datadir="$DATA" stop >/dev/null 2>&1 || pkill -INT -u "$USER" -x "$NAME"
    for i in $(seq 1 300); do pgrep -u "$USER" -x "$NAME" >/dev/null || break; sleep 1; done
    if pgrep -u "$USER" -x "$NAME" >/dev/null; then
        echo " still running after 5 minutes, see: tail $DATA/debug.log"
    else
        echo " stopped"
    fi
else
    echo "litedoged:  not running"
fi
