# Working on blood-nds

## Repository layout

| Path | Responsibility |
| --- | --- |
| `apps/cli/` | The Blood CLI. Parses commands and coordinates the host tools. |
| `apps/lab/` | The application installed on the DSi. It has its own entry point and shares the ARM9 Wi-Fi code with games. |
| `sdk/nds/` | The Blood services used by games, the console bindings, fakes and host-side emulation support. |
| `sdk/nds_ui/` | Optional integration with Blood's `ui` package. |
| `sdk/runtime/arm9/` | Game startup, native implementations of `nds.Shim`, and the console ROM used by host tests. |
| `sdk/nds7/`, `sdk/nds_ipc/` | ARM7 services and the two-way Blood transport. |
| `sdk/runtime/arm7/` | Prebuilt DSi core and opt-in ARM7 application startup. |
| `sdk/runtime/shared/` | Shared runtime code, including the ARM7/ARM9 transport and emulator headers. |
| `tools/host/` | File and process operations shared by the host packages. |
| `tools/build/` | Find games, read `nds.toml`, generate console calls, build with BlocksDS and select code for fast memory. |
| `tools/llvm/` | Rewrite Blood's LLVM IR for ARM, split the program and map crashes back to source. |
| `tools/assets/`, `tools/testing/` | Generate game assets, prepare ROM tests and cache test results. |
| `tools/emulator/`, `tools/lab/` | Host emulator and the computer's side of the Lab protocol. |
| `nix/` | Package the external SDK and apply [documented patches](nix/patches/README.md). |
| `template/`, `examples/`, `tests/` | New game files, example games and integration tests. `template/AGENTS.md` is for game authors. |

## Changing the kit

- Keep command parsing in the CLI and reusable host operations in `tools/`. Prefer Blood for new logic. Keep game-facing rules in `sdk/nds/` and isolate hardware operations behind `nds.Shim`.
- The root `workspace.blood` contains the CLI and its host libraries. Keep host dependencies out of game workspaces. On Linux `flake.nix` compiles the C++ LLVM splitter and the CLI links it, so enter `nix develop .#dev` again after changing `tools/llvm/split.cpp`. Keep `nds_llvm.Splitter` and the C ABI in `tools/llvm/split.cpp` in step. The emulator frontend and console runtime use C, and integration tests use Bash and Perl.
- Edit the SDK sources. `sync` copies them into a game's `.nds/nds` and optional `.nds/nds_ui`, then generates `.nds/assets`. Keep those paths and package names stable. Check `tools/testing/keys.blood` when changing which inputs affect a build or test.
- Keep `sdk/nds/hardware.blood`, `tools/build/calls.blood` and the ARM9 implementations in step. Existing games run Blood on ARM9. Opt-in ARM7 entries use `nds7` and `nds_ipc`; keep the prebuilt cores unchanged.
- The installed wrapper sets `BLOOD_NDS_HOME` to its copy of `apps/`, `sdk/`, `tools/` and `template/`. Keep the checkout and installed layouts in sync in `flake.nix`.

## Checking changes

From the repository root, use `nix develop .#dev` on Linux. Inside the shell:

```sh
blood pkg fetch
blood test --offline
blood build blood_nds.main --offline --release -o build/blood-nds
(cd sdk/nds && blood test)
(cd examples/breakout && ../../build/blood-nds check)
tests/run quick # while working; tests/run for every part, tests/run list for their names
```

While working, run `tests/run quick` and the parts your change affects, such as `tests/run network` for Wi-Fi. Leave the whole suite to the pull request, where CI runs every part, and wait for it to pass before merging. Run it here only when CI cannot, or to reproduce a failure that needs several parts at a time. Documentation alone needs no tests.

`tests/run` exercises the checkout. Parts run at the same time, so two must not build in the same folder, and `.github/workflows/tests.yml` names each of them. `nix build` also checks that the installed CLI can create and sync a game. Distinguish host, emulator and real hardware results when reporting tests.
