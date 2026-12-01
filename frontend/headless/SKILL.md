---
name: zeal-headless
description: Build, debug, profile and regression-test Zeal 8-bit apps and games using the zeal-headless emulator, its MCP tools or stdin debugger and emulated Z80 timing.
---

# Zeal headless

Run `zeal-headless --version` and `--help` to identify the build and its launch
options. In a console session, send `help` for commands and supported key names.
To install or refresh this skill, save the complete output of `zeal-headless --skill`
as `zeal-headless/SKILL.md` under your agent's skills directory (for example,
`~/.agents/skills` for Codex or `~/.claude/skills` for Claude Code).

For MCP installation and registration, run `zeal-headless --mcp`. When the
Zeal MCP tools are available, use `start_session` with the ROM and optional
map, reuse its session ID for typed debugger calls, and finish with
`close_session`. Use the console workflows below for standalone scripts.

## Build and launch the target

Use the app's documented toolchain and packaging command. Keep the executable,
runtime assets and linker map from the same successful build. If building the
emulator itself, use `meson setup build-headless -Dfrontend=headless` followed by
`meson compile -C build-headless`. The resulting binary is `build-headless/zeal-headless`.

Choose the launch path from the target's boot requirements. Supply a bootable
image with `--rom`. For an OS program, boot the required OS ROM, stage the
program and assets under `--hostfs DIR`, then launch it via the guest shell or
its startup script. To type a guest shell command through the console, send
keyboard events using the guest layout and allow time for the OS to poll.
For a Zeal OS ROM with a replaceable romdisk init program, use
`--uprog FILE[,HEXADDR]`. A reset reloads the injected program.

Run tests in a temporary working directory with a dedicated HostFS tree.
Use copies for explicit ROM, EEPROM (`--eeprom`), TF/SD (`--tf`) and CompactFlash
(`--cf`) images that the guest may write. Headless gets settings from arguments.
For omitted ROM, EEPROM and TF paths it also searches the corresponding
`ZEAL_NATIVE_ROM`, `ZEAL_NATIVE_EEPROM` and `ZEAL_NATIVE_TF` environment variables,
then `roms/` under the working directory and `~/.zeal8bit/`. Isolate those
locations when testing without persistent media.

Use `--isolated` to skip media discovery and disable HostFS unless explicitly mounted. Supply a ROM and disposable writable media. For reproducible guest time, pass `--rtc-start 946684800` (UTC Unix seconds, 2000–2099). The clock advances with emulated time across CPU resets.

Query `info` for the JSONL protocol version, build version, CPU Hz, trace capacity, DMA, scanline and frame output settings. `mmu` returns virtual and physical page bases and devices. `u` returns addressed instructions. Branch on error codes such as unknown_symbol, budget_exhausted, execution_stopped, memory_mismatch, or the generic command_error.

Use --failure-report FILE to enable the strict console and write a JSON artifact on the first command failure. It contains the command, line, error code, last execution stop, registers, MMU, heuristic stack, up to 16 trace entries and the first mismatched byte. Collect stderr for startup failures.

Use `sample _update 100 20000000` to collect 100 successive timestamps with one total T-state budget. JSON data.samples retains every completed hit on interruption or budget exhaustion. Subtract adjacent stamps for update periods.

Use `frame 1000000 [capture.ppm]` to enable frame output and wait for a new scanout to start and finish. The reply includes dimensions, frame sequence, and CRC32 of packed row-major RGB888 bytes, excluding PPM headers. Budget or debugger stops interrupt capture.

## Drive a repeatable scenario

For a batch smoke run, use `zeal-headless --rom boot.img --headless 1000000`.
A positive budget bounds emulated T-states. For a scripted session, start
`zeal-headless --rom boot.img --console` (`--debug` is an alias). Send one
whitespace-delimited command per line. Blank lines and whole-line comments
starting with `#` are accepted. Commands run synchronously.

## Assert a checkpoint in CI

Use a disposable working directory, a wall-clock timeout in the runner, and
`--strict`. Startup failure or the first failed command exits nonzero. Console
errors identify their physical input line. EOF and `quit` complete a successful
script. After a clean guest exit, strict sessions can still inspect final state
and evaluate queued assertions. Without strict mode, a console error allows the next command to run.
Substitute your own linked checkpoint, mapped address, and expected bytes.

```sh
zeal-headless --console --strict --rom boot.img --map boot.map <<'COMMANDS'
until _update 1000000
expect mem _state 0x2a
COMMANDS
```

