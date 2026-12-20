# Setting up the LiteDoge block explorer

One script sets up the whole explorer: `contrib/setup-explorer-vm.sh`.

## 1. The machine

- **Ubuntu Server 22.04 or 24.04.** The script refuses anything else.
- **A normal user with sudo**, not root (e.g. `lab`).
- **The CPU must report AVX**, because MongoDB needs it. Check with
  `grep -c avx /proc/cpuinfo`; a number above 0 is good.
  On VirtualBox, a 0 usually means AVX isn't passed through: shut the VM down
  and run `VBoxManage modifyvm "VM name" --cpu-profile host`.
- **Disk:** at least 40 GB (the chain plus the explorer database).
- **Memory:** 4 GB or more.

It can be the same server as the FlapX explorer. LiteDoge uses its own port
(3002), database (`litedoge-explorerdb`), pm2 name (`litedoge-explorer`),
folders (`~/litedoge-explorer`, `~/.litedoge`) and cron lines, and leaves the
FlapX setup alone.

## 2. Run the setup

Log in as your normal user and run:

```
bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
```

It asks for your sudo password once, then:

- installs the build tools
- builds `litedoged`, with a random RPC password in `~/.litedoge/litedoge.conf`
- installs MongoDB 8 (the explorer's database, a system service) and Node.js 24
- installs the explorer in `~/litedoge-explorer` with the LiteDoge settings and look
- puts three scripts in your home folder

Nothing starts by itself, not even after a reboot. You start and stop it.

The build compiles one file per CPU at once, fewer if the VM is short on
memory (it says how many when it starts). `JOBS=4` in front of the command
forces a number; with too little memory the compiler can run out and fail.

To have the wallet start syncing from a node you know is caught up:

```
ADDNODES="your.node.ip" bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
```

Other options: `EXPLORER_PORT=3005` (a different website port),
`SKIP_EXPLORER=1` (only `litedoged`), `LDOGE_BRANCH=...` (build another branch),
`AUTOSTART=1` (see the end of this page).

## 3. Start, stop, status

| | |
|---|---|
| `~/litedoge-start.sh` | starts `litedoged`, the explorer website and the block updater (new blocks every minute, peers every 5 minutes). Running it twice is harmless. |
| `~/litedoge-stop.sh` | stops all three cleanly; `litedoged` saves its data first |
| `~/litedoge-status.sh` | what's running, how many blocks and peers the wallet has, and the updater's last line |

The explorer is at `http://<server-ip>:3002`. It fills in as `litedoged`
downloads the chain (5.5M+ blocks), so expect it to take a good while to catch
up. After a start, `litedoged` takes a few minutes to load before it answers.

Logs: `~/.litedoge/debug.log` (wallet), `~/litedoge-explorer/explorer.log`
(website), `~/litedoge-explorer/sync.log` (block updater).

## 4. If blocks don't update

1. `~/litedoge-status.sh`: is `litedoged` running and does it show a block count?
   "still loading" means wait a few minutes.
2. `tail ~/litedoge-explorer/sync.log`: the updater's messages.
3. "Cannot obtain a lock on data directory": another `litedoged` (or
   `litedoge-qt`) is using `~/.litedoge`. Stop it (`~/litedoge-stop.sh`, or
   `ps aux | grep -i [l]itedoge` and `kill -INT <pid>`), then start again.
4. 0 peers: add a caught-up node to `~/.litedoge/litedoge.conf`
   (`addnode=1.2.3.4`), or run
   `litedoged -datadir=$HOME/.litedoge findpeers seeds`.

## 5. Updating

Stop it, run the setup command again, start it:

```
~/litedoge-stop.sh
bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
~/litedoge-start.sh
```

It keeps `litedoge.conf`, `settings.json`, the passwords and the website port.
An existing `litedoge.conf` is kept as it is; the script only adds
`server=1`, an `rpcuser` and an `rpcpassword` if they are missing.

## 6. A web address (optional)

To serve it at a name, point the DNS name at the server and forward it to port
3002 in your web proxy (nginx, Caddy, ...), the same way as the FlapX explorer.

## Changing the website port

Edit `"port"` under `"webserver"` in `~/litedoge-explorer/settings.json`
(not the ones under `"wallet"` or `"dbsettings"`), then run the setup again so
the scripts show the new port, and restart:

```
~/litedoge-stop.sh
bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
~/litedoge-start.sh
sudo ufw allow <new-port>/tcp     # only if the ufw firewall is on
```

## Settings

All the explorer's settings (site name, colours, links, which pages show) are
in `~/litedoge-explorer/settings.json`. After editing it, restart:
`~/litedoge-stop.sh` then `~/litedoge-start.sh`.

The explorer code is [nerdlabs-dev/eiquidus-lab](https://github.com/nerdlabs-dev/eiquidus-lab);
see its `coins/README.md` for how the coins share it.

## Running it automatically instead (AUTOSTART=1)

`AUTOSTART=1` in front of the setup command runs `litedoged` as a systemd
service, the explorer under pm2 (both start at boot and restart if they crash)
and the block updater from cron. Then: `systemctl status litedoged`,
`pm2 status`, `pm2 restart litedoge-explorer`, `pm2 logs litedoge-explorer`.
Running the setup again without it switches back to start/stop by hand and
removes the service, the pm2 entry and the cron jobs.
