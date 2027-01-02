# blood-nds

Make Nintendo DS games in [Blood](https://blood-lang.org). Your game is plain Blood: no C, no FFI, and its tests run on your computer.

```sh
nix run github:ekisu/blood-nds -- new mygame
cd mygame
nix develop           # Blood 0.0.28, LLVM, blood-nds and an emulator
blood-nds test
blood-nds run
```

The shell includes the [BlocksDS](https://blocksds.skylyrac.net) SDK. Nix fetches the tools and builds libnds from source on the first run. To use another install, set `BLOCKSDS` and `WONDERFUL_TOOLCHAIN`.

## A game

```
mygame/
  nds.toml        name, title in the DS menu, memory
  assets/         pictures, models, sounds and music: hero.png becomes assets.HERO
  game/           your code and tests
  c/              optional C and assembly files of your own
  icon.bmp        optional menu icon, 32x32 with 16 colors
  flake.nix       pins the blood-nds version
```

`.nds/` and `build/` are generated. `.nds/nds` is the DS package, copied from the tool on every build so it always matches the C runtime. To try local changes to blood-nds in a game, create it with `--from path:/your/blood-nds`.

To move a game to a newer blood-nds, run `nix flake update blood-nds`. When upgrading to Blood 0.0.28:

1. Set `toolchain: "0.0.28"` in each `workspace.blood` and enter the new shell.
2. Run `blood-nds sync`, then `blood pkg update` in workspaces with Blood dependencies such as `ui` or `tls`. Review `package.lock` and run `blood pkg fetch --frozen`. Commit the new pins and locks.
3. Run `blood-nds check`. If you are moving from 0.0.25 or earlier, check the following rules. Each external package must declare its namespace. List sibling packages you call in `deps` or `test_deps`, and use public accessors for another package's private fields. In a pattern, `{ NAME }` now always makes a local: write `{ NAME: NAME }` to match a constant.

`nds.Video.fade` now takes a `nds.FadeLevel`, an `i32` from -16 to 16, and no longer cuts other numbers. Calls with a number in range, such as `fade(.Top, -5i32)`, stay as they are. The compiler points at the rest:

- A variable: compare it, which cuts it as before.

  ```blood
  fn dim(level: i32) needs { nds.Video } {
      nds.Video.fade(.Top, if level < -16i32 { -16 } else if level > 16i32 { 16 } else { level })
  }
  ```

- Your own layer for `nds.Video`: write `fn fade(screen: nds.Screen, level: nds.FadeLevel)` instead of `level: i32`. What it does with `level` can stay, as it is still an `i32`.

The channels of a `nds.Color` are now `nds.ColorChannel`, a `u32` from 0 to 31. Colors written with numbers in range stay as they are. Where a variable goes in, keep its low 5 bits, as before, with `%`: the compiler does not see what `& 31u32` leaves.

```blood
fn rgb(r: u32, g: u32, b: u32) -> nds.Color { nds.Color { r: r % 32u32, g: g % 32u32, b: b % 32u32 } }
```

A function asks for the parts of the console it uses, and `main` provides the real ones:

```blood
pub fn frame(mut s: State) needs { nds.Frame, nds.Video } {
    let input = nds.Frame.next()        // waits for the next of 60 frames a second
    if input.holds(.Right) { s.x += 2i32 }
    nds.Video.draw(0u32, assets.HERO, s.x, s.y)
}

pub fn main() -> u8 {
    provide { nds.Console } {
        let s = State.new()
        while true { frame(mut s) }
    }
    0u8
}
```

Tests swap in a console made of memory, with the input written out:

```blood
test "right moves the hero" {
    provide { nds.Fake([nds.Input { held: nds.Key.Right.bit() }]) } {
        let s = State.new()
        frame(mut s)
        assert nds.FakeControl.at(0u32) == .Some(nds.Drawn { image: assets.HERO, x: 122i32, y: 88i32 })
    }
}
```

| Service | What it does |
| --- | --- |
| `nds.Frame` | Wait for the next frame, read keys and stylus |
| `nds.Video` | 128 sprites per screen: turn, scale, flip, see-through at a level of your choice; background color, one for all or each row, and fades |
| `nds.Layer` | Three scrolling tile layers per screen, of any size, with tiles you can change. They bend row by row, and the back one can turn and scale |
| `nds.Palette` | Show other colors in place of those of the sprites and layers, without drawing them again |
| `nds.Text` | 32x24 text on each screen |
| `nds.Canvas` | Free pixels, boxes, lines and pasted pictures, on each screen |
| `nds.Pixels` | Put pictures together in memory, with holes and cut at the edges |
| `nds.Surface` | Boxes and smooth text over the bottom screen or both; draws only what changed |
| `nds.Space` | 3D on the bottom screen: camera, lights, textured models, loose triangles |
| `nds.Sound` | One square-wave tone at a time |
| `nds.Audio` | Recorded effects and music |
| `nds.Stream` | Sound your program computes |
| `nds.Mic` | Loudness and samples from the microphone |
| `nds.Save` | One save of up to 4 KB, as `NAME.sav` on the flashcard |
| [`nds.Fs`](docs/fs.md) | Read NitroFS and read or write regular card files through `std.sys.Fs`, including positional I/O and best-effort replacement |
| `nds.Files` | Files and folders on the SD card, with sizes and dates, and the game's own at `nitro:/`. One can stay open for quick reads anywhere in it |
| `nds.Memory` | Load a picture, texture or sound ahead of time and keep it |
| `nds.Clock`, `nds.Machine` | Date, microseconds, battery, user name, DSi speed, stack used |
| [`nds.TimeSource`](docs/system-clock.md) | Monotonic timing and waits. Supply `std.sys.Clock` explicitly with `nds.Clock.AssumeUtc`, a UTC sample or a known fixed offset. |
| `nds.Camera` | The DSi's two cameras, onto the canvas |
| `nds.Wifi` | Join saved networks, check the connection, read its signal and counters, and leave |
| `nds.Transfer` | Background copies, TCP dialing, file transfers, cancellation and combined wait |
| `nds.Sockets` | IPv4 and IPv6 TCP streams and UDP datagrams through `std.sys.Net` |
| [`nds.Random`, `nds.TlsRoots`](docs/security.md) | Optional `std.sys.Random` and `std.sys.TlsRoots` over Mbed TLS and the ROM trust store (`https = true`) |
| `nds.Log` | Notes and screenshots for you while developing |

`nds.Keyboard` is a ready-made stylus keyboard, and `nds.inflate` unpacks deflate, the compression of zip, PNG and many protocols. `sdk/nds/nds.blood` documents every call, and `tests/suite` uses them all. `nds.Fake` covers the picture, sound, save and log in tests; put `nds.FakeDevice` inside or around it for the rest.

`examples/breakout` is a complete small game, and `examples/timer` an interface made with `ui`.

## Assets

| File | Becomes | Rules |
| --- | --- | --- |
| `assets/hero.png` | `assets.HERO` | A sprite size, 8x8 to 64x64. Up to 15 colors takes a quarter of the memory |
| `assets/backgrounds/sky.png` | `assets.BACKGROUND_SKY` | Sides are multiples of 8; up to 14 colors in each 8x8 tile. One of up to 256x256 can have 224 colors anywhere, for layer 2 |
| `assets/textures/wood.png` | `assets.TEXTURE_WOOD` | Sides are 8, 16, 32, 64, 128 or 256 |
| `assets/fonts/title_16_28.ttf` | `assets.FONT_TITLE_16`, `assets.FONT_TITLE_28` | TTF or OTF; the name ends with the sizes in pixels, 6 to 96. ASCII only |
| `assets/models/ship.obj` | `assets.MODEL_SHIP` | Up to 2,048 triangles |
| `assets/sounds/jump.wav` | `assets.SOUND_JUMP` | |
| `assets/music/theme.xm` | `assets.MUSIC_THEME` | MOD, XM, S3M or IT |
| `assets/files/...` | `nitro:/...` | Read with `std.sys.Fs` via [`nds.Fs`](docs/fs.md) or with `nds.Files` |

The build says what to change when a file does not fit these rules.

### Other colors for the same pictures

`nds.Palette.replace` shows other colors in place of those in the PNGs, for a hit, a team or a sunset. The pictures stay where they are:

```blood
let red = nds.Color { r: 31u32, g: 0u32, b: 0u32 }.bits().to_u16()
let blue = nds.Color { r: 0u32, g: 0u32, b: 31u32 }.bits().to_u16()
nds.Palette.replace(.Bottom, [red], [blue])   // what is red in the pictures shows blue
nds.Palette.replace(.Bottom, [], [])          // the pictures' own colors again
```

A list counts for every layer and every sprite of up to 15 colors on that screen. To change one picture alone, give it a shade that no other has. Sprites with more colors, the backdrop, text, the canvas and 3D keep theirs.

### How much of a ghost shows

A sprite with `ghost: true` is see-through, half and half with what is behind it. `nds.Video.ghost_alpha` changes that for a screen, from 0, nothing, to 16, solid. A halo that comes in little by little:

```blood
fn show_halo() needs { nds.Frame, nds.Video } {
    nds.Video.sprite(1u32, nds.Sprite { image: assets.HALO, x: 96i32, y: 64i32, ghost: true })
    for n in 0u32..17u32 {
        let _ = nds.Frame.next()
        nds.Video.ghost_alpha(.Bottom, nds.GhostLevel(n))     // the halo gets n / 16, and what is behind it the rest
    }
}
```

A level is a `nds.GhostLevel`, a `u32` that is never above 16, so `ghost_alpha(.Bottom, 17)` does not compile. Neither does a variable that could be more. `nds.GhostLevel(n)` is for one that you know fits, as in the loop above: if it does not, the game stops. Compare any other first:

```blood
fn glow(power: u32) needs { nds.Video } {
    nds.Video.ghost_alpha(.Bottom, if power > 16u32 { 16 } else { power })
}
```

`nds.GhostLevel.check(power)` is another way, and answers an `Option`. `nds.Video.fade` takes a `nds.FadeLevel`, an `i32` from -16 to 16, in the same way.

The level is one for all the ghosts of a screen, and changes at once: set it right after `nds.Frame.next`. Ghosts with more than 15 colors stay half and half. Sprites do not mix with each other, only with layers, the canvas, 3D and the backdrop.

### Pictures loaded while the game runs

A game with more art than fits in memory, or made of files from elsewhere, keeps pictures in lists of 16-bit pixels: a `nds.Color.solid` for each point, and 0 for a hole. With tiles of 16x16, one after another in a file:

```blood
let .Some(file) = nds.Files.open("/tiles.bin") else { return }
let tile: [u16; 256] = [0u16; 256]
let _ = nds.Files.read_pixels(file, n * 512u32, mut tile)      // tile n, straight from the card
nds.Canvas.paste(tile, nds.Cut { wide: 16i32, w: 16i32, h: 16i32 }, x, y)
nds.Files.close(move file)
```

A `nds.Cut` picks one picture of a longer list, so tiles that are used often can wait in one sheet. To scroll, put them together with `nds.Pixels.paste` in a list bigger than the screen, and paste the part in view on the canvas.

A map that moves under the player is cheaper with `nds.Canvas.scroll_on(.Top, x, y)`: the console shows the canvas from that point on and wraps at its edges, and the pixels stay where they are. Paste only the row or column that came in, at its place modulo 256 and 192. What has to stay still on the screen moves with the rest, so paste it again at its new place. A frame sends to the screen only the 16-pixel columns of each row that changed.

An emulated DS at 67 MHz takes:

| | |
| --- | --- |
| 495 tiles of 16x16, a third of the pixels of most being holes, into a list | 14.5 ms |
| 240x176 pixels of that list, on the canvas | 2.8 ms, or 7 when it moves by an odd number of pixels |
| 64 tiles of 512 bytes from a card, with the file open | 7.8 ms, and 27 with `read_part` |
| 4 KB out of `nds.inflate`, from 1.4 KB | 4.4 ms |

`cd tests/suite && ../../build/blood-nds emu run` measures them again. A DSi's processor is twice as fast and has a cache, but its card is a real one, so measure there what matters.

## Settings

`nds.toml` is read as TOML. Quote string values and use `true` or `false` for switches. It takes `name`, `title`, `author`, `entry`, [the optional ARM7 settings](docs/arm7.md), `heap_kb` (up to 3072), `test_heap_kb` (the heap in the ROM of `test --rom`, the same as `heap_kb` unless given), `stack_kb` (see [Limits](#limits)), `dsi`, `https`, `ui` and `crash_log` (see [On a real DS](#on-a-real-ds)). With `dsi = true` the game opens only on a DSi, runs at 134 MHz and may use up to 12288 KB. Without it the game runs on every model, and `nds.Machine.is_dsi` tells them apart.

### Run code on ARM7

Your game runs on ARM9 by default. To give ARM7 its own loop, set both
`entry = "game.main"` and `arm7_entry = "beat.main"`. Set just `arm7_entry`
to let ARM9 wait for the ARM7 application to finish. With both entries, an
`nds_ipc.Link<Down, Up>` gives each CPU an end with its own message types.
`ipc_bytes` sets the ring capacity in each direction (default: 2048). See
[the examples, services and typed messages](docs/arm7.md).

### Joining Wi-Fi

`nds.Console` supplies `nds.Wifi`. The console tries the networks saved in
its settings. `nds.Wifi.connect(15u32)` waits up to 15 seconds. To keep the
game running while joining, start once and check the result on later frames:

```blood
priv fn join() -> bool needs { nds.Wifi, nds.Frame } {
    nds.Wifi.join(15u32)
    while nds.Wifi.joining() { let _ = nds.Frame.next() }
    nds.Wifi.online()
}
```

`nds.Wifi` and `nds.Transfer` share the console's
network. `nds.Console.Emulated` runs these services on the emulated DS.
`nds.FakeDevice` simulates them in memory. Close connections and sockets
before calling `nds.Wifi.leave()`.

### TCP and UDP with the Blood standard library

Join Wi-Fi first. In `provide { nds.Console, nds.Sockets }`,
`std.sys.Net` uses lwIP on the console. Code that only needs `std.sys.Net`
can also run with `std.sys.Net.Live` on a computer or `std.sim.SimNet` in a
test. Use the layer on the game thread. Close sockets before leaving Wi-Fi
and reopen them after joining.

The socket addresses are numeric IPv4 or IPv6. An IPv6 scope ID must fit
lwIP's 8-bit interface index. The game can join with either address family;
`nds.Wifi.ipv4()` reads the address and subnet mask together as
`std.sys.Ipv4Addr` values. It returns `.None` when offline or on an IPv6-only
link. On an IPv6-only link the SDK checks association and address lifetime,
since the router probe needs IPv4.

`nds.Wifi.link()` returns a `nds.WifiLink` for a status screen or a log, or
`.None` when offline. It only reads what DSWifi already counts:

| Field | DS | DSi with `dsi = true` |
| --- | --- | --- |
| `channel` | 1 to 14, when the console joined | The same |
| `signal` | `.Raw`: 1 to 255 in the radio's own units, higher is stronger | `.Dbm`: dBm, about -40 strong and -90 weak |
| `rx_packets`, `tx_packets` | Packets the driver received, and accepted for sending | The same |
| `rx_dropped`, `tx_dropped` | Packets that found the driver's buffers full | The same |
| `disconnects` | `.None` | Ended links and failed attempts, including the game's own `leave` |

The two signal scales cannot be converted or compared. `signal` is `.None`
until a beacon of the access point is measured, and keeps the last reading
when beacons stop. The counters are totals since Wi-Fi first started, across
reconnections. Subtract two readings with `wrapping_sub`. They do not show packets lost
in the air, in the DSi's Wi-Fi card or in a socket's queue; DSWifi has no
reading for bit rate, noise or retransmissions.

```blood
priv fn bars() -> u32 needs { nds.Wifi } {
    let .Some(link) = nds.Wifi.link() else { return 0u32 }
    match link.signal {
        .Some(.Dbm(n)) => if n >= -60i32 { 3u32 } else if n >= -75i32 { 2u32 } else { 1u32 },
        // A DS has no dBm: choose limits for it by measuring.
        .Some(.Raw(_)) | .None => 1u32,
    }
}
```

In tests, `nds.FakeWifiControl.set_link` chooses what `link()` returns while online.

#### Datagrams

This example works with either family. For example, use
`.V4 { ip: std.sys.Ipv4Addr { addr: 0u32 }, port: 47777u16 }` for all local
IPv4 addresses. The port is in host byte order.

```blood
priv fn echo(here: std.sys.SocketAddr) needs { std.sys.Net, nds.Frame } fails { std.sys.IoError } {
    let fd = std.sys.bind_udp(here)?
    defer std.sys.Net.close_quiet(move fd)
    std.sys.Net.set_nonblocking(fd, true)?
    let packet = std.bytes.Bytes.with_capacity(1224u64)
    for _ in 0u32..600u32 {
        let _ = nds.Frame.next()
        packet.clear()
        let from = try {
            std.sys.Net.recv_from(fd, mut packet, 1200u64)?
        } catch {
            std.sys.IoError { kind: .WouldBlock, .. } => continue,
            e => fail e,
        }
        let _ = std.sys.Net.send_to(fd, from.addr, packet.view_of())?
    }
}
```

Datagram sockets start non-blocking. `recv_from` appends one datagram.
`clear()` keeps storage. Reserve the maximum payload plus 24 bytes: a
truncation probe and 23 bytes for the sender's family, address, port and
scope. An oversized packet is discarded with `EMSGSIZE` and leaves previous
contents intact. An empty datagram succeeds with `len == 0`; an empty queue
gives `WouldBlock`. `std.sys.dial_udp` selects a fixed peer.

On a DSi build a socket keeps up to 47 datagrams that the program has not read
yet, and drops the next ones. Each takes 1600 bytes of the C heap, even a small
one, so a full socket holds about 74 KB. Other builds keep 9. Read until `WouldBlock` in every frame.

#### Streams

`connect` takes an optional timeout. The returned socket is blocking.
`recv_upto` appends up to the requested count, and with a positive limit a
zero result means EOF. A stream read can return only part of a message.

```blood
priv fn request(peer: std.sys.SocketAddr) -> std.bytes.Bytes
    needs { std.sys.Net } fails { std.sys.IoError } {
    let timeout = std.os.Timespec { sec: 3i64, nsec: 0i64 }
    let fd = std.sys.Net.connect(peer, .Some(timeout))?
    defer std.sys.Net.close_quiet(move fd)
    std.sys.Net.send(fd, b"status\n")?
    std.sys.Net.shutdown_write(fd)?
    let answer = std.bytes.Bytes.with_capacity(256u64)
    let _ = std.sys.Net.recv_upto(fd, mut answer, 256u64)?
    answer
}
```

For a game loop, use `connect_start` and `connect_finish`, or `listen`
and `accept_nonblocking`. Set the listener itself to non-blocking first;
`accept_nonblocking` sets the mode of the accepted socket. Use `send_from`
to track partial writes. A blocking operation can delay the next frame.
For name resolution, add [`nds.Dns`](docs/dns.md) to provide `std.sys.Dns`.
For Blood’s `http.Client`, see the [HTTP and HTTPS examples](docs/http.md).
On a controlled LAN, the [SNTP example](docs/sntp.md) can supply UTC
without reading the console calendar. SNTP does not authenticate the time.
See [socket readiness and TCP migration](docs/poll.md) for `nds.Poll`,
`nds.FramePoll`, `nds.SocketInfo` and handing streams to `nds.Transfer`.

### Background transfers

`nds.Transfer` runs one local copy at a time, even with Wi-Fi off.
`copy(from, to)` requires a new destination. Leave both files alone until
`copied()` reports `Done`, `Broken` or `Full`. `stop_copy()` keeps the bytes
already written. A game that only copies files can use `needs { nds.Transfer }`.

After joining with `nds.Wifi`, use `nds.Transfer` to send a file over TCP.
Press B to cancel.

```blood
priv fn upload(host: str, path: str) -> bool needs { nds.Transfer, nds.Frame } {
    let .Some(c) = nds.Transfer.open_soon(host, 9000u32, 10u32) else { return false }
    defer nds.Transfer.close(move c)
    let sending = false
    loop {
        let .Some(p) = nds.Transfer.progress(c) else { return false }
        if p.state == .Done {
            if sending { return true }
            if !nds.Transfer.send_file(c, path, 0u32) { return false }
            sending = true
        } else if p.state != .Moving { return false }
        if nds.Frame.next().presses(.B) { return false }
    }
}
```

`open_soon` runs DNS lookup and the TCP handshake in the background. The
timeout starts after lookup. `send_file` and `receive_file` use plain TCP
connections from `attach_socket` or `open_soon`. `receive_file` runs until the peer
closes. `progress(c)` reports the current job on that connection. Check
`nds.Transfer.problem()` immediately after a failed start or a `Broken`
or `Full` result. `nds.Transfer.close(move c)` cancels a pending job and
releases the connection. `nds.Transfer.wait()` wakes for completed network
jobs, idle transfer streams, TCP sockets and listeners. On `false`, draw the next
frame. For individual socket events use [`nds.Poll`](docs/poll.md).

`nds.TransferConnection` is linear. Close it or return the stream to
`nds.Sockets` with `nds.Transfer.detach_socket(move c)`.
Success gives a nonblocking `std.os.Fd`; use `nds.SocketInfo.peer(fd)` for
its address. Failure returns the connection to retry or close.

### HTTP and HTTPS

Use Blood's `http.ClientRequest` builders and `http.Client.execute`.
The [HTTP example](docs/http.md) shows GET and POST with custom headers,
DNS, limits, a frame-driven GET and a DSi HTTPS build. The client reports
`http.ClientError` directly. For tests, use simulated sockets and DNS as
in [the request tests](examples/http/game/official_tests.blood).

For cleartext HTTP the example uses `http.ClientFetch` with `tls.Disabled`.
For HTTPS it uses `http.Client.Reactor` with
[`nds_tls.MbedTls`](docs/tls-provider.md). Set `https = true` to link
the ARM9 TLS 1.3 client, [random source and trust roots](docs/security.md).
The game supplies an explicit UTC clock for certificate checks. The demo
asks you to confirm the RTC already shows UTC before joining Wi-Fi.
Request deadlines use only the monotonic counter.

`blood-nds build` supplies the same Mbed TLS headers and ARM9 profile to
[game C files](#your-own-c) in `c/`. Include `<mbedtls/ssl.h>` or `<psa/crypto.h>`
directly. The kit selects the library and packs the roots. See
[building HTTPS](docs/tls-provider.md#building-https) for Windows and Nix.

The first request for random bytes in each run collects microphone noise
for a quarter of a second. If the game is recording, the runtime uses the
game's samples: keep the recording private. A saved seed alone is never
enough. An absent, silent, stuck or looping microphone can prevent TLS.
The entropy source is experimental; avoid sensitive credentials.

### Faster Wi-Fi with `dsi = true`

A DSi has memory to spare, so its programs get their own build of [DSWifi](https://github.com/blocksds/dswifi), from `nix/dswifi.nix`: larger windows and queues, 19 connections instead of 7, and fewer copies of each packet. The changes are in `nix/dswifi.patch`.

## Interfaces with `ui`

[`ui`](https://blood-lang.org), Blood's own interface library, runs on the DS too: rows, columns, buttons, sliders and themes, touched with the stylus. A game that does not turn it on pays nothing for it.

1. In `nds.toml`: `ui = true`, with a `heap_kb` of at least 1280.
2. In `workspace.blood`, add `".nds/nds_ui"` to `members`.
3. In `game/package.blood`, add:

   ```blood
   Dep { name: "nds_ui", caps: [], allow_ffi: true }
   Dep { name: "ui", source: .Blood, allow_ffi: true, allow_callbacks: ["blood_ui_live_relayout_cb"] }
   ```
4. Run `blood-nds sync`, then `blood pkg lock`, which downloads `ui` once.

```blood
let s = State {}
nds_ui.run<State, Msg>(nds_ui.Look { area: .Both, fonts: [assets.FONT_BODY_12, assets.FONT_TITLE_28] }, mut s, draw, on, tick)
```

`draw` describes the interface, `on` answers its messages, and `tick` reads the buttons on every frame. `area` is the bottom screen, which leaves the top one for 3D and sprites, or both screens as one tall one. `nds_ui.font(1u8)` in a `ui.Style` picks the second font. A game with its own loop uses `nds_ui.open` and `Screen.frame`, and draws over the interface with `nds.Surface`. `examples/timer` is a whole program with tests.

- `ui` works only when something changed. On a small page of the bottom screen, a DSi should take about 18 ms for a tap, 21 ms for a new page and 21 ms for a list that scrolls: two frames, and a DS takes more. These times are estimates, not yet measured on a console. The same page drawn straight on `nds.Surface` took a DSi 5, 8 and 7 ms. Do not change the state on every frame: draw what moves with `nds.Surface`.
- Animations of `ui` run, at an estimated 7 ms a frame on a DSi, after a first one of 19 ms. They count frames, so a late frame slows them down.
- `room` in `nds_ui.Look` is how many boxes, texts and buttons have memory from the start. The default, 128, takes about 1270 KB of the heap, and 32 take 380. An interface with more than `room` still works, and asks for more memory while it runs.
- Sizes are in pixels. Text is ASCII. Boxes, borders, round corners, see-through colors and wrapped text are drawn; images, shadows, gradients and blur are not.
- The program gets a stack of 64 KB, unless `stack_kb` says more, and the log says how much of it was used.
## Your own C

For something `nds` does not have, or a loop that must be as fast as it gets, put `.c` files in `c/`. They can use [libnds](https://blocksds.skylyrac.net/docs/libnds/) with `#include <nds.h>`, and are compiled with the game for the main processor (ARM9). Blood declares what they have as a service:

```c
#include <nds.h>
u32 mygame_sum(const u16 *numbers, u32 count) { // a list is a pointer and a count
    u32 sum = 0;
    while (count--) sum += *numbers++;
    return sum;
}
```

```blood
pub extern service Fast { fn sum(numbers: [u16]) -> u32 = "mygame_sum"; }

pub fn main() -> u8 {
    provide { nds.Console, Fast } {
        let sum = Fast.sum([1u16, 2u16])
        nds.Text.print(0u32, 0u32, "$sum")
    }
    0u8
}
```

`c/` also takes assembly: `.S` goes through the C preprocessor first, so it can use `#include` and `#define`, and `.s` goes straight to the assembler. It gets the flags of the C files. Say which syntax and instruction set you write in, and that a name is a function, so the linker knows how to call it:

```asm
    .syntax unified
    .arm
    .section .text.mygame_double, "ax", %progbits
    .global mygame_double
    .type mygame_double, %function
mygame_double:
    add r0, r0, r0
    bx lr
```

`.include` and `.incbin` look for files in `c/`. Keep what they name there: the tests only run again for changes in the game's folders. Assembly is assembled on every build, as C is when its own `asm` has one of these two; other C is kept between builds.

`game/package.blood` lists the names: `ffi: Ffi { symbols: ["mygame_sum"] }`. Start them with your game's, so they do not clash with the console's. Blood does not check C: a wrong pointer can corrupt anything, and code that sets up video, sound or interrupts by itself can get in the way of `nds`.

Data marked `DTCM_DATA` or `DTCM_BSS` goes to the fast memory that the stack also uses. There are about 500 bytes for a game. With more, the fast part of the stack is 2 KB smaller, or 6 KB with up to about 6,600 bytes, and the whole stack with it. Up to about 9,200 bytes fit: then 3 KB of the stack are fast, main memory makes up for the rest, so the stack has its 27 KB again, and `malloc` has 9 KB less. The build picks the smallest of these by itself, and there is nothing to set.

Code marked `ITCM_CODE` goes to 32 KB of fast memory, where it does not wait for the cache. Yours comes first: what you leave free gets the parts of Blood, of `nds.Surface` and of `ui` that a program runs the most, if yours uses them. `tools/llvm/fast.blood` has the list.

## On an emulated DS

`blood-nds` has a DS without a window, which runs as fast as your computer can: often 8 to 14 times faster than the console, and less for a program that never rests. With `dsi = true` it is a DSi, with its memory and its 134 MHz, and needs no files from a real one. There are three ways to use it.

### In a test: `nds.Console.Emulated`

It is the same console as `nds.Console`, for a test. Your code runs on your computer, so the test sees its variables, and a DS does what it asks, so the test also sees the screen:

```blood
test "right moves the hero on the screen of a DS" {
    provide { nds.Console.Emulated } {
        let s = State.new()
        nds.Console.EmulatedControl.hold(nds.Input { held: nds.Key.Right.bit() })
        for _ in 0..30 { frame(mut s) }
        assert s.x == 180i32
        let sky = nds.Color { r: 0u32, g: 0u32, b: 0u32 }
        assert nds.Console.EmulatedControl.pixel(.Bottom, 188u32, 96u32) != sky
    }
}
```

| | `nds.Fake` | `nds.Console.Emulated` |
| --- | --- | --- |
| Answers | What the game asked for: "the hero is at 122, 88" | What the player sees |
| Misses | A hero behind a layer, or with a transparent picture | How fast a real DS is |
| Costs | Nothing | A fraction of a second for each test |

Use the fake for the rules of the game, and this one for a few tests of what shows. `hold` keeps keys and the stylus down until the next `hold`. Each `provide` turns on a new console with an empty SD card, at noon of January 1st, 2026. `nds.Log.shot` saves both screens in `build/shots/`.

Run these with `blood-nds test`. It builds a ROM with the runtime and your assets, and again only when they change; plain `blood test` cannot do that. Services of your own C are not on this console.

### The whole game: `emu run`

`blood-nds emu run` builds the game and runs it. It prints what `nds.Log.line` wrote, saves `out.log`, each `nds.Log.shot` and the last screen in `build/emu/`, and exits with 1 if the game crashed, hung or returned anything but 0. It stops after 60 seconds of the console's time; `emu run 10` stops after 10. If the emulator itself stops making progress, a separate watchdog allows 300 real seconds to start and 30 between frames. Set `NDS_EMU_START_TIMEOUT` and `NDS_EMU_PROGRESS_TIMEOUT` in whole seconds to change these limits.

To send [structured `std.Log` events](docs/logging.md) to the same log, add `nds.StdLog(.Info)` alongside `nds.Console`.

A script plays the game: `blood-nds emu run 10 tests/start.txt`. Each line starts with the frame it happens in, and there are about 60 a second:

```
120 touch 60 140 5     # x and y on the bottom screen, and for how many frames
200 RIGHT 30           # hold a key for 30 frames
240 shot               # save both screens as frame-240.png
300 offline 600        # nothing on the network answers for 600 frames
"halfway" offline 600  # the same, from when the game writes this line with nds.Log.line
```

A game does not always take the same time, on a network for example. A script can wait for what it says instead:

```
limit 120              # all of it takes no longer than 120 seconds
wait "ready" 20        # until the game writes this line, or fail after 20 seconds
10 A 6                 # from here, frames count from the wait
30 shot
wait "over" 60         # begins when the steps before it are over; a line written meanwhile counts too
reset                  # the last line: leave the game when all is done
```

With a `wait`, `emu run` also exits with 1 when the game ends, or SECONDS are over, before the script.

### Playing by frame: `emu replay`

`blood-nds emu replay CARD [SECONDS] [EXTRA]` runs a game from a folder like the console's SD card. It starts at the fixed date of `emu run`. A controller reads the game's log and a line `.frame N` before each frame, starting at 0. Send any number of steps for that frame, then `.go N` on a line of its own. The steps are the ones of `emu live`: for example, `A 6` holds A for six frames and `shot` saves both screens after this frame. A local server can send its replies before the same `.go N`.

Put reusable files in `CARD`. The first run makes a template under `build/emu-cards` from the names and contents of these files. A DS also puts the ROM on its card. The two most recently used templates stay on disk. A running game can keep using its private mapping after another game removes the template. Waiting for the cache lock takes up to `NDS_EMU_QUEUE_TIMEOUT` real seconds (300 by default), separately from the startup allowance.

Each run discards its changes. `EXTRA` is a second folder of files to add only to this run, such as a temporary login. It may share directories with `CARD` but cannot replace a file. Keep both folders and `build/` private. `blood-nds clean` also removes the templates.

Every frame is drawn. The emulator waits for the controller before advancing, and fails on EOF, a wrong frame number or a missing acknowledgment. `NDS_EMU_PACE=1` also holds replay to the console's speed, to check the same play at real pace. Use `emu live` for servers with a clock of their own.

For a local server, start the controller, server and emulator together in a Linux network namespace with only the loopback interface up. The game sees `127.0.0.1` as `10.64.0.1`. If any other interface is present, replay keeps networking off, even on `net on`.

### On the internet: `emu live`

`blood-nds emu live CARD` runs the game at the console's own speed, with today's date, the internet and a copy of the folder CARD as its SD card. `emu live CARD 900` stops after 900 seconds. `NDS_EMU_PACE=4` makes the console four times as fast, for a server on this computer that does not mind. Standard input plays, one step to a line and without the frame: `A 10`, `touch 60 140 5`, `shot`, and `net off` or `net on` to cut the internet while the Wi-Fi stays joined. So a program can read what `nds.Log.line` writes and press keys in answer.

The console finds an open network already in its settings, and this computer passes its connections on: 10.64.0.1 is the computer itself. DNS, TCP and HTTPS are the real ones. WPA2, the radio, its speed and what it loses are not there, and neither is the DSi's own Wi-Fi.

### Your tests as ARM code: `test --rom`

`blood-nds test --rom` puts the `test` blocks themselves in a ROM and runs each on a DS of its own, several at a time. They get the console's processor, memory and stack. `-k TEXT` picks those with TEXT in the name. Tests that use `?`, a `std.Tape` or `nds.Console.Emulated` are skipped, and it says so.

### Tests that passed before

Blood remembers the tests that passed and does not run them again until code they reach changes. `blood-nds` keeps those on `nds.Console.Emulated` and in the ROM too, but any edit of the game's packages runs them all again. It also counts the test tools, runtime, emulator, compiler, settings, `assets/` and `c/`, and says how many it kept. Another checkout can reuse those results and their pictures. Blood keeps its own results per checkout, so the other tests still run the first time there. With `-k`, blood-nds runs the selected ROM and emulated tests again. Blood can still reuse a plain test. `BLOOD_NO_VERDICT_CACHE=1` forces all selected tests to run: do that before a release. On this computer, tests that read files, the environment or the network run every time, and so do those that use `dbg` or `nds.Fake`. Keep them short: `--slowest 10` shows which are not.

### What it cannot tell

The emulator is [melonDS DS](https://github.com/JesseTG/melonds-ds). Its pictures are the DSi's, but keep these for a real console:

- **Speed.** It has no data cache, so a frame that fits here may not fit there. In `tests/suite`, 3D takes a third to a half less time than on a DSi, and canvas lines a quarter to a third more. Under `nds.Console.Emulated`, times mean nothing.
- **Your own C.** Forgetting `DC_FlushRange` before a DMA works here and fails on a DS.
- **What comes from outside.** The microphone hears nothing, except in `emu live` and `emu replay`, where it hears the noise that HTTPS needs. The cameras see a made-up picture. The Wi-Fi is an open network that goes through your computer, which programs find at `10.64.0.1`: a server that listens on `127.0.0.1` is enough to test a client. WPA2, the radio and its speed are not there. Except in `emu live`, the console's time runs faster than the network's, so a wait of 18 seconds may be over in two: `NDS_EMU_PACE=1` holds `emu run` to the pace of a console, for tests against real servers.

## On a real DS

`blood-nds send HOST:PORT [DIR]` builds the game and uploads it to an FTP server such as ftpd. Copying `build/NAME.nds` to the card works too.

If the game crashes, the top screen turns red and says why and where: `index out of bounds in game.step (expr 41)`. In the game's folder, with the source that ROM was made from, `blood-nds where game.step 41` says which line that is. It works on Linux on x86-64.

With `crash_log = "/mygame/crash.txt"` in `nds.toml`, the same goes to the end of that file on the card, with the time and the build: `2026-12-25 21:58:20  crash: index out of bounds in game.step (expr 41)  (mygame 1a2b3c4 program 5d6e7f80)`. The build is the commit of the game, with a `+` when it had changes, and the start of the program's own hash, which changes with blood-nds too. The file keeps the last crashes, up to 4 KB. The folder must exist. What stops the console itself, such as a bad address in a game's own C, is not there.

### Run on a DSi from your computer

With [Unlaunch](https://problemkaputt.de/unlaunch.htm) on the DSi, your computer can run ROMs on it over Wi-Fi:

```sh
blood-nds lab install 192.168.0.7:5000   # once, with an FTP server open on the DSi
# open /lab/lab.nds on the DSi and leave it open
blood-nds lab run
```

`lab run` builds the game, sends it, restarts the DSi into it and waits for `main` to return. Then it prints what `nds.Log.line` wrote, saves each `nds.Log.shot` as a PNG in `build/lab/`, and exits with 1 if the game crashed or returned anything but 0. A game that shows no frame for 60 seconds is stopped. One that the processor stops, as with a bad address in your own C, goes back to the lab at once, and the log ends without saying why.

`blood-nds lab find [HOST]` checks that the Lab answers and prints its address. It leaves the files on the card alone. Without a host, `lab find`, `lab run`, `lab play`, `lab send` and `lab update` try the last address and then look on your local network. With one, as in `lab run 192.168.0.7`, they call only that address and fail if no Lab answers there.

`lab build` makes the ROM that `lab run` sends, in `build/`, and calls nobody. The lab pings the router to notice when Wi-Fi goes away and joins again, and keeps the times in `/lab/lab.log`. They are those of the console's clock, as are the dates of files: a DSi whose battery ran out says it is the year 2000 until you set the date in its settings. After you update blood-nds, `blood-nds lab update` replaces the open lab app over Wi-Fi.

### Play on a DSi from your computer: `lab play`

`blood-nds lab play [HOST] SCRIPT` is `lab run` with nobody at the console: the game gets the keys and the stylus from the same script as `emu run`, and each `shot`, as each `nds.Log.shot`, brings a picture of both screens to `build/lab/shot-N.png`. It exits with 1 when the script did not get to its end, a `wait` ran out, or `limit` did, which is 300 seconds unless the script says. After the limit the DSi goes back to the lab even if the game hangs while it draws, but not if it hangs with interrupts off.

Frames count from when `main` starts, a little later than in `emu run`: begin with a `wait` for a script that runs in both. `offline` is only for the emulator. Whoever holds the console wins over the script, and the log says so. A picture stops the game for 0.37 to 0.48 seconds on a DSi, which the script does not count and `limit` does: take none where time matters, as with a live stream. It needs 128 KB of free memory. It has all that `nds` and `ui` draw; for what your own C shows in other ways on the engine without a capture, `lab play` says what the picture lacks.

On the card it keeps to `/lab/play/` and `/lab/play-run.nds`, which it empties at the end. If a name it needs is taken, it stops before it sends anything.

Only this command puts any of this in a ROM. `lab build --play` makes it without sending it. It has the words `blood-nds play build` in it, so that a tool that measures can refuse it: it is slower.

To put any other file on the card, name its place there in full:

```sh
blood-nds lab send pack.bin /mygame/pack.bin             # --mkdir makes the folder
blood-nds lab send pack.bin /mygame/pack.bin --replace   # writes over the one that is there
```

- It shows how far and how fast it is, and reads back what it wrote to check it.
- The file takes its name on the card only when all of it is there. Until then it is beside it, as `pack.bin.lab-part`. After a break the tool goes on from there by itself, and so does the same command later.
- With `--replace` it sends only what changed, also when a change moved the rest of the file. If the rest stayed at its place, the lab writes the changes into the file on the card, which has another name (`.lab-new`) for that time; if the power goes then, the lab finishes the work when it next opens. If the rest moved, the lab makes a new file from the old one, so the card needs room for both.
- When the card has no room, the tool says so, and the old file keeps its name and bytes. If the power goes while the new file takes the old one's place, the lab finishes that too when it next opens.
- The lab keeps some names for itself: `/lab/patch.bin`, `/lab/swap.txt` and those that end in `.lab-part`, `.lab-new` or `.lab-old`. It refuses to put a file there.
- The computer remembers what it sent, and trusts that while the file's size and time on the card are the same. `--check` reads the whole file instead.

A lab from an older blood-nds takes files only in `/lab`, whole and without the check. `blood-nds lab update` brings the new one.

The lab has no password. Anyone on your network can read ROMs and results in `/lab`, write any file on the card, and run ROMs, while it is open.

## Limits

- Each screen holds 128 KB of the sprites that show at one time and 1,023 distinct background tiles. Pictures that do not show make room by themselves, and so do 3D textures (128 KB in one picture) and sounds that are over. `nds.Memory` loads one ahead of time and keeps it.
- Sounds and music over 256 KB in total stay in the ROM and are read when they first play, which can take longer than a frame. Use `nds.Memory.keep_clip` before the action starts.
- The top screen's canvas (`nds.Canvas.open_on`) takes the place of all its layers. Each canvas takes 96 KB of memory. A canvas scrolled down takes a second layer: on the bottom screen that is layer 1.
- The bottom screen's canvas, or a surface over both screens, cannot be used together with 3D, and 3D takes the place of the bottom screen's text.
- On the bottom screen, 3D cannot be used together with a layer that is turned or has many colors.
- 3D textures share 128 KB. A pixel takes 2 bits with up to 3 colors, 4 with 15, 8 with 255 and 16 with more.
- No local multiplayer between consoles, and no slot-2 accessories such as the Rumble Pak.
- A DS joins only open and WEP networks. A DSi also joins WPA2.
- The stack has 27 KB, or 64 KB with `ui = true`; `stack_kb = 128` in `nds.toml` gives one of that size, all in main memory. The first 11 KB are fast memory and the rest is main memory, so a game that keeps its frame within 11 KB is faster. [Data of your own in fast memory](#your-own-c) leaves fewer of them. A function with 256 bytes of locals or more that does not fit stops the game with `stack overflow` before it writes anything. What smaller ones write past the end is found up to 8 frames later, or at the end of the program; until then the program goes on with memory it wrote over, so endless recursion of a small function hangs or crashes in another way instead. A game's own C is not asked: keep the locals of each of its functions under 256 bytes, or it can pass the end without a word. `nds.Machine.stack_used` tells how deep it has been. HTTPS has 32 KB of its own, and the log says `https stack used` when it goes deeper than before.
- What fills a stack is large locals, such as arrays and structs with many fields, more than recursion: LLVM puts a function that is called once inside its caller, which then holds the locals of all of them at the same time. Mark what sets the game up, and each big part of a frame, with `@inline(never)`. Data in `Vec` and `str` lives in the heap (`heap_kb`).
- When `main` returns 0, the console goes back to the loader that opened the program, or restarts if there is none. Any other number stays on the screen.
- The DS has no floating point unit. Use integers, like the 1/256 pixels in `examples/breakout/game/rules.blood`.
- In hot loops, a `u32` counter is faster than `u64`.
- Provide the console layers above for `std.sys.Fs` and networking. Host processes and thread pools are unavailable.

## How it works

The `blood-nds` executable is a Blood package in `apps/cli/`. The workspace at the repository root contains the CLI and the host tools. The SDK, examples and games build independently. See [Repository layout](AGENTS.md).

To run the checkout, enter `nix develop .#dev`, then:

```sh
blood pkg fetch
blood test --offline
blood build blood_nds.main --release --offline -o build/blood-nds
(cd examples/breakout && ../../build/blood-nds check)
```

Run `blood pkg fetch` once and again when `package.lock` changes. Keep the executable in `build/` so it can find the SDK and template, or set `BLOOD_NDS_HOME` to the checkout. The Nix package installs the command as `blood-nds` and sets that path for you.

Blood has no 32-bit ARM target. It does have wasm32, whose LLVM IR already has 32-bit pointers. `tools/llvm/rewrite.blood` rewrites the wasm parts of that IR for ARM; no WebAssembly is involved.

The CLI includes `tools/llvm/split.cpp`. On Linux `flake.nix` compiles it into a library, because Blood runs every test linked with C++ again; after changing it, enter `nix develop .#dev` again. The `nds_llvm.Splitter` service calls it through the C ABI to link the program, drop unused code and divide large programs into parts. Each worker uses its own LLVM 21 context. The CLI runs `opt`, `llc` and `llvm-mc` in parallel across parts, recompiling only the ones that changed. The C in `sdk/runtime/` boots the console and implements the services over libnds, Maxmod and DSWifi; what a game does not use is left out of its ROM.

[Patches and SDK changes](nix/patches/README.md) lists the changes we carry to these libraries, which builds use them and how to test them when updating the SDK.

All your games share `$XDG_CACHE_HOME/blood-nds` (by default `~/.cache/blood-nds`). Compiled C is removed after 30 days without use. Compiled ARM parts (in `arm/`) and test results are removed after 7 days without use. Deleting the folder is safe.

Blood 0.0.28 keeps each workspace in `$BLOOD_CACHE_DIR/v1/ws/<key>/f47/`. The cache defaults to `$XDG_CACHE_HOME/blood` or `~/.cache/blood`. Locked packages live in `v1/pkgs/`. Removing a worktree leaves its stores behind. With Blood stopped, check the `physical_path` in each `v1/ws/<key>/origin` and delete only the key directories for that worktree, including its ROM test workspaces under `build/`. For a temporary checkout you can set `BLOOD_CACHE_DIR` to a fresh absolute directory and delete that directory afterwards. Old project-local `.blood/` stores can be removed once you stop using the old compiler.

The rewrite edits text the compiler prints, so blood-nds accepts one Blood version. To move to a new one, change it in `tools/build/toolchain.blood`, `flake.nix` and every `workspace.blood`, update the root `package.lock` and `hostDeps.outputHash` in the flake, refresh `examples/timer/package.lock` with `blood pkg lock` after `blood-nds sync`, check the rewrites and function names against `build/ir/`, then run `tests/run`.

## Tests

`nix develop .#dev --command tests/run` runs every part, several at a time. `tests/run quick` runs the ones for each change, `tests/run PART...` only those you name and `tests/run list` lists them. The whole builds and tests the CLI, then tests the `nds` package, the examples and a new game, on this computer and in ROMs. `tests/selftest` does the same text, 64-bit, float and heap work on both and compares the results. `tests/script` tests the scripts of `emu run` and `lab play`, and `tests/play` is a program for them to play. `tests/lab` tests the computer's side of the lab against a made-up one, in a network namespace where no console can be reached. `tests/tcp` runs the console's TCP over made-up networks that lose, delay or hold packets; `tests/tcp all` compares its clock with lwIP's own. `tests/lab-emu` runs the lab app on an emulated DSi and sends it files, also with the card full and as power cuts leave it; `tests/lab-emu 50` does it with one of 50 MB. `tests/suite` then uses every service, checks that `nds.Fake` and `nds.Console.Emulated` keep the same rules, and `tests/suite/against-dsi` compares its pictures and times with those a real DSi left in `tests/suite/dsi`. For what an emulator lacks, such as WPA2, cameras and the microphone, run it on a DSi: `cd tests/suite && ../../build/blood-nds lab run HOST`. It plays sounds and listens for them, so leave the volume up.

## License

[MIT](LICENSE). ROMs also contain parts of [BlocksDS](https://blocksds.skylyrac.net/docs/guides/licenses/), under their own licenses (`sdk/runtime/arm7/arm7.c` and `nix/dswifi.patch` change parts of it), and with `https = true` parts of [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (Apache 2.0).
