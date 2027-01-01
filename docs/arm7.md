# An application on ARM7

Every DS ROM contains two executables. You can write either application or both
in Blood. Run `blood-nds build` or `blood-nds emu run 8` in one of the examples.

| `nds.toml` | ARM9 | ARM7 |
| --- | --- | --- |
| No entry settings | `game.main` | Prebuilt SDK core |
| `entry = "display.main"` | `display.main` | Prebuilt SDK core |
| `entry = "display.main"` and `arm7_entry = "beat.main"` | `display.main` | `beat.main` with SDK services |
| `arm7_entry = "rec.main"` | Startup, interrupt waits and exit | `rec.main` with SDK services |

Existing games keep the same ARM9 link and ARM7 ELF. They reserve no new FIFO
channel, memory, timer or thread. When adding an ARM7 entry to an existing game,
**spell out `entry = "game.main"`** to keep your ARM9 loop.

## Give ARM7 a clock

[Sequencer](../examples/sequencer) runs two independently compiled packages.
The display pauses for half a second. The ARM7 timer keeps counting.

```toml
name = "sequencer"
entry = "display.main"
arm7_entry = "beat.main"
```

```text
workspace.blood     members: ["display", "beat", ".nds/nds", ".nds/nds7", ".nds/nds_ipc", ".nds/assets"]
display/            package.blood (entry: "display.main"), main.blood
beat/               package.blood (entry: "beat.main"), main.blood
```

`blood-nds sync` supplies `nds7` for ARM7 and `nds_ipc` for either side.
List the packages you use in `workspace.blood` and in each consumer's
`package.blood`, for example `Dep { name: "nds7", caps: [], allow_ffi: true }`.
The [beat package](../examples/sequencer/beat/package.blood) needs no C of its own.
Use the normal `nds` package on ARM9. Pure Blood libraries can be compiled into
both programs; each has its own globals, stack and allocator.

```blood
namespace beat

fn sequence(last: u32) -> u8 needs { nds7.System, nds7.Timer, nds_ipc.Port } {
    if !nds7.Timer.start(20u32) { return 1u8 }
    let beat = 0u32
    while beat < last && nds7.System.running() {
        beat = nds7.Timer.next(beat)
        let _ = nds_ipc.send(beat)
    }
    nds7.Timer.stop()
    0u8
}

pub fn main() -> u8 {
    provide { nds7.Console, nds_ipc.Console } { sequence(40u32) }
}
```

A short interrupt handler increments a counter. `Timer.next(previous)` yields to
libnds until the count changes or a stop is requested. A jump of more than one
means multiple ticks elapsed. The loop decides whether to catch up or skip work.
The timer runs independently of the display, with no per-tick messages required.
IRQ latency and foreground work still affect when Blood runs. Yield regularly
(`Timer.next`, `System.frame` or `nds_ipc.Port.wait`) so FIFO and network threads
get a turn. Never run the Blood loop in an interrupt handler.

## Test the application on a computer

Keep application logic in a function that asks for the services it uses.
Provide `nds7.Console` and, for the transport, `nds_ipc.Console` at the entry.
Choosing the hardware layers does not install drivers. In custom mode call
`init()` and `System.ready()` as above.

The [sequencer test](../examples/sequencer/beat/sequence_tests.blood) runs
the same `sequence` function on the host with `provide { nds7.Fake, nds_ipc.Fake }`.
Run `blood-nds sync` then `blood test --offline` in `examples/sequencer`.

* `nds7.FakeControl` sets the keypad and system counter, inspects startup
  and requests a stop. The fake starts before `ready()`. `System.frame()`
  counts calls; `Timer.next()` advances a running timer by one if needed.
  Use `advance_timer` to simulate missed ticks and `set_timer_busy` to model
  another owner.
* `nds_ipc.FakeControl` plays the other end: push a word or block for the
  application, pop what it sent, or publish an exit code with `finish`.
  `Port.wait()` counts calls and returns immediately. Supply the expected
  inputs or bound the loop in tests.

These tests use memory only. Use `blood-nds emu run 8` for both processors,
emulated FIFO interrupts and the C runtime.

## Choose services

`arm7_mode = "managed"` is the default. It starts the normal services before
calling your entry. [Recorder](../examples/recorder) uses custom startup to
sample keypad states into memory for one second:

```toml
name = "recorder"
arm7_entry = "rec.main"
arm7_mode = "custom"
```

```blood
namespace rec

pub fn main() -> u8 {
    provide { nds7.Console } {
        nds7.System.init()
        nds7.Input.init()
        nds7.System.ready()
        for i in 0..60u64 {
            if !nds7.System.running() { break }
            nds7.System.frame()
            let _ = nds7.Input.keys()
        }
    }
    0u8
}
```

