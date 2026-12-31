# Optional `tls.Tls` client on ARM9

[`nds_tls.MbedTls`](../sdk/nds_tls/engine.blood) implements the
[Blood 0.0.26 client service](https://github.com/anomalyco/blood/blob/5e39bf1df33b6f948a10ad29dc8060682bf0233d/pkg/tls/service.blood)
using Mbed TLS 3.6.8. The package is experimental and unaudited. Games
opt in explicitly; [the fixture](../tests/tls-provider/) is a separate
workspace. `nds_tls.MbedTls` takes bytes in memory. Use `tls.Tls` for
records and let the caller or `tls.io` own transport and deadlines.
Use `std.sys.Net` for TCP.
The native runtime also handles whole HTTPS requests. Both paths support
only TLS 1.3; a peer that cannot negotiate it fails the connection.

## Opt in

Use the [probe](../tests/tls-provider/game/probe.blood) as a minimal example.
Set `https = true`, add `".nds/nds_tls"` to the workspace members, and
run `blood-nds sync`. This copies the optional Blood package. The ARM9
link includes [the memory transport](../sdk/runtime/arm9/mbed.c) and
drops unused sections. No application C or FFI declarations are needed.
The fixture uses `stack_kb = 128` and `heap_kb = 2048`; these are build
settings, not measured hardware limits. Pass a trustworthy UTC timestamp. A console showing local time cannot
supply UTC on its own. See [time sources](system-clock.md) and
[entropy and roots](security.md).

Grant the game `.Fs` and `.Random` and add these dependencies:

```blood
Dep { name: "tls", source: .Blood, caps: [.Fs] }
Dep { name: "nds_tls", caps: [.Fs, .Random], allow_ffi: true }
```

Run `blood pkg fetch` with the pinned toolchain. At the root, supply
`provide { nds_tls.MbedTls }` alongside the game's other layers. `.Fs` comes
from the official package's `TrustStore.system()` API. The engine reads no
files or sockets to obtain trust. The C code runs as trusted native code.
There is no `nds.Shim` call or host-emulator RPC for this optional package.

1. Build a `tls.TrustStore`, share it with `std.sync.Shared.new`, and pass it
   to `tls.Tls.open_client` with the DNS name, ALPN offers, signature schemes
   and current `std.time.Timestamp`. Release the caller's reference normally.
2. Call `tls.Tls.step` with mutable ciphertext buffers. Send all the bytes
   appended to `tx`, including the final flight on `.Established`. Keep
   unconsumed `rx` for the next call. On `.NeedMore`, supply more input.
3. Use `tls.Tls.seal_pair` or `tls.Tls.seal` to send, and `open_record` to
   receive one record per call. Send pending reply or alert bytes. A transport
   EOF without `.PeerClosed` is truncation, never a clean shutdown.
4. Consume every `tls.Conn` once with `close_notify` (send the queued alert)
   or `close` (immediate), including after failure. Scope exit also releases
   any abandoned connection. A failed connection cannot be reused.

## Issuer for an `http.ClientTls` adapter

For a trusted adapter that translates linear handles, create **one fresh
issuer per provider scope**. Use these two layers together in place of the
automatic `nds_tls.MbedTls`:

```blood
let issuer = tls.Conn.Issuer.next()
provide { nds_tls.WithIssuer(issuer), nds_tls.MbedTlsCore } {
    // Keep the adapter and all of its TLS calls inside this scope.
}
```

Pass that same capability privately to the adapter. Its `open` can use
`conn.into_parts(issuer)` to transfer `(slot, gen)` into a separately
issuer-checked HTTP handle. After validating the HTTP handle, temporarily
reconstruct `tls.Conn.mint(issuer, slot, gen)` for a borrowed call and
consume that temporary handle with `tls.Conn.abandon`. For the final close
pass the reconstructed handle directly to `tls.Tls.close` or `close_notify`.
The [interop test](../tests/tls-provider/host/client_tests.blood) exercises
this round trip and rejection of a different issuer and a stale generation.

The issuer can mint handles. Never expose it to requests or use it across
providers. The connection state belongs to the **live layer**, so creating
a new `provide` for each operation would drop the previous connection.
Keep `tls.Tls` as a dependency of the adapter. The issuer grants no access
to the private `http.ClientTlsRoots.store` field in Blood 0.0.26. Passing
trust into `open_client` still requires the caller's `Shared<tls.TrustStore>`.

## Trust and negotiated limits

- **Caller trust is accessible in 0.0.26.** The fields of `TrustStore` are
  private. The [public API](https://github.com/anomalyco/blood/blob/5e39bf1df33b6f948a10ad29dc8060682bf0233d/pkg/tls/trust.blood)
  includes `new`, `insert_der`, `from_pem`, `from_source`, `system`,
  `anchors()`, `has_denied()` and `is_denied()`. Each `TrustAnchor.der` is
  public. The client retains a shared reference and loads only those DER
  anchors. An empty store or an unparseable anchor fails the open.
- **Two checks, one instant.** Supply a trusted UTC `now` when opening the
  connection. Mbed TLS uses its whole Unix seconds for path selection and
  certificate validity. The SDK sets `MBEDTLS_PLATFORM_TIME_MACRO` at build
  time. Its implementation reads a thread-local value only while executing
  that client's `mbedtls_ssl_handshake_step`. Every return restores the
  previous context, including partial input and failures. There is no RTC
  write or process-wide clock change. Other threads and native HTTPS keep
  the platform clock. A time outside `time_t` fails the open.
- Mbed TLS requires verification and the DNS hostname. The verification
  callback copies the selected path without clearing flags. Before allowing
  the client's `Finished`, Blood checks each certificate including the anchor
  against `is_denied`, checks the anchor against the caller's DER and calls
  `tls.verify_server_chain` with the same `now`. SAN matching is required
  even for a matching common name. No ambient CA fallback, insecure mode
  or plaintext retry.
- **TLS 1.3 only**, ephemeral P-256 key exchange, no PSK or resumption.
  ECDSA P-256/SHA-256 and RSA-PSS with an RSAE key and SHA-256 are the two
  supported handshake schemes. An empty list offers both. Unsupported or
  duplicate entries fail. Each allowed leaf key type has exactly one possible
  scheme, so `PeerInfo` can report it without accessing private Mbed TLS
  fields. The library reports the cipher suite and selected ALPN; Blood
  supplies the verified path length and leaf expiry.
- Canonical DNS names only. IP literals are rejected. ALPN is optional:
  up to eight nonempty, distinct, NUL-free names of at most 255 bytes each,
  at most 512 bytes including length prefixes. The verified path is limited
  to nine certificates including the root and 64 KiB of DER in total.
- The native engine uses PSA's own DRBG. `open_client`'s `seed` does not
  replace PSA entropy. The ARM9 archive uses the SDK microphone-dependent
  hook. The host test library uses OS entropy. Rebuild the archive and
  headers together when updating the time hook.
- **One active connection per process**, across all provider scopes. The
  provider checks the issuer, slot, generation and phase. A busy operation
  holds an exclusive lease; a simultaneous close defers release. Each native
  call borrows slices only for that call. Records are framed before reading;
  writes are chunked at 4096 bytes. Mbed TLS's stream API may absorb an
  empty application record as `.Handled`.
- Mbed TLS 3.6.8 has no public TLS 1.3 KeyUpdate operation. `update_keys`
  fails and retires the session. Unsupported post-handshake messages also
  fail; reconnect before the conservative per-key limit of 2^23 records.
  Some native failures map to `tls.Error.Protocol` with `.InternalError`.
  The 0.0.26 `tls.Tls` interface has no server operations.

## Reproduce

In the kit's development environment with the checkout CLI built:

```sh
(cd tests/tls-provider && ../../build/blood-nds sync && blood pkg fetch)
tests/tls-provider/run
# Also exercise the client against a local TLS 1.3 server:
tests/tls-provider/run /path/to/mbedtls-3.6.8
```

Use the unpacked [release pinned by the SDK](../nix/mbedtls.nix). The host
test needs a C compiler, `ar` and the OpenSSL CLI. It builds the release with
server support, OS entropy, the kit’s TLS 1.3 policy and its 4096-byte output limit. It generates
test certificates valid in January 2040, runs the Blood client and the C server entirely
in memory in debug and release, and removes the temporary identities. No
external endpoint, private CA, console or saved key is required. The fixture
checks success on January 3, rejection before and after the leaf window,
and restoration of the host clock. A prebuilt host archive with the same
`nix/tls13.h` configuration and
buffer limits can be supplied via `MBEDTLS_HOST_ARCHIVE`.

The ROM check verifies the Wasm32 slice ABI, the linked client, verification,
clock and entropy symbols, the packed roots and the absence of socket TLS wrappers.
The ROM checks refusal of an empty store, then explicitly loads the ROM
bundle with `tls.TrustStore.system()` and starts a ClientHello. Its zero
timestamp is a test-only input: the probe stops before receiving any bytes. Neither an ARM9
link nor a host handshake establishes hardware memory use, entropy quality or
end-to-end operation on a DSi.
