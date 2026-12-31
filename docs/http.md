# HTTP/1.1 with Blood's `http.Client`

[The example](../examples/http) joins Wi-Fi and issues a cleartext `GET /`
with `X-Game: blood-nds`. The default build uses `http.Client.execute` with
`http.ClientFetch`. Use a server you control and send no secrets. Set
`USE_CLIENT` to `false` for the frame-driven [Exchange](#frame-driven-get).

## Build and try it

From the repository root, enter `nix develop` on Linux, then run:

```sh
cd examples/http
blood-nds sync
blood pkg fetch
blood-nds check
blood-nds test
blood-nds build
```

`sync` creates the local SDK packages. The example's `package.lock` pins
`http`, `html`, `schedule`, `tls` and `tls.io` to Blood 0.0.28. Both example
workspaces grant their transitive dependencies access to the required
capabilities. The tests run in memory without Wi-Fi or an external server.

For the kit's emulator, serve a single six-byte file from a fresh directory
in a second terminal:

```sh
dir=$(mktemp -d)
printf 'hello\n' > "$dir/index.html"
python3 -m http.server 8080 --bind 127.0.0.1 --directory "$dir"
```

Run `NDS_EMU_PACE=1 blood-nds emu run 60` in `examples/http`. The emulator
routes `10.64.0.1` to your computer. Look for `HTTP 200: 6 bytes` on the
top screen and in `build/emu/out.log`. Stop the server with Ctrl+C.

For a console, set `SERVER` in [main.blood](../examples/http/game/main.blood)
to your test server's `name:port` or `IPv4:port`, then rebuild. Wi-Fi gets
20 seconds to join. The default ROM targets DS and DSi. Its 1792 KiB
heap leaves space for the official client in the DS memory map. For DSi-only mode,
set `dsi = true` in `nds.toml` with the kit's DSWifi build available.

## Migrating a game

Remove the SDK's HTTP service and its fake from your layers. Declare the
[dependencies](../examples/http/game/package.blood) and
[grants](../examples/http/workspace.blood), then use Blood's request
builders. Rebuild the CLI and run `blood-nds sync` before testing: the
three HTTP emulator calls are gone, so later call numbers have changed.
Rebuild the ARM9 Mbed TLS archive and headers together for HTTPS.

## GET and POST

[ConsoleNetwork](../examples/http/game/official.blood) groups `nds.Sockets`,
[nds.Poll](poll.md), [nds.TimeSource](system-clock.md) and [nds.Dns](dns.md).
Blood 0.0.28 requires a complete `std.sys.Clock` even for cleartext HTTP.
The game scopes `nds.Clock.AssumeUtc` to `fetch_http` to supply that
interface. `ClientFetch` uses `now()` for deadlines, which delegates to
`nds.Monotonic.now()` from `nds.TimeSource`. This path never reads
`wall()`, so the console can stay on local time for HTTP. The frame-driven
GET uses `nds.Clock.micros()` directly.

The game provides `nds.Console`, [`nds.Random` and `nds.TlsRoots`](security.md).
Both clients require entropy and trust services in their signatures.
`fetch_http` checks the URL scheme before DNS or TCP and provides
[`tls.Disabled`](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/tls/service.blood#L257)
to `ClientFetch`. The HTTP workspace omits `nds_tls` and the default ROM
leaves `https` off. It needs no Mbed TLS library or trust bundle.

After Wi-Fi connects, use Blood's request builders inside the game's
`provide` scope. Handle `http.InvalidHeader` and `http.ClientError` in
the surrounding `try` block:

```blood
provide { nds.Clock.AssumeUtc } {
    let get_req = http.ClientRequest.get("http://game.test:8080/scores?n=1").with_header("X-Game", "ds")?
    let scores = fetch_http(move get_req, true)?
    let post_req = http.ClientRequest.post("http://game.test:8080/score").with_text_body("42").with_header("X-Game", "ds")?
    let saved = fetch_http(move post_req, true)?
}
```

- `fetch_http` and `fetch_https` take `allow_private_ips` as their last
  argument. Use `true` only for a known LAN or emulator destination.
  With `false`, even one non-global address in a DNS answer blocks the
  request before connecting.
- Blood's [http.DnsLookup](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/http/h1/fetch.blood#L178)
  implements `http.HostLookup` over `std.sys.Dns`. It bypasses DNS for IP
  literals and maps resolver failures to `NoAddress` (`RequestError.Dns`).
  The original host and any non-default port stay in `Host`.
  `ClientFetch` in 0.0.28 [only dials IPv4](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/http/h1/fetch.blood#L1084).
- The result is an `http.ClientResponse`. Check `status`, read headers with
  `headers.get("name")`, and access the body with `body.view_of()`. A 3xx
  is returned to the caller. `ClientFetch` may retry a GET once if the peer
  drops the connection before sending any response bytes.
- `bounded` caps the buffered response body at 4 KiB, connect at 3 s, headers
  and idle reads at 5 s each and the whole request at 10 s. Stricter caller
  limits survive; a disabled timeout takes the demo's cap. Execution blocks
  the game thread. DNS is synchronous and can overrun the deadline before
  the next clock check. `ClientFetch` uses Blood's 1 MiB head limit and also
  permits chunk overhead. A small body limit alone cannot guarantee that a
  large response fits the DS heap. Use the frame-driven path for tighter
  wire limits.

## HTTPS and Mbed TLS

If the RTC shows local time, see the separate [SNTP demo](sntp.md).
It uses `nds.Clock.FromUtc` with a one-shot, unauthenticated time sample
and is suitable only for a controlled test network.

Both `http.ClientFetch` and `http.Client.Reactor` use the caller's `tls.Tls`
in Blood 0.0.28. [The HTTPS example](../examples/http/https/main.blood)
uses [`http.Client.Reactor`](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/http/h1/egress_reactor.blood#L3927)
because its [configuration](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/http/h1/outbound_reactor.blood#L28)
sets a 512-byte read size and caps each response head at 2 KiB including
the final blank line. Blood [counts its last two bytes separately](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/http/h1/fetch.blood#L262),
so the example sets `max_head_bytes` to 2046.
[`ClientFetchConfig`](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/http/client/live.blood#L24)
only controls cleartext and private addresses. `ClientFetch` buffers the
reply and allows a 1 MiB head even with a 4 KiB body limit.

`fetch_https` rejects cleartext, disables pooling, allows one request in
flight and caps both streaming and buffered bodies at 4 KiB. These limits
exclude TLS records, certificates and the trust store. The game thread
blocks while `std.tasks.Tasks.Deterministic` drives the reactor.

1. Set `URL` to an HTTPS endpoint you control. The example uses a DNS name,
   rejects private addresses and never follows redirects. The server must
   support the [Mbed TLS provider's profile](tls-provider.md), including
   TLS 1.3. Allow private addresses only for a controlled local test.
2. Run `examples/http/build-https` from the repository root with the updated
   `blood-nds` and Blood 0.0.28 on `PATH`. It copies the shared sources
   and lock into `examples/http/build/https/`, then builds the DSi ROM under
   `build/https-demo.nds`. `https = true` includes PSA and the ROM trust
   bundle. The DSi example reserves a 4 MiB heap and a 192 KiB stack.
3. Compare the [date and time on screen](../examples/http/game/utc_prompt.blood)
   with a trusted UTC clock.
   Press **A** only if the RTC already shows the correct UTC date and time.
   Otherwise press **B** to cancel before joining Wi-Fi. The demo cannot
   detect a time zone, correct an offset or set the RTC.

After confirmation the game provides `nds.Clock.AssumeUtc` and
`nds_tls.MbedTls` directly. The reactor loads `tls.TrustStore.system()`
through `nds.TlsRoots`, obtains a seed from `nds.Random` and passes the
DNS name, trust store, `http/1.1` ALPN and `std.sys.Clock.wall()` as the
verification time `now` to [`tls.Tls.open_client`](https://github.com/anomalyco/blood/blob/v0.0.28/pkg/http/h1/client_tls.blood#L258).
Missing roots, an empty trust store or a failed certificate check stop
the request. There is no cleartext retry. Deadlines use the monotonic
counter.

The helper `fetch_https(move req: http.ClientRequest, allow_private_ips: bool)`
in `http_demo` returns `http.ClientResponse` and fails with
`http.ClientError`. A caller with another trusted source of UTC can supply
its own `std.sys.Clock` in place of `AssumeUtc`; the helper never selects
a clock or TLS provider.

The example accepts DNS names only and requires TLS 1.3. HTTP framing,
request headers and errors belong to Blood. The ARM9 runtime supplies
sockets, entropy, roots and the TLS record engine.

[Host tests](../examples/http/game/official_tests.blood) check GET and POST
bytes over simulated TCP, mixed DNS answers, redirects, limits and cleanup.
A test clock rejects calendar reads during the HTTP timeout test.
[HTTPS tests](../examples/http/game/https_tests.blood) exercise the UTC
prompt with `nds.Fake`, including A and B pressed together. A rejecting
`tls.Tls` checks the DNS identity, ALPN, roots and exact `now`. The peer
on port 8080 receives no bytes on certificate failure. The tests also cover
malformed trust data, mixed DNS results and a lookup that exhausts the
connect budget while the calendar moves backwards. A simulated cleartext
peer exercises the same reactor parser at 2048 and 2049 head bytes.

### Earlier ARM9 checks (Blood 0.0.26)

These results predate the change to the 0.0.28 clients and TLS provider.

The DS-compatible build completed a GET against a local
server in headless melonDS (`HTTP 200: 6 bytes`). A second build posted
`42` to `/score` and received `HTTP 201: 6 bytes`. Both used the console
socket and poll adapters and the default stack.

The HTTPS reactor hit the default 27 KiB stack guard during development.
With a larger stack, a DSi-mode test ROM completed an HTTPS GET against
a local TLS 1.3 server (`200`, six bytes, `http/1.1` ALPN). The same ROM
rejected a certificate for a different name (`HostnameMismatch`) before
sending HTTP bytes. Stack high-water marks were 54,304 and 47,776 bytes,
respectively. The test mapped `game.test` to the emulator gateway, allowed
that private address, added a temporary CA to 140 public roots, simulated
microphone noise and used an earlier clock configuration. These emulator
measurements predate the UTC confirmation screen. Check stack and heap on
hardware with your own chains before choosing budgets.

## Frame-driven GET

Set `USE_CLIENT = false` and supply a numeric IPv4 address and port.

- Wi-Fi association gets 20 seconds. TCP connect gets three seconds. Once
  connected, sends and reads share a ten-second budget on `nds.Clock.micros`.
  Each frame attempts one non-blocking operation. Partial sends resume at the
  accepted byte count; `WouldBlock` waits for another frame.
- `http.parse_url` and `http.request_text` derive `Host` and the request
  target from the same endpoint used for TCP. No DNS, redirects, upgrades,
  compression handling, connection reuse or HTTPS.
- [Exchange](../examples/http/game/client.blood) reads up to 512 bytes per
  frame. `http.scan_head` resumes across fragments. `http.parse_reply_head_span`
  checks the status and framing; this demo requires a final response first
  and rejects folded headers. Empty and `Content-Length` bodies can finish
  immediately. For chunked and close-delimited replies it waits for EOF as
  requested by `Connection: close`. A peer that keeps such a connection open
  times out. `http.parse_reply_bounded` checks completeness, decodes chunks
  and returns an `http.Reply` with headers, body and trailers.
- The head may occupy 2 KiB including its terminator, the decoded body 4 KiB.
  The wire limit is 8 KiB including chunk metadata. One extra byte distinguishes
  EOF at the limit from an oversized response. The returned reply and parser
  temporaries also use heap space.