`until` advances to the next visit, including when already at the target.
It fails on budget exhaustion or an intervening stop and preserves user
breakpoints. `run N` succeeds on normal budget exhaustion or a debugger stop.
Budgets are positive Z80 T-states checked after each instruction, so the last
instruction can cross the budget. `s` steps once. `so N` runs to the next
sequential instruction with a budget. Unbounded `c` and `so` block the command
loop. A queued pause cannot interrupt them.

Inspect state with `regs`, `mmu`, `u ADDR COUNT`, `rb ADDR COUNT`, `r16 ADDR`,
or `r32 ADDR`. Use exact map symbols or 0x-prefixed hex addresses.
`wb ADDR BYTE...` and `expect mem ADDR BYTE...` accept 1–256 bytes in CPU-visible
memory. Check the MMU mapping at the checkpoint for banked data. Use `bp`, `bc`
and `bl` to manage persistent breakpoints. To exercise the guest keyboard path,
reach a ready state, `press RIGHT`, advance through a guest input poll, then
`release RIGHT` and advance again. `tap` queues both events together.

## Measure guest work through JSONL

`--format=jsonl` selects the console. Every nonblank, noncomment command gets
one flushed stdout record with one-based `seq`, physical `line`, boolean `ok`,
and `data`. Errors include `error`; text-only commands may include `text`.
Startup diagnostics and guest UART output use stderr. Console sessions reserve
stdin for commands; guest semihost reads get EOF. Drain stderr concurrently or
redirect it to a file for live drivers. Check the process exit status as well.

```python
import json
import subprocess

def update_period(executable, workdir):
    result = subprocess.run(
        [executable, "--format=jsonl", "--strict", "--rom", "boot.img", "--map", "boot.map"],
        cwd=workdir, input=b"until _update 1000000\nuntil _update 1000000\n",
        capture_output=True, timeout=10,
    )
    if result.returncode:
        raise RuntimeError((result.stdout, result.stderr))
    first, second = map(json.loads, result.stdout.splitlines())
    for seq, reply in enumerate((first, second), 1):
        assert reply["seq"] == seq and reply["ok"] and reply["data"]["reason"] == "target"
    return second["data"]["tstates"] - first["data"]["tstates"]
```

Execution replies include final `pc`, monotonic `tstates`, actual
`elapsed_tstates`, and `reason` (budget, target, breakpoint, watchpoint, step,
debug_stop, exit, or fatal). Compare two verified stops for a frame or routine.
For a memory corruption investigation, set `wp _state w`, then `run 1000000`.
If the reason is `watchpoint`, inspect `data.watch.pc` for the writer instruction,
and `address`, `access`, and `value` for the access. The final PC is after the
instruction. Use `trace 12` for recent entries oldest first and `stack` for the
heuristic call stack. `wc _state` clears the watch. Use `r` or `rw` to include
reads. `trace on` and `trace off` control recording in trace-enabled builds.

Preserve the baseline binary, matching symbols and packaged assets before
rebuilding. Record toolchain, build flags, emulator and artifact hashes, CPU
frequency and video mode. Compare identical inputs, initial media, emulator
options and guest workload. Verify that each run reaches the intended state.
Report sample count and the distribution of elapsed T-states. Separate guest
work from intentional waits. Convert intervals using the configured emulated
CPU frequency and call them frame times only if each checkpoint corresponds
to a presented frame.

For a loop that waits for blanking to begin and end, identify both waits in
the linked code. Collect four ordered cycle stamps per update: start-wait
entry, start-wait return, end-wait entry and end-wait return. Clear temporary
entry breakpoints once hit so a polling iteration cannot become a new sample.
Work during blanking runs from the first return to the second entry. Work
outside blanking runs from the second return to the next update's first entry.
Pair and sum work intervals per update before reporting median, p99 and maximum.
Check the video mode's refresh period independently when counting missed refreshes.

For N successive update timestamps, the average update rate is
`cpu_hz * (N - 1) / (last_cycle - first_cycle)` when the counter covers the
elapsed interval. For a transfer benchmark, verify which routine ran and how
many bytes it transferred. Keep transfer size and mechanism consistent unless
one is the variable under test. Report emulator timing as such. Physical-board
comparisons also need the board clock, firmware and peripherals.

Use `-v` repeatedly for more emulator diagnostics. If advertised by `--help`,
`--profile` logs aggregate renderer measurements. For controlled comparisons,
`--no-dma` disconnects the ZVB DMA bus handshake and `--no-scanline-rendering`
selects whole-frame rendering in builds that support it. Record these settings
alongside the guest measurements.
