# zeal-mcp

A local stdio MCP server for debugging Zeal guests across agent tool calls. Each session owns a paused `zeal-headless` process. Emulator timing, symbols and debugger results come from the installed emulator. The server requires Python 3.11+ and a `zeal-headless` build with JSONL protocol version 1.

## Host installation

Each desktop release archive includes a `zeal_mcp-<version>-py3-none-any.whl`
beside `zeal-headless` (`zeal-headless.exe` on Windows). Extract the archive
into a persistent directory. Use the emulator from that release for registration.

1. Check your MCP client's existing `zeal` registration for an absolute server path.
   Also check PATH with `command -v zeal-mcp` on Unix or
   `(Get-Command zeal-mcp.exe).Source` in PowerShell. An installed server can
   be registered directly and verified as described below.
2. To locate the bundled wheel, look beside the actual emulator executable.
   Start with its explicit launch path, or use `command -v zeal-headless` or
   `(Get-Command zeal-headless.exe).Source`. Follow any symlink to the extracted
   directory. If only the executable was copied, look in the original archive
   for the matching wheel.
3. If you have just the release files, install the wheel into a persistent
   virtual environment. Run the following from the extracted release directory
   with Python 3.11 or newer. Pip obtains the Python dependencies from its
   configured index, or you can supply a local wheelhouse for offline use.

**Linux and macOS**

```sh
MCP_VENV="$HOME/.local/share/zeal-mcp/venv"
python3 -m venv "$MCP_VENV"
"$MCP_VENV/bin/python" -m pip install ./zeal_mcp-*-py3-none-any.whl
"$MCP_VENV/bin/zeal-mcp" --help
```

**Windows PowerShell**

```powershell
$McpVenv = Join-Path $env:LOCALAPPDATA 'zeal-mcp/venv'
py -3.11 -m venv $McpVenv
$Wheel = Get-Item ./zeal_mcp-*-py3-none-any.whl
& "$McpVenv/Scripts/python.exe" -m pip install $Wheel.FullName
& "$McpVenv/Scripts/zeal-mcp.exe" --help
```

Use the absolute `zeal-mcp` path from the chosen environment as the MCP client
command and the extracted emulator's absolute path as its `--emulator` argument.
For Windows, select another installed Python 3.11+ version if needed.

### Source installation

From the emulator checkout (skip the Meson commands when using an installed emulator):

```sh
meson setup build-headless -Dfrontend=headless
meson compile -C build-headless
python3 -m venv tmp/mcp-venv
tmp/mcp-venv/bin/python -m pip install ./tools/zeal-mcp
```

On Windows, use the virtual environment's `Scripts` directory and the `.exe` runtime paths. The server also works with an installed emulator. Its default command is `zeal-headless` on PATH. Pass `--emulator` to select a particular build. `--timeout` sets the host deadline in seconds (default 30).

## Client configuration

Use absolute paths, especially when launching from a desktop application. For user-level Claude Code registration, substitute the installed paths and run:

```sh
claude mcp add --transport stdio --scope user zeal -- /absolute/path/to/zeal-mcp --emulator /absolute/path/to/zeal-headless
```

For a single Claude Code invocation, save a configuration such as:

```json
{
  "mcpServers": {
    "zeal": {
      "command": "/absolute/checkout/tmp/mcp-venv/bin/zeal-mcp",
      "args": ["--emulator", "/absolute/checkout/build-headless/zeal-headless"]
    }
  }
}
```

Test one Claude invocation with `claude --strict-mcp-config --mcp-config /absolute/config.json`. For a persistent Codex CLI registration:

```sh
codex mcp add zeal -- /absolute/checkout/tmp/mcp-venv/bin/zeal-mcp --emulator /absolute/checkout/build-headless/zeal-headless
```

Open a new client session after registering and verify that the zeal server exposes `start_session` and `close_session`. If a bootable ROM is available, start and close a guest to verify the emulator path as well. To test one Codex invocation without saving the registration, pass `-c 'mcp_servers.zeal.command="/absolute/path/to/zeal-mcp"'` and `-c 'mcp_servers.zeal.args=["--emulator","/absolute/path/to/zeal-headless"]'` to `codex exec`.

## Debugging with an agent

1. Call `start_session` with `rom`, the matching `symbol_map`, and an optional `artifact_dir`. Use the returned `session_id` on subsequent calls. Launch paths resolve relative to the server workspace. Guest-writable images are private copies. An explicit `hostfs` mounts the supplied directory writable; stage writable assets in a disposable directory when appropriate. Set `rtc_start` to UTC Unix seconds for reproducible RTC reads.
2. Call `watch_memory` with `action="set"`, `access="write"`, and the symbol or address to investigate. Call `advance` with `mode="run"` and a positive `max_tstates`. On a watchpoint, `data.watch.pc` identifies the accessing instruction; `data.pc` is the guest PC after the access. Use `inspect_state` to read registers, MMU mappings, trace, stack, or disassembly at that pause. Use `read_memory` for up to 256 bytes.
3. Use `run_until` for a bounded symbol checkpoint and `sample_checkpoint` for successive visits under one total budget. Partial samples remain in the reply. Use `send_key` to press, release, or tap a guest key and advance separately. `capture_frame` waits for complete scanout, returns dimensions and CRC32, and accepts an optional simple `.ppm` filename.
4. Use `execute` for an advanced console command or an ordered batch. It returns per-command replies and skipped commands after the first error. A guest budget miss is recoverable. Inspect the same paused session. An expired host deadline, lost reply, or cancelled in-flight command ends that child. Use `close_session` to retrieve its final status. Commands with unknown outcomes are never automatically retried.

