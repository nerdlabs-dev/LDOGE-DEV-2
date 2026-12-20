#!/usr/bin/env bash
# One-command setup for a LiteDoge explorer server on Ubuntu 22.04 / 24.04.
#
# Installs:
#   - litedoged, built from source (branch modern)
#   - MongoDB 8.0 (the explorer's database; runs as a system service)
#   - Node.js 24 and the explorer (nerdlabs-dev/eiquidus-lab, with its LiteDoge
#     settings and look)
#   - three scripts in your home folder to run it all by hand:
#       ~/litedoge-start.sh   starts litedoged, the explorer website and the
#                             block updater (new blocks every minute)
#       ~/litedoge-stop.sh    stops all three cleanly
#       ~/litedoge-status.sh  shows what's running and how far it has synced
#     Nothing starts by itself at boot unless you ask for it (AUTOSTART=1).
#
# It can share a server with the FlapX explorer: LiteDoge uses its own
# database (litedoge-explorerdb), website port (3002), pm2 name
# (litedoge-explorer) and folder (~/litedoge-explorer).
#
# Run it as your normal user (not root); it asks for sudo when it needs it:
#
#   bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
#
# Safe to run again: it updates and rebuilds litedoged and the explorer, keeps
# your existing litedoge.conf, settings.json and passwords, and restarts things.
#
# Optional settings, put in front of the command (e.g. ADDNODES="1.2.3.4" bash <(curl ...)):
#   ADDNODES="ip1 ip2"     extra peers to add to litedoge.conf (first run only), e.g. your caught-up node
#   LDOGE_BRANCH=...       LDOGE-DEV-2 branch to build (default: modern)
#   EXPLORER_PORT=3002     port the explorer website listens on (default: the one already
#                          in settings.json, or 3002 on a new install)
#   SKIP_EXPLORER=1        only set up litedoged
#   AUTOSTART=1            run things automatically instead: litedoged as a systemd
#                          service and the explorer under pm2 (both start at boot),
#                          with the block updater in cron
#   JOBS=4                 compile with this many jobs at once (default: one per CPU,
#                          fewer if memory is short; check with: nproc; free -m)
set -euo pipefail

LDOGE_REPO="${LDOGE_REPO:-https://github.com/nerdlabs-dev/LDOGE-DEV-2}"
LDOGE_BRANCH="${LDOGE_BRANCH:-modern}"
EXPLORER_REPO="${EXPLORER_REPO:-https://github.com/nerdlabs-dev/eiquidus-lab}"
EXPLORER_PORT="${EXPLORER_PORT:-}"   # empty: keep the port in settings.json, or 3002 on a new install
ADDNODES="${ADDNODES:-}"
AUTOSTART="${AUTOSTART:-}"

SRC_DIR="$HOME/ldoge-dev-2"
DATA_DIR="$HOME/.litedoge"
CONF="$DATA_DIR/litedoge.conf"
EXPLORER_DIR="$HOME/litedoge-explorer"
EXPLORER_NAME="litedoge-explorer"   # pm2 process name, as in the settings template
COIN_TEMPLATE="coins/litedoge.settings.json.template"
DAEMON=litedoged
RPC_PORT=17015
P2P_PORT=17014

step() { printf '\n\033[1;36m==> %s\033[0m\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die()  { printf '\n\033[1;31mERROR: %s\033[0m\n' "$*" >&2; exit 1; }

# ---------------------------------------------------------------- checks
[ "$(id -u)" -ne 0 ] || die "Run this as your normal user, not root (it uses sudo when needed)."
command -v sudo >/dev/null || die "sudo is not installed."
. /etc/os-release
case "${ID:-}:${VERSION_CODENAME:-}" in
    ubuntu:noble|ubuntu:jammy) ;;
    *) die "This script supports Ubuntu 22.04 (jammy) and 24.04 (noble); this is ${PRETTY_NAME:-unknown}." ;;
esac
ARCH="$(uname -m)"
if [ -z "${SKIP_EXPLORER:-}" ] && [ "$ARCH" = "x86_64" ] && ! grep -qw avx /proc/cpuinfo; then
    die "This CPU does not report AVX, which MongoDB 5.0+ needs (it would crash with 'Illegal instruction').
       On Proxmox/KVM set the VM's CPU type to 'host' (or x86-64-v3), restart the VM and run this again."
fi
sudo -v   # ask for the password once, up front
if [ -z "$EXPLORER_PORT" ]; then
    EXPLORER_PORT=$(python3 - "$EXPLORER_DIR/settings.json" <<'PY' 2>/dev/null || true
import re, sys
s = open(sys.argv[1]).read()
m = re.search(r'"webserver"\s*:\s*\{[^}]*?"port"\s*:\s*(\d+)', s, re.S)
print(m.group(1) if m else "")
PY
)
    EXPLORER_PORT=${EXPLORER_PORT:-3002}
fi

MEM_MB=$(awk '/MemTotal/ {print int($2/1024)}' /proc/meminfo)
# Compile jobs: one per CPU, as long as there's ~900 MB of free memory for
# each (the biggest LiteDoge files need about that much). JOBS=n overrides.
if [ -z "${JOBS:-}" ]; then
    AVAIL_MB=$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)
    JOBS=$(( AVAIL_MB / 900 )); [ "$JOBS" -ge 1 ] || JOBS=1
    [ "$JOBS" -le "$(nproc)" ] || JOBS=$(nproc)
