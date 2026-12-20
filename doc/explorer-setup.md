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
- builds `litedoged` and runs it as a system service, with a random RPC
  password in `~/.litedoge/litedoge.conf`
- installs MongoDB 8 and Node.js 24
- installs the explorer in `~/litedoge-explorer` with the LiteDoge settings
  and look, and runs it with pm2 (it restarts after a reboot)
- adds the cron jobs that feed it: new blocks every minute, peers every
  5 minutes. They are tagged `# litedoge-explorer` (see `crontab -l`). There's
  nothing to set up by hand.

The build takes 10-20 minutes. To have it start syncing from a node you know
is caught up, put that node in front of the command:

```
ADDNODES="your.node.ip" bash <(curl -fsSL https://raw.githubusercontent.com/nerdlabs-dev/LDOGE-DEV-2/modern/contrib/setup-explorer-vm.sh)
```

The build compiles one file per CPU at once, fewer if the VM is short on
memory (it says how many when it starts). Giving the VM more CPUs and memory
makes it faster; `JOBS=4` in front of the command forces a number (with too
little memory the compiler can run out and the build fails).

Other options: `EXPLORER_PORT=3005` (a different website port),
`SKIP_EXPLORER=1` (only `litedoged`), `LDOGE_BRANCH=...` (build another branch).

## 3. Open it

The explorer is at `http://<server-ip>:3002`.

It fills in as `litedoged` downloads the chain (5.5M+ blocks), so expect it to
take a good while to catch up. Pages work right away and show blocks as they
arrive.

## 4. Check on it

| What | Command |
|---|---|
| Wallet running? | `systemctl status litedoged` |
| How far synced | `litedoged -datadir=$HOME/.litedoge getblockcount` |
| Wallet log | `tail -f ~/.litedoge/debug.log` |
| Explorer running? | `pm2 status` |
| Explorer log | `pm2 logs litedoge-explorer` |
| Cron jobs | `crontab -l` |

## 5. Updating, or a wallet that's already running

Run the same command again. It rebuilds the wallet, updates the explorer and
restarts both, and keeps `litedoge.conf`, `settings.json`, the passwords and
the cron jobs.

- **The service is already running:** the new build is put in place and the
  service restarts on it (only if the build changed). The chain stays.
- **`litedoged` is running but was started by hand:** the script stops it
  cleanly and the service takes over the same data folder, so the chain,
  wallet and `litedoge.conf` carry on.
- **`litedoge-qt` is open on the same data folder:** the script stops and asks
  you to close it, then run it again.
- **An existing `litedoge.conf`:** kept. The script only adds `server=1`, an
  `rpcuser` and an `rpcpassword` if they are missing.

## 6. A web address (optional)

To serve it at a name, point the DNS name at the server and forward it to port
3002 in your web proxy (nginx, Caddy, ...), the same way as the FlapX explorer.

## Changing the website port

Edit `"port"` under `"webserver"` in `~/litedoge-explorer/settings.json`, then:

```
pm2 restart litedoge-explorer
sudo ufw allow <new-port>/tcp     # only if the ufw firewall is on
```

Running the setup again keeps the port you set.

## Settings

All the explorer's settings (site name, colours, links, which pages show) are
in `~/litedoge-explorer/settings.json`. After editing it:

```
cd ~/litedoge-explorer && npm run reload-pm2
```

The explorer code is [nerdlabs-dev/eiquidus-lab](https://github.com/nerdlabs-dev/eiquidus-lab);
see its `coins/README.md` for how the coins share it.
