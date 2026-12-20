# Setting up the LiteDoge block explorer

The explorer is [nerdlabs-dev/eiquidus-lab](https://github.com/nerdlabs-dev/eiquidus-lab),
shared by all the coins. Its setup script asks before each step.

## 1. Before you start

- Ubuntu (22.04 or 24.04 tested), logged in as your normal user (not root).
- Your LiteDoge wallet (`litedoged`) on the machine, or let the setup build it.
- MongoDB needs a CPU with AVX (`grep -c avx /proc/cpuinfo` above 0). In
  VirtualBox, if it's 0: shut the VM down, run
  `VBoxManage modifyvm "VM name" --cpu-profile host`.

## 2. Run the setup

```
bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/eiquidus-lab/master/scripts/setup-explorer.sh) litedoge
```

(`contrib/setup-explorer-vm.sh` in this repo runs the same thing.)

It first lists what's on the machine: the `litedoged` program, whether it's
running, `~/.litedoge/litedoge.conf`, MongoDB, Node.js, other explorers and
their ports, ports in use, and your cron jobs. Then it asks, one at a time:

| Question | Suggested |
|---|---|
| Use the `litedoged` it found, or build one (10-20 min)? | use yours |
| Add `server=1` / `rpcuser` / `rpcpassword` to `litedoge.conf` if missing (backup made first)? | yes |
| Install MongoDB / Node.js? (only asked if missing) | yes |
| Explorer folder, download or update the code | `~/litedoge-explorer` |
| Copy the wallet login from `litedoge.conf` into `settings.json` if they differ? | yes |
| Website port (it checks it's free) | 3002 |
| Create the explorer's database login? | yes |
| Shortcut `~/litedoge-explorer.sh`? | yes |
| Add cron jobs for new blocks? | **no** |

It never starts, stops or restarts the wallet, doesn't touch other explorers
or cron jobs, and sets up nothing that starts by itself (no pm2, forever or
system services). Run it again any time; it keeps your settings and only
asks about what needs doing.

## 3. Running it

Nothing starts at boot. After a reboot, start MongoDB (unless you told the
setup to start it at boot) and your wallet, and let the wallet catch up:

```
sudo systemctl start mongod
```

Then either `cd ~/litedoge-explorer && npm start` (runs in that terminal,
Ctrl+C stops it), or:

| | |
|---|---|
| `~/litedoge-explorer.sh check` | is MongoDB running, is the wallet running, and does the explorer's login to it work? Says exactly what's wrong if not: not running, still loading, wrong password, wrong port |
| `~/litedoge-explorer.sh run` | run the website in this terminal and watch its output (Ctrl+C stops) |
| `~/litedoge-explorer.sh start` | ...or in the background (log: `~/litedoge-explorer/explorer.log`) |
| `~/litedoge-explorer.sh sync` | add the new blocks now, showing progress |
| `~/litedoge-explorer.sh updater` | keep adding blocks every minute in the background (instead of cron) |
| `~/litedoge-explorer.sh status` | what's running and the last log lines |
| `~/litedoge-explorer.sh stop` | stop the website and the updater (not the wallet) |

The website is at `http://<server-ip>:3002`.

## 4. If blocks don't update

1. `~/litedoge-explorer.sh check`, and fix what it says.
   "LOGIN FAILED": run the setup again and let it copy the login from
   `litedoge.conf`. The wallet uses the first `rpcuser=` / `rpcpassword=`
   line in the conf, so remove duplicates.
2. `~/litedoge-explorer.sh sync` shows the block update's own messages.
3. "Cannot obtain a lock on data directory" when starting the wallet:
   another `litedoged` or `litedoge-qt` is using `~/.litedoge`
   (`ps aux | grep -i [l]itedoge`).

## A VM per coin

Set up one VM, clone it (VirtualBox: full clone, new MAC addresses), and on
the clone run the setup with the next coin's name (`... setup-explorer.sh flapx`).
MongoDB and Node.js are already there, so it only asks about that coin's
wallet and explorer.