The server drains UART and diagnostics separately from the protocol. Calls on one session are serialized; distinct sessions can run concurrently. Typed and raw commands use the same runner. Unbounded continue and step-over are unavailable through MCP. A raw capture also uses a simple filename within the session artifact directory. Individual JSONL replies are limited to 4 MiB.

### Artifacts and replay

Each session gets a unique artifact subdirectory under the supplied directory (default: the server's temporary directory). `close_session` returns paths to the artifacts, `transcript.jsonl`, and `commands.txt`. The transcript records original input paths and SHA-256 hashes, launch options, version handshake, completed replies and the last uncertain command on abnormal termination. Closing the session removes the private input copies. For replay, stage fresh copies matching the recorded hashes and equivalent HostFS contents, then feed the confirmed stream to the console:

```sh
zeal-headless --isolated --format=jsonl --rom boot.img --map boot.map < commands.txt
```

Supply all media, HostFS, and RTC options used by the original run and use a disposable working directory for replayed captures. Ordinary JSONL mode allows replay to continue after a recorded recoverable debugger error.

## Run MCP in a disposable ZDE container

Launch one container per MCP client connection. The container runs the MCP
server as its main process. Each `start_session` creates a guest inside it,
and `close_session` closes that guest. Ending the client connection closes
the server and its remaining guests. The runtime then removes the container.
A client can reuse the same connection for multiple guests.

Prepare the Linux executable and Python environment once in a writable project
mount. For example, open `zde -i` from the emulator checkout, run the following
inside it, then type `exit` to end the setup container:

```sh
cd /src
python3 -m venv tmp/zde-venv
tmp/zde-venv/bin/python -m pip install meson ninja ./tools/zeal-mcp
PATH="/src/tmp/zde-venv/bin:$PATH" tmp/zde-venv/bin/meson setup tmp/zde-build -Dfrontend=headless
PATH="/src/tmp/zde-venv/bin:$PATH" tmp/zde-venv/bin/meson compile -C tmp/zde-build
```

With the Linux release archive, extract it under the mount, install its wheel
in the container venv, and point `--emulator` at the extracted Linux binary.
Use the same container paths for setup and subsequent launches.

Configure the host client's command as `docker` (or `podman`). Replace the
host checkout path and image reference with your project and installed ZDE
image. Replace `1000:1000` with the numeric UID:GID that owns the mount
(check with `id -u` and `id -g` on Linux). Starting the server directly skips
the image entrypoint that normally creates the named `zeal8bit` account.
With rootless Podman, use `--userns=keep-id` to preserve the host user mapping.

```json
["run", "--rm", "-i", "--user", "1000:1000",
 "-v", "/absolute/checkout:/src", "-w", "/src",
 "--entrypoint", "/src/tmp/zde-venv/bin/zeal-mcp",
 "docker.io/zoul0813/zeal-dev-environment:latest",
 "--emulator", "/src/tmp/zde-build/zeal-headless"]
```

Keep stdin open and omit a pseudo-terminal for MCP protocol traffic. Pass
container paths to tools, such as `rom="/src/build/boot.img"` and
`artifact_dir="/src/test-results"`. Put artifacts on the mount to keep them
after disconnect.

### Attach to an interactive session

If you explicitly want to share a ZDE container you already opened with
`zde -i`, use `docker exec -i --workdir /src CONTAINER
/src/tmp/zde-venv/bin/zeal-mcp --emulator /src/tmp/zde-build/zeal-headless`
(or `podman exec`). Identify the container with `docker ps` or `podman ps`.
Disconnecting ends the attached MCP process and its guests. Type `exit` in the
original interactive shell when finished to stop that container.

## Validation

With the package installed, from the repository root:

```sh
tmp/mcp-venv/bin/python tools/zeal-mcp/tests/check_failures.py
tmp/mcp-venv/bin/python tools/zeal-mcp/tests/check_client.py -- tmp/mcp-venv/bin/zeal-mcp --emulator build-headless/zeal-headless
```

The client test generates a disposable ROM and exercises all 11 tools through the official MCP client. To run that same host-side test against ZDE, use a fixture directory on the mount:

```sh
tmp/mcp-venv/bin/python tools/zeal-mcp/tests/check_client.py \
  --fixture-parent tmp/zde-check --server-parent /src/tmp/zde-check -- \
  docker run --rm -i --user "$(id -u):$(id -g)" -v "$PWD:/src" -w /src \
    --entrypoint /src/tmp/zde-venv/bin/zeal-mcp docker.io/zoul0813/zeal-dev-environment:latest \
    --emulator /src/tmp/zde-build/zeal-headless
```
