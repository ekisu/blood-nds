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
`http`, `html`, `schedule`, `tls` and `tls.io` to Blood 0.0.26. Only this
workspace grants the capabilities required by those packages. The tests run
in memory; they need neither Wi-Fi nor a listening server.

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

## GET and POST

[ConsoleNetwork](../examples/http/game/official.blood) groups `nds.Sockets`,
[nds.Poll](poll.md), [nds.TimeSource](system-clock.md) and [nds.Dns](dns.md).
Blood 0.0.26 requires a complete `std.sys.Clock` even for cleartext HTTP.
The game scopes `nds.Clock.AssumeUtc` to `fetch_http` to supply that
interface. `ClientFetch` uses `now()` for deadlines, which delegates to
`nds.Monotonic.now()` from `nds.TimeSource`. This path never reads
`wall()`, so the console can stay on local time for HTTP. The frame-driven
GET uses `nds.Clock.micros()` directly.

The game also provides `nds.Console`, [`nds.Random` and `nds.TlsRoots`](security.md).
Blood requires entropy and trust roots statically even for HTTP.
The default cleartext build omits `https = true`, so the providers fail
closed if called. No request uses the computer's system providers.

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
- Blood's [http.DnsLookup](https://github.com/anomalyco/blood/blob/v0.0.26/pkg/http/h1/fetch.blood#L178)
  implements `http.HostLookup` over `std.sys.Dns`. It bypasses DNS for IP
  literals and maps resolver failures to `NoAddress` (`RequestError.Dns`).
  The original host and any non-default port stay in `Host`.
  `ClientFetch` in 0.0.26 [only dials IPv4](https://github.com/anomalyco/blood/blob/v0.0.26/pkg/http/h1/fetch.blood#L1070).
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

## HTTPS and mbedTLS

If the RTC shows local time, see the separate [SNTP demo](sntp.md).
It uses `nds.Clock.FromUtc` with a one-shot, unauthenticated time sample
and is suitable only for a controlled test network.

`fetch_http` rejects HTTPS using `http.parse_url` before it provides
`ClientFetch`. In 0.0.26 [its handshake](https://github.com/anomalyco/blood/blob/v0.0.26/pkg/http/h1/fetch.blood#L1023)
calls `tls.io.Handshake.from_client_manual` and `tls.Client.handshake`
directly. It has no `http.ClientTls` injection point. `http.ClientTls.Native`
uses `tls.UnauditedFromStore`; neither path selects mbedTLS.

[The HTTPS example](../examples/http/https/main.blood) uses
[http.Client.ReactorWithTls](https://github.com/anomalyco/blood/blob/v0.0.26/pkg/http/h1/egress_reactor.blood#L4041).
It rejects cleartext, disables pooling, allows one request at a time and
limits response heads to 2 KiB. The game thread blocks during the request.
`std.tasks.Tasks.Deterministic` drives the reactor in this scope.

1. Set `URL` to an HTTPS endpoint you control. The example uses a DNS name,
   rejects private addresses and never follows redirects. The server must
   support the [Mbed TLS provider's profile](tls-provider.md), including
   TLS 1.3. Allow private addresses only for a controlled local test.
2. Run `examples/http/build-https` from the repository root with the updated
   `blood-nds` on `PATH`. It copies the shared Blood sources and pinned lock
   into `examples/http/build/https/`, then builds the DSi ROM there under
   `build/https-demo.nds`. `https = true` includes PSA and the ROM trust
   bundle. The DSi example reserves a 4 MiB heap and a 192 KiB stack.
3. Compare the [date and time on screen](../examples/http/game/utc_prompt.blood)
   with a trusted UTC clock.
   Press **A** only if the RTC already shows the correct UTC date and time.
   Otherwise press **B** to cancel before joining Wi-Fi. The demo cannot
   detect a time zone, correct an offset or set the RTC.

After confirmation, `nds.Clock.AssumeUtc` supplies `std.sys.Clock` for
the request. The reactor reads `wall()` for certificate verification and
passes that timestamp as `now` to `ConsoleClientTls.open`. The adapter
forwards the same `now` to `tls.Tls.open_client` for Mbed TLS. Connection
and response deadlines still use the monotonic counter.

[ConsoleClientTls](../examples/http/game/console_tls.blood) adapts
`http.ClientTls` to `tls.Tls`. The game creates a fresh issuer and provides
the adapter with `nds_tls.WithIssuer` and `nds_tls.MbedTlsCore` for the
whole request. The adapter preserves handle generations and translates
the DNS identity, ALPN and certificate errors. `http.ClientTlsRoots` is
opaque outside `http`; the adapter declares `uses_platform_roots()` and
loads `tls.TrustStore.system()` through `nds.TlsRoots`. Missing or empty
trust fails the request. No plaintext retry is attempted.

`nds.Http` remains available for whole native requests. Both HTTPS paths
require TLS 1.3. The Blood HTTPS example accepts DNS names only.

[Host tests](../examples/http/game/official_tests.blood) check GET and POST
bytes over simulated TCP, mixed DNS answers, redirects, limits and cleanup.
A test clock rejects calendar reads during the HTTP timeout test.
[HTTPS tests](../examples/http/game/https_tests.blood) exercise the UTC
prompt with `nds.Fake`, including A and B pressed together. They check the
identity, port, ALPN and exact verification time passed to the TLS provider,
and that DNS can exhaust the connect budget even if the calendar moves
backwards. [Adapter tests](../examples/http/game/console_tls_tests.blood)
cover ownership and error mapping.

### ARM9 checks

With Blood 0.0.26, the DS-compatible build completed a GET against a local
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