fi

# ---------------------------------------------------------------- packages
step "Installing system packages"
sudo apt-get update -q
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q \
    build-essential git curl gnupg ca-certificates cron python3 openssl \
    libssl-dev libdb++-dev zlib1g-dev libminiupnpc-dev \
    libboost-system-dev libboost-filesystem-dev libboost-program-options-dev \
    libboost-thread-dev libboost-chrono-dev

# ---------------------------------------------------------------- litedoged
step "Building $DAEMON from $LDOGE_BRANCH"
if [ -d "$SRC_DIR/.git" ]; then
    git -C "$SRC_DIR" fetch -q --depth 1 origin "$LDOGE_BRANCH"
    git -C "$SRC_DIR" checkout -q -B "$LDOGE_BRANCH" FETCH_HEAD
else
    git clone -q --depth 1 -b "$LDOGE_BRANCH" "$LDOGE_REPO" "$SRC_DIR"
fi
note "commit $(git -C "$SRC_DIR" log -1 --format='%h %s')"
note "compiling with $JOBS job(s) ($(nproc) CPUs, ${MEM_MB} MB memory), this takes a few minutes..."
make -s -C "$SRC_DIR/src" -f makefile.unix -j"$JOBS" USE_UPNP=0 >/tmp/litedoged-build.log 2>&1 \
    || { tail -30 /tmp/litedoged-build.log; die "litedoged build failed (full log: /tmp/litedoged-build.log)"; }
strip "$SRC_DIR/src/$DAEMON"
BINARY_CHANGED=1
if [ -f /usr/local/bin/$DAEMON ] && cmp -s "$SRC_DIR/src/$DAEMON" /usr/local/bin/$DAEMON; then BINARY_CHANGED=0; fi
sudo install -m 755 "$SRC_DIR/src/$DAEMON" /usr/local/bin/$DAEMON

step "Configuring $DAEMON ($CONF)"
mkdir -p "$DATA_DIR"
if [ ! -f "$CONF" ]; then
    {
        echo "# Created by setup-explorer-vm.sh"
        echo "server=1"
        echo "listen=1"
        echo "rpcuser=litedogerpc"
        echo "rpcpassword=$(openssl rand -hex 24)"
        echo "rpcport=$RPC_PORT"
        echo "rpcallowip=127.0.0.1"
        echo "logtimestamps=1"
        for n in $ADDNODES; do echo "addnode=$n"; done
    } > "$CONF"
    chmod 600 "$CONF"
    note "created with a new random RPC password"
else
    note "keeping your existing litedoge.conf"
    grep -q '^server=1' "$CONF" || echo "server=1" >> "$CONF"
    grep -q '^rpcuser=' "$CONF" || echo "rpcuser=litedogerpc" >> "$CONF"
    grep -q '^rpcpassword=' "$CONF" || echo "rpcpassword=$(openssl rand -hex 24)" >> "$CONF"
fi
RPC_USER=$(sed -n 's/^rpcuser=//p' "$CONF" | tail -1)
RPC_PASS=$(sed -n 's/^rpcpassword=//p' "$CONF" | tail -1)

if [ -n "$AUTOSTART" ]; then
sudo tee /etc/systemd/system/$DAEMON.service >/dev/null <<EOF
[Unit]
Description=LiteDoge daemon
After=network-online.target
Wants=network-online.target

[Service]
User=$USER
ExecStart=/usr/local/bin/$DAEMON -datadir=$DATA_DIR -daemon=0
ExecStop=/usr/local/bin/$DAEMON -datadir=$DATA_DIR stop
Restart=on-failure
RestartSec=30
TimeoutStopSec=300
LimitNOFILE=8192

