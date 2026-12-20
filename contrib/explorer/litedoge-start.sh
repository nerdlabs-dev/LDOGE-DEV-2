#!/bin/bash
# Starts LiteDoge: litedoged, the explorer website and the block updater.
# Installed by contrib/setup-explorer-vm.sh; running it twice is harmless.
DAEMON=@DAEMON@
DATA="@DATA_DIR@"
EXP="@EXPLORER_DIR@"
NODE="@NODE@"
PORT=@EXPLORER_PORT@

cd "$EXP" || exit 1
running() { [ -f "$1" ] && kill -0 "$(cat "$1")" 2>/dev/null; }

if pgrep -u "$USER" -x "$(basename "$DAEMON")" >/dev/null; then
    echo "litedoged:  already running"
else
    "$DAEMON" -datadir="$DATA" -daemon >/dev/null \
        && echo "litedoged:  started (it takes a few minutes to load before it answers)"
fi

if running explorer.pid; then
    echo "explorer:   already running"
else
    [ -f explorer.log ] && mv -f explorer.log explorer.log.old
    "$NODE" scripts/prestart.js >> explorer.log 2>&1
    setsid nohup "$NODE" --stack-size=10000 ./bin/cluster >> explorer.log 2>&1 < /dev/null &
    echo $! > explorer.pid
    echo "explorer:   started - http://$(hostname -I | awk '{print $1}'):$PORT  (log: $EXP/explorer.log)"
fi

if running updater.pid; then
    echo "updater:    already running"
else
    # a lock left behind by an update that was cut off would block every later one
    for f in tmp/index.pid tmp/peers.pid; do
        [ -f "$f" ] && ! kill -0 "$(cat "$f")" 2>/dev/null && rm -f "$f"
    done
    [ -f sync.log ] && mv -f sync.log sync.log.old
    # new blocks every minute, peers every 5 minutes
    setsid nohup bash -c '
        n=0
        while true; do
            "$0" scripts/sync.js update
            [ $((n % 5)) = 0 ] && "$0" scripts/sync.js peers
            n=$((n + 1))
            sleep 60
        done' "$NODE" >> sync.log 2>&1 < /dev/null &
    echo $! > updater.pid
    echo "updater:    started - new blocks every minute, peers every 5  (log: $EXP/sync.log)"
fi
