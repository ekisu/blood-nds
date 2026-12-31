# HTTPS with a one-shot SNTP clock

This DSi example asks **one time server on a network you control** for
UTC, then makes a single HTTPS GET. Press **A** to join Wi-Fi or **B** to
exit before any network access. The request uses the same
[HTTP reactor](../examples/http/game/official.blood) and
[Mbed TLS provider](tls-provider.md) as the HTTPS demo.
There is no automatic retry, RTC write, offset setting or plaintext fallback.

**SNTP is unauthenticated.** A matching source and random nonce reject
unrelated datagrams. Anyone able to observe or change the exchange can
supply a false date and affect certificate validity checks. Use only a
controlled test network and test data. Do not point the example at a public
time pool or send secrets.

## Configure a melonDS proof

Edit the constants in [sntp/main.blood](../examples/http/sntp/main.blood)
before building. These defaults target the kit's melonDS networking:

| Setting | Default | Host setup |
| --- | --- | --- |
| `SNTP_HOST` | `10.64.0.1` | Synchronized SNTPv4 responder on `127.0.0.1`, **UDP 123** |
| `HTTPS_URL` | `https://game.test:8443/` | TLS 1.3 HTTP/1.1 server on `127.0.0.1`, **TCP 8443** |
| `ALLOW_PRIVATE_HTTPS` | `true` | Permit the controlled private HTTPS destination |

1. The kit maps the computer's loopback interface to `10.64.0.1` in the
   guest. Keep the host services on loopback. Other network backends may
   use a different gateway. The time server takes a bare RFC 1918 IPv4
   literal, without a port or DNS lookup. The demo excludes last octets
   `0` and `255`; choose an individual host address.
2. Configure the time service to answer a 48-byte version 4 client request
   with a plain 48-byte server reply from port 123. Copy request bytes
   40–47 **verbatim** into response bytes 24–31. Supply real UTC receive
   and transmit timestamps, a synchronized leap indicator and stratum 1–15.
   No extension, authentication or trailing bytes are accepted.
3. Have the guest's DNS resolver return `10.64.0.1` for `game.test`. Keep
   the DNS name in the HTTPS URL. Use a certificate with that DNS SAN and
   a chain to a CA in the ROM's test trust bundle, or use your own DNS name
   and a trusted chain. Serve a small response such as `hello` plus LF.
   For a test CA, use a separate, writable copy of the kit's TLS package.
   Append the **public CA certificate** to the usual PEM bundle and run
   `perl nix/roots.pl bundle-with-test-ca.pem /path/to/test-tls/roots.bin`.
   Set `BLOOD_NDS_TLS` to that copy for the build. Keep the private key on
   the host and discard this test bundle after the proof. See the
   [TLS profile](tls-provider.md) and [root source](security.md).
4. Use a DSi-mode game ROM and a real-time emulator mode with microphone
   input, such as the kit's `emu live`. The emulator test shim (`NDS_EMU`)
   refuses random bytes. Keep the network isolated. After A, look for
   `SNTP UTC ns: ...` followed by `HTTPS 200: 6 bytes` for the response above.
   With the time server silent, expect `SNTP: SntpError.Timeout` and no HTTPS request.

### Local emulator check (before migration to Blood 0.0.28)

With melonDS in DSi mode, the calendar showed 2026. A local time
responder supplied January 3, 2040, and the leaf was valid from January 2
to January 4 of that year. The client negotiated TLS 1.3 and `http/1.1`,
then received `HTTPS 200: 6 bytes`. A different DNS name yielded
`HostnameMismatch`; January 5 yielded `Expired`. Neither case sent HTTP.
A silent time server stopped the client before TLS.

The instrumented ROM used test DNS, an additional test CA, simulated
microphone noise and a result file. The host blocked UDP 123, so the
test copy changed the port in `sntp_exchange` and the prompt to 12300
and used the same port on the responder. The example uses UDP 123.
These observations do not measure performance on physical hardware.

## Build and test

Use Blood 0.0.28, a `blood-nds` CLI with `nds_tls` sync and link support,
and the kit's DSi Wi-Fi and TLS 1.3 libraries. From the checkout root, with
the five dependencies in `examples/http/package.lock` already cached:

```sh
(cd examples/http && blood-nds sync && blood test --offline --frozen -k SNTP)
examples/http/build-sntp
```

The [build script](../examples/http/build-sntp) stages the shared sources,
SNTP client, separate entry point and lock in `examples/http/build/sntp/`.
The ROM is `examples/http/build/sntp/build/sntp-demo.nds`. As in
`build-https`, set `BLOOD_NDS_TOOL` to an absolute CLI path if needed.
The [tests](../examples/http/game/sntp_tests.blood) run under `std.sim`
without a host listener, a physical console or an emulator. They exercise the
wire format, time limits, era change, descriptor cleanup and the UTC value
passed to the HTTPS backend, including propagation of certificate rejection.

## Time policy

- [`sample_sntp`](../examples/http/game/sntp.blood) gets eight bytes from
  `nds.Random` and rejects an all-zero nonce. It binds an ephemeral UDP
  socket through `nds.Sockets`, sets nonblocking mode, registers for reads
  and sends one request. A two-second `nds.Monotonic` budget starts at the
  send. At most eight poll/receive attempts share that budget, including
  unrelated packets and spurious wakes. Wi-Fi association and entropy
  collection happen before this deadline. The socket and poller close on
  every exit, before HTTPS starts.
- Check the source IP and port, originate field, version, mode, leap
  indicator, stratum and timestamps. An all-zero timestamp is unspecified.
  Seconds zero **with a nonzero fraction** is valid at the 2036 rollover.
  Unfold the NTP seconds into the Unix interval starting in 1970 and accept
  only **2026-01-01 00:00:00 ≤ UTC < 2100-01-01 00:00:00**. This explicit
  window is shorter than one era. Fractions are rounded down to nanoseconds.
- Subtract the server's processing time from the measured round trip.
  Reject reversed times, processing longer than the trip, and estimates
  outside the window. Add half the remaining delay to the server transmit
  time and pair that UTC estimate with the counter at receipt. This assumes
  symmetric travel time; a single packet cannot measure clock drift.
- `nds.Clock.FromUtc(sample)` advances UTC from the same monotonic counter.
  The reactor reads `std.sys.Clock.wall()` and passes the result to
  `tls.Tls.open_client`. Mbed TLS uses that same instant to build and
  verify the chain, and Blood rechecks the selected path. No step needs
  the console calendar. A failed time sample stops the request before
  HTTPS. See [clock adapters](system-clock.md).