[Install]
WantedBy=multi-user.target
EOF
sudo systemctl daemon-reload
sudo systemctl enable -q $DAEMON
# A wallet already running on this data folder outside the service (started
# by hand, or litedoge-qt) holds its lock, and the service couldn't start.
# Stop litedoged cleanly so the service takes over (same chain, wallet and
# conf, nothing is lost); litedoge-qt has to be closed by hand.
if ! systemctl is-active -q $DAEMON; then
    if pgrep -u "$USER" -x litedoge-qt >/dev/null; then
        die "litedoge-qt is running. Close it (File > Exit) and run this again; litedoged takes over its data folder."
    fi
    if pgrep -u "$USER" -x $DAEMON >/dev/null; then
        note "$DAEMON is already running outside the service: stopping it so the service can take over"
        /usr/local/bin/$DAEMON -datadir="$DATA_DIR" stop >/dev/null 2>&1 \
            || "$SRC_DIR/src/$DAEMON" -datadir="$DATA_DIR" stop >/dev/null 2>&1 \
            || pkill -INT -u "$USER" -x $DAEMON || true
        for i in $(seq 1 150); do
            pgrep -u "$USER" -x $DAEMON >/dev/null || break
            [ "$i" -lt 150 ] || die "$DAEMON did not stop within 5 minutes; stop it yourself and run this again."
            sleep 2
        done
        note "stopped"
    fi
fi
if systemctl is-active -q $DAEMON; then
    if [ "$BINARY_CHANGED" = 1 ]; then note "restarting $DAEMON on the new build"; sudo systemctl restart $DAEMON; fi
else
    sudo systemctl start $DAEMON
fi
note "$DAEMON is $(systemctl is-active $DAEMON)"
else
    # Run by hand: take away the service an earlier AUTOSTART run made
    if [ -f /etc/systemd/system/$DAEMON.service ]; then
        note "removing the $DAEMON service (start it with ~/litedoge-start.sh now)"
        sudo systemctl disable -q --now $DAEMON 2>/dev/null || true
        sudo rm -f /etc/systemd/system/$DAEMON.service
        sudo systemctl daemon-reload
    fi
    if pgrep -u "$USER" -x $DAEMON >/dev/null; then
        if [ "$BINARY_CHANGED" = 1 ]; then
            note "$DAEMON is running the old build: run ~/litedoge-stop.sh then ~/litedoge-start.sh to switch"
        else
            note "$DAEMON is running"
        fi
    else
        note "$DAEMON is installed; it starts with ~/litedoge-start.sh"
    fi
fi

if command -v ufw >/dev/null && sudo ufw status | grep -q "Status: active"; then
    sudo ufw allow "$P2P_PORT/tcp" >/dev/null
    [ -n "${SKIP_EXPLORER:-}" ] || sudo ufw allow "$EXPLORER_PORT/tcp" >/dev/null
    if [ -n "${SKIP_EXPLORER:-}" ]; then note "opened port $P2P_PORT in ufw"; else note "opened ports $P2P_PORT and $EXPLORER_PORT in ufw"; fi
fi

if [ -n "${SKIP_EXPLORER:-}" ]; then
    step "Done ($DAEMON only)"
    if [ -n "$AUTOSTART" ]; then
        note "Status:  systemctl status $DAEMON   |   $DAEMON -datadir=$DATA_DIR getinfo   |   tail -f $DATA_DIR/debug.log"
    else
        note "Start:   $DAEMON -datadir=$DATA_DIR -daemon     Stop: $DAEMON -datadir=$DATA_DIR stop"
        note "Status:  $DAEMON -datadir=$DATA_DIR getinfo   |   tail -f $DATA_DIR/debug.log"
    fi
    exit 0
fi

# ---------------------------------------------------------------- MongoDB
step "Installing MongoDB 8.0"
if ! command -v mongod >/dev/null; then
    curl -fsSL https://pgp.mongodb.com/server-8.0.asc | sudo gpg --dearmor --yes -o /usr/share/keyrings/mongodb-server-8.0.gpg
    echo "deb [ arch=amd64,arm64 signed-by=/usr/share/keyrings/mongodb-server-8.0.gpg ] https://repo.mongodb.org/apt/ubuntu $VERSION_CODENAME/mongodb-org/8.0 multiverse" \
        | sudo tee /etc/apt/sources.list.d/mongodb-org-8.0.list >/dev/null
    sudo apt-get update -q
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q mongodb-org
else
    note "already installed ($(mongod --version | head -1))"
