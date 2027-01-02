# Elapsed time, local time and UTC

The DS has a counter and a calendar clock. It does not store a time zone.
Leave the console set to local time. Choose the smallest interface you need:

| Need | Use |
| --- | --- |
| Frame time, a deadline or a blocking wait | `nds.Monotonic` from `nds.TimeSource` |
| Console date, time and weekday | `nds.Clock.now()` from `nds.Console` |
| `std.sys.Clock` when the RTC is known to show UTC | `nds.Clock.AssumeUtc` |
| `std.sys.Clock` with an externally supplied UTC reading | `nds.Clock.FromUtc(sample)` |
| `std.sys.Clock` with a known constant offset from UTC | `nds.Clock.FixedOffset(seconds_east)` |

`nds.TimeSource` works with `nds.Console` and `nds.Console.Emulated`. It
does not install `std.sys.Clock`. Blood 0.0.28 requires a complete clock
even for `std.time.Timer`. The [stopwatch](../examples/stopwatch/game/main.blood)
uses only the counter. Press A to measure a 125 ms pause, B to restart and
Start to leave.

## Weekdays

`nds.Clock.now().weekday` and the weekday of a file's `changed` time use
`std.time.Weekday`. Compare with `.Sun` or `.Sat`, for example, and use
`std.time.weekday_short(t.weekday)` for a label such as `Thu`.

The console counts from Sunday (0) to Saturday (6). Blood orders weekdays
from `.Mon` to `.Sun`. When updating a game, replace `weekday: 0` with
`weekday: .Sun` and `weekday: 4` with `weekday: .Thu`. If the clock read
fails, the numeric fields are zero and the weekday is `.Sun`. FAT stores
only the date and time, so `nds.Files.set_changed` ignores the weekday.

## Elapsed time and deadlines

```blood
fn pause(ms: i64) -> u64 needs { nds.Monotonic } {
    let start = nds.Monotonic.now()
    nds.Monotonic.sleep(std.time.millis(ms))
    nds.Monotonic.now().saturating_sub(start)
}

pub fn main() -> u8 {
    provide { nds.Console, nds.TimeSource } {
        nds.Log.line("Waited ${pause(125)} ns")
    }
    0u8
}
```

- `nds.Monotonic.now()` uses the same libnds counter as `nds.Clock.micros()`.
  Its units are nanoseconds, in whole microseconds. The hardware ticks every
  64 bus cycles (about 1.91 µs). The runtime scales the extended 64-bit tick
  count without wrapping the intermediate product after 6.4 days. The
  nanosecond result saturates at `std.u64.MAX` (about 585 years).
- Use `std.time.Timer.elapsed_ns()` for a budget, or
  `nds.Monotonic.now().saturating_add(budget_ns)` for an absolute deadline.
  Compare against the same monotonic clock. A count of frames or a change to
  the RTC cannot tell you whether a network deadline expired.
- `sleep` returns immediately for nonpositive durations. Positive durations
  round up to whole microseconds. The calling cothread waits in chunks of at
  most 250 ms, rechecking one deadline after every wake. libnds schedules
  waits in ticks; other work can delay wakeup. This is a blocking wait with
  no hard upper bound on lateness. libnds uses ARM9 timers 2 and 3 for
  dispatch and counting; `nds.Stream` uses timer 1. A wait never presents
  a frame, polls buttons or runs game logic. For long delays, check a
  deadline once per frame to keep the game loop responsive. The ROM runner
  can report a hang after 300 console frames without a game frame.
- `nds.Console.Emulated` executes these calls on the emulated ARM9. Every
  reply costs at least a frame.

## When a library needs `std.sys.Clock`

All adapters delegate `now()` and `sleep()` to the same monotonic counter.
None changes the RTC, sets the clock for native libraries such as
mbedTLS, performs network I/O or saves a setting. Choose the adapter in
`main` when providing the console. There is no automatic fallback to UTC.

### An RTC known to show UTC

```blood
provide { nds.Console, nds.TimeSource, nds.Clock.AssumeUtc } {
    let now = std.sys.Clock.wall()
    nds.Log.line("UTC ns: ${now.ns}")
}
```

Choose `AssumeUtc` only when you know the console already displays UTC.
`wall()` reads whole seconds. It cannot detect an unset clock or a local
RTC. An unset clock may show 2000; an unrepresentable reading gives the
Unix epoch. `zone_offset` reports `IoError` (`Invalid`): knowing the UTC
time tells us nothing about the player's local time zone.

### A UTC sample

Pair a known UTC timestamp with `nds.Monotonic.now()` **at the instant it
represents**. If the timestamp came over a network, the caller is responsible
for source trust, latency and uncertainty. Inside `provide { nds.Console,
nds.TimeSource }`, given a timestamp `utc` for the current instant:

```blood
let sample = nds.UtcSample { utc, at_ns: nds.Monotonic.now() }
provide { nds.Clock.FromUtc(sample) } {
    let timer = std.time.Timer.start()
    let now = std.sys.Clock.wall()
    nds.Log.line("UTC ns: ${now.ns}; elapsed ns: ${timer.elapsed_ns()}")
}
```

The sample can be captured before entering the inner block. `wall()` adds
the elapsed nanoseconds since capture, saturating on overflow. It never
reads the RTC. Use the same counter and boot for both readings. A future
counter value contributes zero until reached. A reset, a stopped counter
or drift calls for a fresh sample. To resynchronize, enter a new scope
with a new sample. `zone_offset(t)` reports `IoError` for every instant:
UTC alone cannot identify a local zone.

### A fixed zone

```blood
provide { nds.Console, nds.TimeSource, nds.Clock.FixedOffset(-10800i32) } {
    let now = std.sys.Clock.wall()
    nds.Log.line("UTC ns: ${now.ns}")
}
```

The argument is seconds **east** of UTC. With `-10800` (UTC−03:00), local
15:00 means 18:00 UTC. `wall()` subtracts the offset from the RTC reading,
in whole seconds. `zone_offset(t)` returns the same offset for every `t`.
Use zero only for a known UTC clock. A fixed offset cannot model daylight
saving or historical changes. An incorrect RTC produces incorrect timestamps;
the native shim returns zero for an unrepresentable RTC reading, and the
offset still applies.

## Tests

The example supplies a deterministic counter with no calendar operations.
The emulated tests exercise input, audio, all three UTC adapters and the standard
timer. Keep the emulated console powered on for the lifetime of its clock.
`nds.FakeDevice` controls civil fields and `nds.Clock.micros()` independently;
it does not advance `nds.TimeSource`. For a library that already requires a
complete clock, `std.sys.Clock.Test` shares a timeline between `wall` and `now`.
