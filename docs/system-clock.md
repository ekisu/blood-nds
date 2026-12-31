# `nds.SystemClock`

Add `nds.SystemClock` to the game's `provide` when a library needs
`std.sys.Clock`. It works with `nds.Console` and `nds.Console.Emulated`.
The [stopwatch](../examples/stopwatch/game/main.blood) is a complete example:

```blood
fn pause(ms: i64) -> u64 needs { std.sys.Clock } {
    let timer = std.time.Timer.start()
    std.sys.Clock.sleep(std.time.millis(ms))
    timer.elapsed_ns()
}

pub fn main() -> u8 {
    provide { nds.Console, nds.SystemClock } {
        nds.Log.line("Waited ${pause(125)} ns")
    }
    0u8
}
```

Run `blood-nds build` in `examples/stopwatch`. Press A to measure a 125 ms
pause, B to restart the stopwatch and Start to exit. The RTC row shows Unix
seconds under the UTC convention below.

## Elapsed time and deadlines

- `std.sys.Clock.now()` uses the same libnds counter as `nds.Clock.micros()`.
  Its units are nanoseconds, in whole microseconds. The hardware ticks every
  64 bus cycles (about 1.91 µs). The runtime scales the extended 64-bit tick
  count without wrapping the intermediate product after 6.4 days. The
  nanosecond result saturates at `std.u64.MAX` (about 585 years).
- Use `std.time.Timer.elapsed_ns()` for a budget, or
  `std.sys.Clock.now().saturating_add(budget_ns)` for an absolute deadline.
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
  reply costs at least a frame. Use `std.sys.Clock.Test` for exact assertions
  about elapsed time and `blood-nds test` for the input and clock integration
  test. Keep the emulated console powered on for the lifetime of its clock.

## Civil time and UTC

`std.sys.Clock.wall()` treats the console's configured date and time as UTC,
at one-second resolution. **Set the console to UTC before relying on it.**
A DS does not record the offset, DST rules or whether its clock is correct.
An unset RTC can report 2000. If the runtime cannot supply a nonnegative
32-bit Unix second, `wall()` returns the Unix epoch. `zone_offset` always
fails with `IoError` (`Invalid`), even if you set the clock to UTC.

Use `nds.Clock.now()` for the console's own civil fields and weekday, for
example alongside FAT dates. `nds.Clock.micros()` counts from console
startup. In `nds.FakeDevice`, `FakeMachineControl.set_time` can change those
civil fields while `pass` advances just the microsecond counter.
`std.sys.Clock.Test` shares one timeline between `wall` and `now`.