fi
sudo systemctl enable -q mongod
sudo systemctl start mongod
for i in $(seq 1 30); do
    mongosh --quiet --eval 'db.runCommand({ping:1}).ok' 2>/dev/null | grep -q 1 && break
    [ "$i" -lt 30 ] || die "MongoDB did not start (see: sudo journalctl -u mongod)"
    sleep 2
done

# ---------------------------------------------------------------- Node.js
step "Installing Node.js 24"
NODE_MAJOR=$(node -v 2>/dev/null | sed 's/^v\([0-9]*\).*/\1/' || true)
if [ -z "$NODE_MAJOR" ] || [ "$NODE_MAJOR" -lt 20 ]; then
    curl -fsSL https://deb.nodesource.com/setup_24.x | sudo -E bash - >/dev/null
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q nodejs
fi
note "node $(node -v), npm $(npm -v)"
[ -z "$AUTOSTART" ] || command -v pm2 >/dev/null || sudo npm install -g --silent pm2

# ---------------------------------------------------------------- explorer
step "Installing the LiteDoge explorer ($EXPLORER_DIR)"
if [ -d "$EXPLORER_DIR/.git" ]; then
    git -C "$EXPLORER_DIR" pull -q --ff-only
else
    git clone -q --depth 1 "$EXPLORER_REPO" "$EXPLORER_DIR"
fi
note "commit $(git -C "$EXPLORER_DIR" log -1 --format='%h %s')"
[ -f "$EXPLORER_DIR/$COIN_TEMPLATE" ] || die "the explorer has no $COIN_TEMPLATE (old eiquidus-lab checkout?)"
[ -f "$EXPLORER_DIR/settings.json" ] || cp "$EXPLORER_DIR/$COIN_TEMPLATE" "$EXPLORER_DIR/settings.json"

