# Socket readiness with `nds.Poll`

After joining Wi-Fi with `nds.Wifi`, provide
`{ nds.Console, nds.Sockets, nds.Poll }`. The last two supply `std.sys.Net`
and `std.sys.Poll` independently of the radio controls. They run on the
game thread. Only descriptors opened or accepted through `nds.Sockets`
can be watched.

## A bounded TCP read

This example borrows a connected stream and leaves it non-blocking. It
waits up to 120 frames for the first chunk, reading at most 256 bytes per
frame. A successful empty result means EOF. The caller owns the stream
and closes it with `std.sys.Net.close` before leaving Wi-Fi.

```blood
priv fn first_chunk(fd: std.os.Fd) -> std.bytes.Bytes
    needs { nds.Frame, std.sys.Net, std.sys.Poll } fails { std.sys.IoError } {
    std.sys.Net.set_nonblocking(fd, true)?
    let queue = std.sys.Poll.open()?
    defer { let _ = try std.sys.Poll.close(mut queue) }
    let token = std.sys.Token { raw: 1u64 }
    std.sys.Poll.register_fd(mut queue, fd.borrow(), token, std.sys.Interest.of(.Readable))?
    let events: Vec<std.sys.PollEvent> = Vec.with_capacity(1u64)
    let data = std.bytes.Bytes.with_capacity(256u64)
    for _ in 0u64..120u64 {
        let _ = nds.Frame.next()
        if std.sys.Poll.wait(mut queue, mut events, .Some(0u64))? == 0u64 { continue }
        // A read reports EOF or the actual socket error as well as data.
        try {
            let _ = std.sys.Net.recv_upto(fd, mut data, 256u64)?
        } catch {
            std.sys.IoError { kind: .WouldBlock, .. } => continue,
            e => fail e,
        }
        return data
    }
    fail std.sys.io(.TimedOut, "")
}
```

For a non-blocking dial, register `.Writable` on the `.InProgress` socket
and call `connect_finish` when it fires, including on error. For output,
track partial `send_from` results and use `modify_fd` to remove `.Writable`
as soon as the buffer drains. For UDP, use `recv_from`: a zero-byte packet
is still readable. With multiple sockets, dispatch by `event.token` and
set a per-frame packet or byte budget. Reuse the event vector.

## Semantics and limits

- Read and write interests are level-triggered and can be combined with
  `.with(.Writable)`. The same ready socket can appear every frame.
  Adding `.Edge` to either interest fails with `ENOTSUP`; empty and
  edge-only interests are invalid. A listener uses `.Readable`.
- A queue has one owner. Registering a socket twice fails with `Exists`.
  `modify_fd` replaces both the interest and the full 64-bit token, or
  fails with `NotFound`. `std.sys.WAKE_CHANNEL_TOKEN` is reserved.
  `deregister_fd` is idempotent. Closing a socket cancels all its watches,
  even if its number is immediately reused. Events already returned stay
  in the caller's vector; retire old tokens when handling a batch.
- Closing the queue leaves sockets open. A second close succeeds; other
  operations on the closed queue fail with `Invalid`. Always close the
  queue: the console has eight queue slots. Each queue fits all sockets
  in DSWifi's pool (8 on DS, 28 in the kit's DSi build, shared with other
  services). On ARM9 a zero-time wait scans 32 native descriptor slots and
  calls `poll` at most once. Blood looks up each ready socket in the
  queue's registration list. The same wait can also deliver a waker.
- lwIP signals a stream FIN through readability. Read remaining bytes;
  `recv_upto` with a positive limit returning zero confirms EOF. Later
  read waits report `readable` and `hangup` until deregistration. A native
  hangup also signals readability. `POLLERR` sets `error`, `readable` and
  `writable`; perform the operation to get the socket error. A failed
  `poll` call raises `IoError`, except that an interrupt returns no events.
- `wait` clears the vector even on error. `.Some(0u64)` returns immediately;
  positive nanoseconds are rounded up to milliseconds per wait against a
  monotonic deadline. `.None` waits indefinitely, even on an empty queue.
  Both block the game thread. Native waits are split into at most 32 ms
  each for the watchdog and pending wakes. They do not draw or read input.
  Use zero in a frame loop. `nds.Console.Emulated` forwards calls to the
  console ROM, so even a zero-time call costs an emulator round trip.
- Blood 0.0.26 keeps `Poller` fields private. Like `std.sim.SimPoll`, the
  layer uses public `test_poller`, tag and `Poll.Test` operations for
  storage and coalesced wakes. Actual readiness comes from the socket
  stack. Keep a queue with its original provider. Console code is
  single-threaded; there is no host task-pool cancellation integration.

On Linux, run `tests/sockets` to exercise the Blood provider and the
ARM9 socket shim on loopback. For deterministic protocol tests with a
virtual clock, use `std.sim.NetEnv` and its stores instead.
