# Synapse

Synapse is a lightweight, reactive process and sensor supervisor written in C11 on top of `libuv` and [`libsockets`](https://github.com/williamlagos/libsockets). Designed for [EOS](https://github.com/williamlagos/eos) across Arch Linux (`x86_64`), Arch Linux ARM (`armv6h`, `armv7h`, `aarch64`), Raspberry Pi, Steam Deck, and cloud VMs/containers.

## Features

- **Reactive process supervision**: Evaluates sensor probes (via `libimpulse.so` or custom shared-library plugins) on per-context intervals, launching processes when conditions pass and stopping them cleanly when conditions fail.
- **Daemon & oneshot lifecycles**: Supports `type=daemon|oneshot`, `restart=always|on-failure|never`, `workdir=`, repeatable `env=KEY=VAL`, and `enabled=0|1`.
- **Foreground group switching**: Assign mutually exclusive services to a `group=` (e.g. `group=foreground`) and toggle between them with `synapse-client switch <context>`.
- **Modular configuration**: Loads a primary config (`-c /etc/synapse/default.cfg`) plus sorted drop-ins from `<config-dir>/conf.d/*.cfg` (or `-d <dir>`) with atomic hot-reload (`synapse-client reload`).
- **Dual local/remote control plane**: Listens on a local Unix domain pipe (`/tmp/synapse.access`) and an asynchronous `libsockets` TCP socket (`:9460`) with optional shared-token auth (`-t` / `SYNAPSE_TOKEN`) and `--json` output.

## Building

```sh
cmake -B build -S . \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DCMAKE_INSTALL_SYSCONFDIR=/etc
cmake --build build --parallel
```

Pass `-DSYNAPSE_INSTALL_SYSTEMD=ON` to also install `synapse.service` into `${CMAKE_INSTALL_LIBDIR}/systemd/system`.

### Cross-compilation

When `CMAKE_CROSSCOMPILING` is set (for example via an EOS toolchain file in `tools/cross/toolchain-armv6h.cmake`), CMake resolves `libuv` and `uv_sockets` from `CMAKE_FIND_ROOT_PATH` before falling back to `pkg-config`.

## Usage

### Daemon (`synapse`)

```sh
synapse [-f] [-c <cfg>] [-d <conf.d>] [-l <log|->] [-b <host>] [-p <port>] [-t <token>]
```

- `-f`: Run in foreground (recommended under `systemd` and containers)
- `-c <cfg>`: Path to main configuration file (default: `default.cfg`)
- `-d <conf.d>`: Override drop-in configuration directory (default: `<dirname(cfg)>/conf.d`)
- `-l <log>`: Log file path, or `-` for stderr (default: `synapse.log`)
- `-b <host>`: TCP bind address (default: `0.0.0.0`, or `SYNAPSE_BIND_HOST`)
- `-p <port>`: TCP control port, `0` to disable TCP (default: `9460`)
- `-t <token>`: Require TCP token auth (or set `SYNAPSE_TOKEN`)

### Client (`synapse-client`)

```sh
synapse-client [-h <host>] [-p <port>] [-s <unix_socket>] [-t <token>] <command> [args...]
```

Commands:

| Command | Description |
| --- | --- |
| `status [--json]` | Show daemon status, context count, and transport config |
| `ping [--json]` | Health-check ping |
| `list [--json]` | List all contexts, lifecycle state, PIDs, and sensor status |
| `start <context>` | Enable and start a specific context |
| `stop [context]` | Stop a specific context (or stop the daemon if omitted) |
| `restart <context>` | Restart a specific context |
| `switch <context>` | Stop sibling contexts in the same `group` and start `<context>` |
| `reload` | Atomically reload configuration and `conf.d/*.cfg` |

## Configuration Reference

```ini
[midi]
type=daemon
restart=on-failure
interval=2000
workdir=/opt/eos/bin
env=PIPEWIRE_RUNTIME_DIR=/run/user/1000
command=/usr/bin/python3 /opt/eos/bin/midi.py --daemon
state=/usr/bin/python3 /opt/eos/bin/midi.py --check
```

Supported keys per `[section]`:

- `command`: Executable and arguments (supports quoted strings and multiple flags)
- `state`: Shell probe command evaluated via `libimpulse.so` (exit `0` = ready)
- `sensors`: Comma-separated list of custom sensor `.so` plugin paths
- `type`: `daemon` (default) or `oneshot`
- `restart`: `always` (default for daemon), `on-failure`, or `never` (default for oneshot)
- `interval`: Check interval in milliseconds (default: `2000`, minimum: `100`)
- `workdir`: Working directory for the spawned process
- `env`: Environment variable (`KEY=VAL`), may be specified multiple times
- `group`: Logical group name for mutually exclusive `switch` operations
- `enabled`: `1`/`true` (default) or `0`/`false`
