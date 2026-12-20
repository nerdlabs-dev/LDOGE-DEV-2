#!/bin/bash
# Shows what's running, and how far litedoged and the explorer have got.
# Installed by contrib/setup-explorer-vm.sh.
DAEMON=@DAEMON@
DATA="@DATA_DIR@"
EXP="@EXPLORER_DIR@"
PORT=@EXPLORER_PORT@

running() { [ -f "$EXP/$1" ] && kill -0 "$(cat "$EXP/$1")" 2>/dev/null && echo "running" || echo "not running"; }

if pgrep -u "$USER" -x "$(basename "$DAEMON")" >/dev/null; then
    COUNT=$("$DAEMON" -datadir="$DATA" getblockcount 2>/dev/null)
    PEERS=$("$DAEMON" -datadir="$DATA" getconnectioncount 2>/dev/null)
    echo "litedoged:  running, ${COUNT:-still loading -} blocks, ${PEERS:-?} peers"
else
    echo "litedoged:  not running"
fi
echo "explorer:   $(running explorer.pid)  http://$(hostname -I | awk '{print $1}'):$PORT"
echo "updater:    $(running updater.pid)  last: $(grep -v '^$' "$EXP/sync.log" 2>/dev/null | tail -n 1)"
echo "MongoDB:    $(systemctl is-active mongod)"
