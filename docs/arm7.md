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
(`Timer.next`, `System.frame` or `nds_ipc.wait`) so FIFO and network threads
get a turn. Never run the Blood loop in an interrupt handler.

## Test the application on a computer

Keep application logic in a function that asks for the services it uses.
Provide `nds7.Console` and, for the transport, `nds_ipc.Console` at the entry.
Choosing the hardware layers does not install drivers. In custom mode call
`init()` and `System.ready()` as described below.

The [sequencer test](../examples/sequencer/beat/sequence_tests.blood) runs
the same `sequence` function on the host with `provide { nds7.Fake, nds_ipc.Fake }`.
Run `blood-nds sync` then `blood test --offline` in `examples/sequencer`.

* `nds7.FakeControl` sets the keypad and system counter, inspects startup
  and requests a stop. The fake starts before `ready()`. `System.frame()`
  counts calls; `Timer.next()` advances a running timer by one if needed.
  Use `advance_timer` to simulate missed ticks and `set_timer_busy` to model
  another owner.
* `nds_ipc.Fake` starts on ARM9. `nds_ipc.FakeControl.swap()` selects the
  other side of the same link. Send and receive through the regular API.
  `finish(code)` publishes the ARM7 result. `nds_ipc.wait()` increments
  `FakeControl.waits()` and returns immediately. Supply inputs or bound
  loops in tests. Run `sync` after changing `ipc_bytes` so the fake uses
  the same capacity as the console.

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

## Typed messages

With both entries, each direction has one byte ring, one foreground writer
and one foreground reader. Provide `nds_ipc.Console` on each CPU. Call
`nds_ipc.send(value)`, `nds_ipc.receive<T>()` and `nds_ipc.wait()` from code
that `needs { nds_ipc.Port }`. The same functions work in a host test:

```blood
test "one value crosses the link" {
    provide { nds_ipc.Fake } {
        assert nds_ipc.send(120u64)
        nds_ipc.FakeControl.swap()
        assert nds_ipc.receive<u64>()? == .Some(120u64)
        assert nds_ipc.receive<u64>()? is .None
    }
}
```

`T` must implement `bind.Pack`. Scalars, `Vec<u8>` and types with
`@derive(bind.Pack)` use the same API. **Define one enum per direction in a
shared package** when several kinds of message can arrive. Import that package
on both CPUs. Put a command and its data in the same variant. The encoding
carries the variant but no type ID: two unrelated types can accept exactly
the same bytes. Both sides must agree on the type and variant order. See the
[wire package](../tests/duo/wire) and its [two callers](../tests/duo/reuse).

* `send` encodes one value and never waits for the reader. `false` means the
  record did not fit, the peer closed or there is no other application. The
  ring is unchanged. Choose a policy: skip an update, retry with a deadline,
  or report an overrun. An oversized record will never fit, even after a wait.
* `receive<T>()` returns `Option<T>` and can fail with `Malformed`. Only an
  empty ring gives `.None`. A complete record is consumed before decoding.
  Invalid or truncated data fails, and `bind.finished` rejects trailing bytes.
  A damaged length that would exceed the published data fails before allocation;
  stop using that link because its next boundary is unknown.
* `wait()` yields to libnds until a FIFO interrupt or VBlank. Check your
  condition again. Each publication notifies the reader. Each removal
  notifies the writer: the first read might free too little space, and
  even a ring with some space left can have a waiting writer.
* On ARM9 check `result()` **before** `receive`. Once `result()` returns
  `.Some(code)`, drain any final messages. ARM7 could still publish a message
  between an earlier empty read and its return. The stop flag, return code and
  trap record have their own storage, so a full ring cannot block completion.

A game entry returns `u8`. Use `try` there to handle decoding errors explicitly.
For example, to wait on ARM9 for the next beat or the end of the sequencer:

```blood
fn listen() -> u8 needs { nds_ipc.Port } {
    loop {
        let done = nds_ipc.result()
        let .Ok(next) = try nds_ipc.receive<u32>() else { return 1u8 }
        if next is .Some(beat) {
            // Process the beat here.
            if beat == 0u32 { return 2u8 }
        } else if done is .Some(code) {
            return code
        } else {
            nds_ipc.wait()
        }
    }
}
```

### Sizing the rings

`ipc_bytes` in `nds.toml` is the capacity **in bytes per direction**. It is
optional and requires both entries. The default is 2048. Use a power of two
of at least 32, strictly less than half of main RAM. Both rings, the heaps,
code, assets and stacks must still fit. A power of two lets 32-bit producer
and consumer counters wrap without changing the ring offsets.