# Fill in the wallet RPC login and the database password; keep a database
# password set by an earlier run, replace the template's public default.
MONGO_OUT=$(python3 - "$EXPLORER_DIR/settings.json" "$RPC_USER" "$RPC_PASS" "$RPC_PORT" "$EXPLORER_PORT" <<'PY'
import re, sys, secrets
path, rpc_user, rpc_pass, rpc_port, web_port = sys.argv[1:]
s = open(path).read()
TEMPLATE_DB_PASS = "Nd^p2d77ceBX!L"

def block(name):
    m = re.search(r'"%s"\s*:\s*\{' % name, s)
    if not m: sys.exit("settings.json has no %s section" % name)
    end = s.index("}", m.end())
    return m.end(), end

def set_key(name, key, value, quote=True):
    global s
    a, b = block(name)
    part = s[a:b]
    val = '"%s"' % value if quote else value
    part, n = re.subn(r'("%s"\s*:\s*)("[^"]*"|\d+)' % key, lambda m: m.group(1) + val, part, count=1)
    if n != 1: sys.exit("settings.json: no %s.%s" % (name, key))
    s = s[:a] + part + s[b:]

def get_key(name, key):
    a, b = block(name)
    m = re.search(r'"%s"\s*:\s*"([^"]*)"' % key, s[a:b])
    return m.group(1) if m else ""

db_pass = get_key("dbsettings", "password")
if not db_pass or db_pass == TEMPLATE_DB_PASS:
    db_pass = secrets.token_hex(24)
set_key("dbsettings", "password", db_pass)
set_key("wallet", "username", rpc_user)
set_key("wallet", "password", rpc_pass)
set_key("wallet", "port", rpc_port, quote=False)
set_key("webserver", "port", web_port, quote=False)
open(path, "w").write(s)
print(db_pass, get_key("dbsettings", "database") or "explorerdb")
PY
)
MONGO_PASS=${MONGO_OUT%% *}
MONGO_DB=${MONGO_OUT##* }
chmod 600 "$EXPLORER_DIR/settings.json"

note "creating the explorer's database login"
mongosh --quiet "$MONGO_DB" --eval "
  if (db.getUser('eiquidus')) db.changeUserPassword('eiquidus', '$MONGO_PASS');
  else db.createUser({ user: 'eiquidus', pwd: '$MONGO_PASS', roles: ['readWrite'] });
" >/dev/null

note "installing explorer packages (npm), this takes a minute..."
(cd "$EXPLORER_DIR" && npm install --omit=dev --no-audit --no-fund --loglevel=error >/tmp/explorer-npm.log 2>&1) \
    || { tail -30 /tmp/explorer-npm.log; die "npm install failed (full log: /tmp/explorer-npm.log)"; }

if [ -n "$AUTOSTART" ]; then
step "Starting the explorer with pm2"
cd "$EXPLORER_DIR"
if pm2 jlist 2>/dev/null | grep -q "\"name\":\"$EXPLORER_NAME\""; then
    npm run --silent reload-pm2
else
    npm run --silent start-pm2
fi
# start pm2 (and the explorer) at boot
sudo env PATH="$PATH" "$(command -v pm2)" startup systemd -u "$USER" --hp "$HOME" >/dev/null
pm2 save >/dev/null

step "Scheduling explorer sync (cron)"
NODE_BIN=$(command -v node)
CRON_TAG="# litedoge-explorer"
( crontab -l 2>/dev/null | grep -v "$CRON_TAG" || true
  echo "*/1 * * * * cd $EXPLORER_DIR && $NODE_BIN scripts/sync.js update > /dev/null 2>&1 $CRON_TAG"
  echo "*/5 * * * * cd $EXPLORER_DIR && $NODE_BIN scripts/sync.js peers > /dev/null 2>&1 $CRON_TAG"
) | crontab -
note "new blocks every minute, peers every 5 minutes"
else
    step "Installing the start/stop scripts"
    # take away what an earlier AUTOSTART run set up
    if command -v pm2 >/dev/null && pm2 jlist 2>/dev/null | grep -q "\"name\":\"$EXPLORER_NAME\""; then
        note "removing the explorer from pm2"
        pm2 delete "$EXPLORER_NAME" >/dev/null 2>&1 || true
        pm2 save >/dev/null 2>&1 || true
    fi
    if crontab -l 2>/dev/null | grep -q "# litedoge-explorer"; then
        note "removing the explorer's cron jobs"
        crontab -l 2>/dev/null | grep -v "# litedoge-explorer" | crontab -
    fi
    for f in start stop status; do
        sed -e "s|@DAEMON@|/usr/local/bin/$DAEMON|" -e "s|@DATA_DIR@|$DATA_DIR|" \
            -e "s|@EXPLORER_DIR@|$EXPLORER_DIR|" -e "s|@NODE@|$(command -v node)|" \
            -e "s|@EXPLORER_PORT@|$EXPLORER_PORT|" \
            "$SRC_DIR/contrib/explorer/litedoge-$f.sh" > "$HOME/litedoge-$f.sh"
        chmod +x "$HOME/litedoge-$f.sh"
    done
    note "~/litedoge-start.sh   ~/litedoge-stop.sh   ~/litedoge-status.sh"
    if [ -f "$EXPLORER_DIR/explorer.pid" ] && kill -0 "$(cat "$EXPLORER_DIR/explorer.pid")" 2>/dev/null; then
        note "the explorer is running the old version: run ~/litedoge-stop.sh then ~/litedoge-start.sh to switch"
    fi
fi

# ---------------------------------------------------------------- summary
IP=$(hostname -I 2>/dev/null | awk '{print $1}')
step "All set"
if [ -n "$AUTOSTART" ]; then
cat <<EOF
    Explorer:  http://${IP:-this-server}:$EXPLORER_PORT
               (it fills in as litedoged downloads the chain; blocks show up as they arrive)

    litedoged: systemctl status litedoged   litedoged -datadir=$DATA_DIR getblockcount   tail -f $DATA_DIR/debug.log
    Explorer:  pm2 status                   pm2 logs $EXPLORER_NAME
    MongoDB:   systemctl status mongod

    Config:    $CONF
               $EXPLORER_DIR/settings.json   (RPC and database passwords are filled in)

    Peers connect to this node on TCP $P2P_PORT; forward it on your router to make this a public node.
    To update everything later, run the same command again.
EOF
else
cat <<EOF
    Nothing is running yet, and nothing starts by itself at boot.

    Start:     ~/litedoge-start.sh     (litedoged, the explorer and the block updater)
    Stop:      ~/litedoge-stop.sh
    Status:    ~/litedoge-status.sh
    Explorer:  http://${IP:-this-server}:$EXPLORER_PORT
               (it fills in as litedoged downloads the chain; blocks show up as they arrive)
    Logs:      $DATA_DIR/debug.log
               $EXPLORER_DIR/explorer.log   $EXPLORER_DIR/sync.log

    Config:    $CONF
               $EXPLORER_DIR/settings.json   (RPC and database passwords are filled in)

    Peers connect to this node on TCP $P2P_PORT; forward it on your router to make this a public node.
    To update everything later, run the same command again.
EOF
fi
