# Sending Blood events to the DS log

Add `nds.StdLog` to the same `provide` as the console. Code that only reports
events can depend on `std.Log` alone.

```blood
priv fn report() needs { std.Log } {
    std.Log.debug("opening the level")
    std.Log.log(.Info, "game", "level ready", [.Uint("level", 3), .Bool("bonus", true)])
}

pub fn main() -> u8 {
    provide { nds.Console, nds.StdLog(.Info) } {
        report()
        nds.Log.line("ready")
    }
    0u8
}
```

The minimum level is inclusive: `.Trace`, `.Debug`, `.Info`, `.Warn`, `.Error`
in increasing order. The example writes:

```text
[info] game: level ready level=3 bonus=true
ready
```

Without the layer, Blood's default `std.Log.Null` stays in place. To avoid
expensive work for disabled events, check `std.Log.enabled(level, target)`
before building the message.

Each event uses a single line. An empty target omits `game: ` above. String,
signed and unsigned integer, float and boolean fields follow in order as
`key=value`. This is readable text: strings are unquoted and may contain
spaces. ASCII control characters, including NUL, CR and LF, become spaces.
The whole line, including its prefix, stops at the last complete UTF-8
character within 119 bytes. Long messages can leave no room for fields.
The layer ignores explicit span contexts and returns no open spans. Close
`std.Log.span` handles normally.

Use `nds.Log.line` for literal script markers such as `ready`: it has no
level filter or prefix. `nds.Log.shot()` still takes a screenshot on the
console thread. Neither operation requires `nds.StdLog`.

## Tests and concurrency

- `nds.Fake` collects events and literal lines together under its mutex.
  Check `nds.FakeControl.log()` for the exact output.
- `nds.Console.Emulated` writes each line to the test's standard error in a
  single call. A logging worker never touches the emulator's command queue.
  Lines appear immediately, even if previous drawing commands are still queued.
- A ROM runs Blood on one thread and uses the existing `nds_log` runtime
  function. Enabling events does not enable a thread pool on the DS.

Try [the logging example](../examples/logging/game/main.blood) from a kit
development shell:

```sh
cd examples/logging
blood-nds test
blood-nds emu run 5
```

The game writes `build/emu/out.log` and takes `build/emu/shot-1.png`.
