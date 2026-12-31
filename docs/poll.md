# Socket readiness with `nds.Poll`

After joining Wi-Fi with `nds.Wifi`, provide
`{ nds.Console, nds.Sockets, nds.Poll }`. The last two supply `std.sys.Net`
and `std.sys.Poll` independently of the radio controls. They run on the
game thread. Only descriptors opened or accepted through `nds.Sockets`
can be watched.

## Who is connected?

`nds.Sockets` also supplies `nds.SocketInfo`. After `accept`, `connect` or
a successful `connect_finish`, call `let remote = nds.SocketInfo.peer(fd)?`.
It borrows the `std.os.Fd` and returns a `std.sys.SocketAddr` with the peer's
IPv4 or IPv6 address, port and (for IPv6) numeric scope. The caller keeps
the descriptor. Listeners, datagrams (even connected ones), foreign handles
and unconnected streams fail with `std.sys.IoError`. Continue to use
`std.sys.Net.local_port` for the local port.

## Give the next frame a turn

`nds.Poll` supplies `nds.FramePoll` alongside `std.sys.Poll`. Open and
register a queue once, then use `nds.FramePoll.wait` to handle several
batches between frames. It returns the usual event count. **On zero, draw
and call `nds.Frame.next()`**. The wait itself never presents or reads
input. For example, with one non-blocking stream registered for reading,
append up to 4096 bytes per frame and return `true` on EOF:

```blood
priv fn read_frame(fd: std.os.Fd, mut queue: std.sys.Poller,
    mut events: Vec<std.sys.PollEvent>, mut data: std.bytes.Bytes)
    -> bool needs { nds.FramePoll, std.sys.Net } fails { std.sys.IoError } {
    let left = 4096u64
    while left > 0u64 {
        if nds.FramePoll.wait(mut queue, mut events)? == 0u64 { break }
        let chunk = std.num.min<u64>(left, 512u64)
        try {
            let n = std.sys.Net.recv_upto(fd, mut data, chunk)?
            if n == 0u64 { return true }
            left -= n
        } catch {
            std.sys.IoError { kind: .WouldBlock, .. } => continue,
            e => fail e,
        }
    }
    false
}
```

The wait samples the VBlank counter and scanline. It asks `std.sys.Poll`
for at most the whole milliseconds left before line 150, leaving time to
draw before VBlank at line 192. A sub-millisecond budget only probes.
Lines 150 through 191 yield immediately. If processing a ready batch crossed
VBlank, the next wait yields even with unread data. These two early returns
clear the output without consuming pending events or a wake. Keep the
same `nds.Poll` provider around the loop: its frame history is shared
by the queues on that screen. Bound the work per batch too. Scheduling
delays and emulator round trips can overrun the budget.

For deterministic tests provide `std.sys.Poll.Test` and `nds.FakeFramePoll`.
Use `nds.FakeFramePollControl.scan(frame, line)` to set the VBlank count
and scanline, then post readiness with `std.sys.test_poll_ready`. To simulate peers
provide `nds.FakeSocketInfo(move peers)`, where `peers` maps raw descriptor
numbers to `std.sys.SocketAddr` values for connected streams only.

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
  Use zero for a once-per-frame probe or `nds.FramePoll.wait` between
  frames. `nds.Console.Emulated` forwards calls to the
  console ROM, so even a zero-time call costs an emulator round trip.
- Blood 0.0.26 keeps `Poller` fields private. Like `std.sim.SimPoll`, the
  layer uses public `test_poller`, tag and `Poll.Test` operations for
  storage and coalesced wakes. Actual readiness comes from the socket
  stack. Keep a queue with its original provider. Console code is
  single-threaded; there is no host task-pool cancellation integration.

On Linux, run `tests/sockets` to exercise the Blood provider and the
ARM9 socket shim on loopback. For deterministic protocol tests with a
virtual clock, use `std.sim.NetEnv` and its stores instead.

## TCP streams and background transfers

Use `std.sys.Net` through `nds.Sockets` for plain TCP. Resolve hostnames
with `std.sys.Dns` through `nds.Dns` for a synchronous lookup. To resolve
and connect in the background, `nds.Transfer.open_soon` accepts an IPv4
host name. The timeout starts after lookup. Check `nds.Transfer.progress`
each frame. On `.Done`, send or receive a file, or take back the stream
with `detach_socket`. To cancel, call `nds.Transfer.close(move c)`.

| Operation | With `nds.Sockets` |
| --- | --- |
| Connect | `std.sys.Net.connect` takes a `SocketAddr` and optional timeout. Use `connect_start` and `connect_finish` for a nonblocking dial by address. |
| Listen and accept | Keep each `std.sys.Net.listen` descriptor. Set the listener nonblocking, register it for reads with `std.sys.Poll` and call `std.sys.Net.accept_nonblocking` on the ready listener. |
| Send and receive | Set the stream nonblocking and use `send_from` and `recv_upto`. Retry `.WouldBlock` later. A zero read with a nonzero limit means EOF. |
| Peer address | `nds.SocketInfo.peer(fd)` returns the remote address and port. |
| Close | `std.sys.Net.close` or `close_quiet` consumes the descriptor. |

To send or receive a file in the background, give the console ownership of
a connected client or accepted TCP stream, on IPv4 or IPv6:

```blood
fn upload(move fd: std.os.Fd, path: str) -> Option<nds.TransferConnection>
    needs { std.sys.Net, nds.Transfer } {
    let result = nds.Transfer.attach_socket(move fd)
    let c = match move result {
        .Ok(connection) => connection,
        .Err(back) => { std.sys.Net.close_quiet(move back); return .None },
    }
    if !nds.Transfer.send_file(c, path, 0u32) {
        nds.Transfer.close(move c)
        return .None
    }
    .Some(move c)
}
```

Only attach streams from `nds.Sockets` on the same console. On failure
the returned descriptor retains its mode and watches. Success removes
every watch and puts the stream into blocking mode for the worker.
Leave the file alone until the job finishes. Read `nds.Transfer.problem()`
immediately after a failed start or a `.Broken` or `.Full` progress report.
`nds.Http` and `nds.Tls` share that diagnostic.

After completion, either close the connection or detach it. Success
returns a nonblocking `std.os.Fd`. Register it again if needed. Failure
returns the original connection; retry later or close it as below:

```blood
fn stream(move c: nds.TransferConnection) -> Option<std.os.Fd> needs { nds.Transfer } {
    let result = nds.Transfer.detach_socket(move c)
    match move result {
        .Ok(fd) => .Some(move fd),
        .Err(back) => { nds.Transfer.close(move back); .None },
    }
}
```

## Waiting across services

`nds.Transfer.wait()` wakes on a completed network job or activity on
TLS connections, idle transfer streams, TCP sockets and listeners. It
returns `false` to give the frame a turn. It does not consume data,
identify a socket, or wait for local card copies. Check `progress` for
the jobs in flight; use `std.sys.Poll` for individual sockets and tokens.
Use `nds.Transfer.copied()` for the local copy.

`nds.Tls.open` returns a separate `nds.TlsConnection`. Only `nds.Tls`
can use it for stream I/O; close it with `nds.Tls.close(move c)`.
TLS streams cannot be detached, polled as descriptors or used for file
transfers. `nds.Http` handles whole HTTP and HTTPS requests.

`nds.FakeDevice` simulates network jobs, TLS application bytes and
listener activity with `nds.FakeTransferControl` and `nds.FakeTlsControl`.
Its wait is an immediate check. The fake returns the original value on
both attach and detach; it never owns a real descriptor.