A record occupies `round_up(4 + encoded_length, 32)` bytes. Its little-endian
`u32` header holds the encoded length, excluding padding. A record can cross
the end of the ring. Even a zero-byte encoding occupies one line. The largest
encoding is `ipc_bytes - 4`; there is no separate message limit. For example,
a 2042-byte `Vec<u8>` has a two-byte length and fits exactly in an empty
default ring. Packing, the receive buffer and the decoded value still need
space in the sending or receiving CPU's heap. An allocation failure is a
Blood trap. Plan for live values as well as the bytes on the wire.

The default is the smallest power of two that fits four 320-byte `Vec<u8>`
messages and sixteen small commands at once: `4 * 352 + 16 * 32 = 1920`.
Space is shared by all messages in that direction. An idle reader on the
other CPU cannot take space from the return path.

| Value | `bind.Pack` bytes | Ring bytes |
| --- | ---: | ---: |
| `120u64` | 1 | 32 |
| `Vec<u8>` of length 27 | 28 | 32 |
| `Vec<u8>` of length 28 | 29 | 64 |
| `Vec<u8>` of length 320 | 322 | 352 |
| `Vec<u8>` of length 2042 | 2044 | 2048 |

The sender packs the value into a temporary vector and copies its encoding
into the ring. The receiver copies it into a private vector before unpacking.
This also applies to raw bytes: `Vec<u8>` adds a variable-length count and
the same four-byte record header as any other value.

ARM9 owns `96 + 2 * (32 + ipc_bytes)` bytes of main RAM throughout the run:
4,256 by default. With only an ARM7 application the control area is 96 bytes
and there are no rings. ARM9 flushes the area before publishing its address.
It accesses indices through the uncached alias on a line separate from the
payload. The writer copies both parts of a wrapped record before publishing
the index. ARM9 flushes outgoing lines before publication and invalidates
incoming lines before copying. The reader releases the space only after
copying. No application pointer crosses CPUs. `FIFO_USER_01` carries startup
and wakeups. IPCSYNC bits and the DSP remain available.

Run `tests/arm7` after building the CLI. The [two-way test](../tests/duo)
checks exact fit, oversize, malformed values and draining after return.
The [wake test](../tests/duo/wake) counts actual FIFO notifications on ARM9
so a VBlank alone cannot pass. The [reuse test](../tests/duo/reuse) checks
every byte through 640 round trips on both DS and DSi.

## Why entries first?

A worker can be a loop on ARM7: wait for a request, do a bounded amount of
work, then send a reply. A resident worker can install its own timer and keep
going while ARM9 is busy. A sequencer that needs a fresh request for every
beat stops as soon as it runs out of queued requests. The SDK leaves that
choice to the two programs. It creates no pool and schedules no periodic jobs
on behalf of the application.

For example, mono 16-bit PCM at 16 kHz needs 320 bytes every 10 ms. Sending
each chunk as a `Vec<u8>` costs 352 bytes including its length, header and
padding. The default ring holds five chunks (50 ms) if empty. A 100 ms
consumer pause would overrun it. `ipc_bytes = 4096` holds eleven such records.
Allow room for other messages and measure the time spent encoding and decoding
on the target console.

For timing measurements, use one CPU's clock for both ends of a round trip.
Count dropped messages and missed periods separately. Record maximum service
time, queue occupancy, stack use and the time spent asleep and polling under
the same load. Compare DS and DSi on hardware. Emulator runs can check the
protocol and the generated code, but their timings don't predict radio IRQs
or deadlines on a console.

## Completion and limits

* Startup waits up to five seconds for the peer. A custom entry must call
  `ready()` within that window. Returning without it is a startup error.
* An ARM7 return publishes the result **before** the notification. ARM9 can
  read `nds_ipc.result()` (`None` while running), then drain the incoming ring. All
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
* On DS, ARM7 Blood uses Thumb-1. The compiler shares integer codecs, loops
  over the one-byte `bind.Pack` write, uses byte comparison for `u8` slices
  and sizes the allocator's lookup tables for one 64 KiB page. The ARM7
  code, drivers and native heap share 96 KiB with the stacks. A managed DS
  link must leave at least 1 KiB for libc before the main stack: Maxmod
  allocates its worker at startup. Allow more for your own C allocations.
  In custom mode you budget for the drivers you enable.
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
