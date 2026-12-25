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

A `BLOOD_*` environment variable whose value changes between runs empties the whole cache, so give yours another prefix.

Tests that must run every time should be short: `blood-nds test --slowest 10` shows which are not.