`System.ready()` publishes the service set and lets ARM9 start. Call it after
installing your own drivers too. Initialization calls are idempotent and the set
is fixed at `ready`. The bootstrap always enables the sound hardware, reads user
settings and sets up interrupts, FIFO, the monotonic counter and the system
handlers (power, storage, firmware). This keeps ARM9 calls such as
`nds.Machine.battery()` safe. `ready()` includes `System.init()` if needed.

| Provider | What it installs or owns |
| --- | --- |
| `nds7.System` | Power button callback and RTC task. Timer 2 dispatches system tasks; timer 3 backs `System.ticks()` (low 32 bits, bus clock / 64). |
| `nds7.Input` | Touch calibration, VBlank input forwarding including X/Y, touch and lid. `keys()` reads the ten ordinary keypad bits directly. |
| `nds7.Wifi` | DSWifi FIFO. ARM9 still decides when to join. Without this provider `nds.Wifi.connect` fails. |
| `nds7.Sound` | libnds sound and microphone FIFO. An ARM9 tone requires it. |
| `nds7.Music` | Maxmod, including timer 0. Required for ARM9 effects, music and streams. |
| `nds7.Camera` | DSi camera FIFO. Without it the camera cannot open. |
| `nds7.Timer` | Optional timer 1, 8–1000 Hz. `start` fails for an invalid rate or a running timer. |

Assign each timer, sound channel, handler and FIFO channel one owner. In
particular, microphone capture uses timer 1. `nds.Mic.start` and
`nds7.Timer.start` reject a conflict. A simultaneous attempt can fail on
both sides. After `nds.Mic.stop`, allow ARM7 to process the stop message
before reusing timer 1. Keep native drivers off a timer in use. Native code calling libnds directly must
respect the service set. The SDK guards its own ARM9 calls; it cannot check
arbitrary C calls.

The microphone also supplies entropy for HTTPS. With custom startup, include
`nds7.Sound.init()` and leave timer 1 free during initial seeding. If the
microphone is unavailable, the entropy request fails. Native drivers can
participate in the same check through
[`nds7_timer.h`](../sdk/runtime/shared/nds7_timer.h): on ARM7, pair a successful
`nds7_claim_timer()` with `nds7_release_timer()` after stopping the hardware.
An ARM9 caller using libnds microphone capture directly must pair
`nds7_claim_mic()` and `nds7_release_mic()`. These nonblocking calls require
one foreground caller per CPU.

With no ARM9 entry, libnds still starts both CPUs and handles interrupts.
The ARM9 waits for completion and returns the ARM7 exit code. It runs no game
frame, renderer, Blood code or application audio initialization. Normal libnds
startup, LCD power and interrupt wakeups still cost power. The recorder sample
does not record audio or write a file. ARM7 libc does not offer the ARM9
filesystem. To save blocks using `nds.Fs`, add an ARM9 consumer.

## Messages and streams

Use `provide { nds_ipc.Console }` on both sides. There is one foreground writer
and reader per direction. The [two-way test](../tests/duo) fills both kinds of
queue, checks a short read and drains the data after the ARM7 entry returns.
The [wake test](../tests/duo/wake) verifies that removing the first item
from a full queue sends a notification, even if VBlank wakes the writer.
The [DSi test](../tests/duo/reuse) sends 640 blocks in each direction and checks
every byte as both processors reuse the slots. Run these with `tests/arm7`
from the SDK checkout after building the CLI.

* `nds_ipc.send(value)` and `nds_ipc.receive()` use a 16-word queue.
  `receive` returns `Option<u32>`; every bit pattern is valid.
* `nds_ipc.write(bytes)` copies 1–320 bytes into one of four slots.
  `nds_ipc.Port.size()` gives the next length. `nds_ipc.read(mut buffer)`
  copies a whole block and returns its length. Zero means empty or insufficient
  room. A short buffer leaves the block in place.
* A failed send or write leaves the queue unchanged. A full queue, a closed
  peer, a missing ARM9 application or an invalid length can cause failure.
  Drop telemetry, retry with a deadline, or stop a lossless recording and
  report overrun. No call waits for a reply or overwrites unread data.
* `nds_ipc.Port.wait()` yields until a FIFO interrupt or VBlank. A successful
  send wakes the reader. Reading from a full queue also wakes the writer when
  a slot becomes available. Check the queue or result again on wake. Apply a
  deadline to your own requests; the runtime cannot tell how long a job should take.
* On ARM9, read `nds_ipc.result()` **before** checking the queues. Once it
  returns `.Some(code)`, drain any remaining words and blocks. An empty queue
  observed earlier could have received a final item just before ARM7 returned.

