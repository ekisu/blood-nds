# Working on blood-nds

## Repository layout

| Path | Responsibility |
| --- | --- |
| `apps/cli/blood-nds` | Command-line entry point. Finds the game, reads `nds.toml` and coordinates the host tools. |
| `apps/lab/` | The application installed on the DSi. It has its own entry point and shares the ARM9 Wi-Fi code with games. |
| `sdk/nds/` | The Blood services used by games, the console bindings, fakes and host-side emulation support. |
| `sdk/nds_ui/` | Optional integration with Blood's `ui` package. |
| `sdk/runtime/arm9/` | Game startup, native implementations of `nds.Shim`, and the console ROM used by host tests. |
| `sdk/runtime/arm7/` | DSi ARM7 startup and Wi-Fi support built by `nix/dswifi.nix`. |
| `sdk/runtime/shared/` | Headers shared by the ROM and host emulator. |
| `tools/build/` | Generate the two ends of the console calls, link with BlocksDS and select code for fast memory. |
| `tools/llvm/` | Rewrite Blood's LLVM IR for ARM, split the program and map crashes back to source. |
| `tools/assets/`, `tools/testing/` | Generate game assets, prepare ROM tests and cache test results. |
| `tools/emulator/`, `tools/lab/` | Host emulator and the computer's side of the Lab protocol. |
| `nix/` | Package the external SDK and apply [documented patches](nix/patches/README.md). |
| `template/`, `examples/`, `tests/` | New game files, example games and integration tests. `template/AGENTS.md` is for game authors. |

## Changing the kit

- Keep command parsing in the CLI and reusable host operations in `tools/`. Prefer Blood for new logic. Keep game-facing rules in `sdk/nds/` and isolate hardware operations behind `nds.Shim`.
- The CLI and host helpers still use Bash, Perl, C and C++. Give a tool its own `package.blood` when it becomes a Blood package. Keep host dependencies out of the games' workspaces.
- Edit the SDK sources. `sync` copies them into a game's `.nds/nds` and optional `.nds/nds_ui`, then generates `.nds/assets`. Keep those paths and package names stable. Check `tools/testing/kept` when changing which inputs affect a build or test.
- Keep `sdk/nds/hardware.blood`, `tools/build/calls` and the ARM9 implementations in step. The ARM7/ARM9 directories describe the current native build; application Blood code runs on ARM9.
- The installed wrapper sets `BLOOD_NDS_HOME` to its copy of `apps/`, `sdk/`, `tools/` and `template/`. Keep the checkout and installed layouts in sync in `flake.nix`.

## Checking changes

From the repository root, use `nix develop .#dev` on Linux. Inside the shell:

```sh
(cd sdk/nds && blood test)
(cd examples/breakout && ../../apps/cli/blood-nds check)
tests/run
```

`tests/run` exercises the checkout. `nix build` also checks that the installed CLI can create and sync a game. Distinguish host, emulator and real hardware results when reporting tests.
