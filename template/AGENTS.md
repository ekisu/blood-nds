# For agents

Written in Blood, a language newer than most of what you know. Before you write or debug Blood, read its skill, and `references/traps.md` beside it when the compiler or a test surprises you. Inside `nix develop`:

```sh
cat "$(dirname "$(readlink -f "$(command -v blood)")")/share/skill/SKILL.md"
```

## Tests

- While you work: `blood-nds test -k TEXT`, on this computer. `test --rom -k` builds a whole ROM for one test.
- Before you commit: `blood-nds test`, then `blood-nds test --rom`. Both run only what your change reaches.
- Before a release: the same two with `BLOOD_NO_VERDICT_CACHE=1`, which runs everything.

### Keep tests cached

A test that passed runs again only when code it reaches changes. `cached=N` on the last line of `blood-nds test` counts those Blood skipped. A test runs every time if it reaches any of these, even on a path not taken:

- `dbg`: say it in the `assert` instead.
- `std.sys.Host` or files: put small data in the source.
- `nds.Fake`, a `Mutex` or C: test the rules as plain functions, and keep these for what needs a console. `blood-nds` itself caches the tests on `nds.Console.Emulated`.
- `str.clear()`: start a new `str`.

Blood keys results on settings such as `BLOOD_TEST_TIMEOUT_MS` and `BLOOD_RT_*`. It ignores unrelated `BLOOD_*` variables, but blood-nds counts most of them for ROM and emulated tests. Use another prefix for your own variables.

For temporary worktrees, set `BLOOD_CACHE_DIR` to a fresh absolute directory before running Blood. Run `blood pkg fetch` if there is a lock. Delete that cache when finished: removing a worktree leaves Blood's stores in the cache.

Tests that must run every time should be short: `blood-nds test --slowest 10` shows which are not.

## Beyond tests

- `blood-nds emu run 10 script.txt` plays the game without a window, with keys, stylus, screenshots and moments without a network; `emu live CARD` does it at a console's pace, with a folder as the card.
- "stack overflow": keep less in locals and mark big parts `@inline(never)`; or set `stack_kb` in `nds.toml`, slower memory.
- blood-nds's README has the settings, the script's lines and what the emulator cannot tell.