ARM9 owns a 2,848-byte allocation in main RAM for the entire run (96 bytes
for the service-only ARM9). These figures include 64 extra bytes to preserve
an ARM7 trap, even when its name is in ARM7-only memory. ARM9 flushes the
area before passing its address via `FIFO_USER_01`. Indices and words use the
uncached alias. Each payload occupies
whole 32-byte cache lines. ARM9 flushes a written slot before publishing it and
invalidates a received slot before copying it out. Each direction copies once
on write and once on read. Neither side retains the caller's buffer. The FIFO
only carries startup and wakeups. A missed wakeup costs at most another VBlank
for a normally scheduled waiter. No IPCSYNC bits or DSP resources are reserved.

## Why entries first?

A worker can be a loop on ARM7: wait for a request, do a bounded amount of
work, then send a reply. A resident worker can install its own timer and keep
going while ARM9 is busy. A sequencer that needs a fresh request for every
beat stops as soon as it runs out of queued requests. The SDK leaves that
choice to the two programs. It creates no pool and schedules no periodic jobs
on behalf of the application.

For example, mono 16-bit PCM at 16 kHz needs one 320-byte block every 10 ms.
Four free slots cover just 40 ms. A 100 ms pause on the consumer will overrun
this queue even if the producer meets every deadline. Buffer more data in
the application or supply a native ring for that workload. A word command
and a block use independent queues; include a sequence number in both if
one identifies the other.

For timing measurements, use one CPU's clock for both ends of a round trip.
Count dropped blocks and missed periods separately. Record maximum service
time, queue occupancy, stack use and the time spent asleep and polling under
the same load. Compare DS and DSi on hardware. Emulator runs can check the
protocol and the generated code, but their timings don't predict radio IRQs
or deadlines on a console.

## Completion and limits

* Startup waits up to five seconds for the peer. A custom entry must call
  `ready()` within that window. Returning without it is a startup error.
* An ARM7 return publishes the result **before** the notification. ARM9 can
  read `nds_ipc.result()` (`None` while running), then drain the queues. All
  256 values, including `255`, are ordinary application return codes. The ARM7
  keeps servicing libnds until reset. Returning before `ready()` is a startup
  failure (code 254 on the service-only ARM9).
* A Blood trap on ARM7 is a separate failure. ARM9 reports the processor,
  reason and, when available, the function and expression, for example
  `crash: ARM7: integer overflow in sender.overflow (expr 9)`. The function ID
  is looked up in the ARM7 program's own table. A literal name is copied from
  ARM7 memory. The minimal ARM9 brings up a text console only on failure.
* You do not have to poll `result()` for failures. The runtime checks during
  startup (even before `ready()`), at frame and IPC calls, and when the ARM9
  application returns. Error reporting happens in the foreground. An ARM9 loop
  that never yields or calls the runtime can delay the message.
* Both ARM9 return and the ARM9 crash screen request a cooperative stop.
  Check `System.running()` regularly. A normal return waits up to 250 ms for
  ARM7; a crash does not wait. A power event or reset may end execution sooner.
  Do not rely on a finalizer for data that must survive power loss.
* The kit lowers Blood 0.0.28's 32-bit IR separately for ARM7TDMI (ARMv4T) and
  ARM946E-S (ARMv5TE). ARM7 files live under `build/arm7/`. The final link
  checks for 8 KiB of main stack and a 2 KiB user IRQ stack (8 KiB with
  `dsi = true`). Keep locals small: the compiler checks large frames, but
  recursion and native code can still exhaust the stack.
* With `dsi = true`, the SDK links the ARM7 Blood object as `blood.twl.o`.
  BlocksDS loads the application's code and globals in the DSi's extra 256 KiB
  of ARM7 RAM (NWRAM A), shared with DSi drivers and the native heap. Keep that
  bank mapped. The startup code and stacks stay in DS RAM. DS builds use
  `blood.o` in DS RAM, and the usual prelinked ARM7 is unchanged for games
  with no ARM7 entry.
* A Blood ARM7 entry that uses dynamic allocation gets a private 64 KiB page
  in main RAM, plus alignment padding. The ARM9 ELF reserves it. `heap_kb`,
  `stack_kb`, UI, TLS and crash logs are ARM9 options. ROM tests and Lab
  playback require an ARM9 entry. Host tests cannot emulate a second Blood
  program; use `emu run` for the complete ROM.

## Native extensions

Put ARM7 C files or static libraries directly in `c7/`. The SDK compiles `.c`
as Thumb for ARM7TDMI. Use a prebuilt `.a` to control optimization, instruction
set or DSi `.twl.o` placement. `arm7_wrap = ["function_name"]` passes explicit
C symbols to the ARM7 linker's `--wrap`. Declare the corresponding FFI symbols
in your application package. Keep ARM9 native code in `c/`.

DSi builds need **both** archives from the same DSWifi build. The kit supplies
them under `BLOOD_NDS_WIFI/lib/`. Projects with their own DSWifi must provide
matching headers, `libdswifi7.a` without `main`, and `libdswifi9.a`. The usual
prelinked `arm7.elf` remains the choice for games without an ARM7 entry.
