# Optional `tls.Tls` client on ARM9

[`nds_tls.MbedTls`](../sdk/nds_tls/engine.blood) implements the
[Blood 0.0.28 TLS service](https://github.com/anomalyco/blood/blob/c3b7430d145ebedb7248e0b92a86780d14c8c211/pkg/tls/service.blood)
using Mbed TLS 3.6.8. The package is experimental and unaudited. Games
opt in explicitly; [the fixture](../tests/tls-provider/workspace.blood) is a separate
workspace. `nds_tls.MbedTls` takes bytes in memory. Use `tls.Tls` for
records and let the caller or `tls.io` own transport and deadlines.
Use `std.sys.Net` for TCP.
The provider requires TLS 1.3; a peer that cannot negotiate it fails
the connection.

## Opt in

Use the [probe](../tests/tls-provider/game/probe.blood) as a minimal example.
Set `https = true`, add `".nds/nds_tls"` to the workspace members, and
run `blood-nds sync`. This copies the optional Blood package. The ARM9
link includes [the memory transport](../sdk/runtime/arm9/mbed.c) and
drops unused sections. No application C or FFI declarations are needed.
The fixture uses `stack_kb = 128` and `heap_kb = 2048`; these are build
settings. Hardware limits remain unmeasured. Pass a trustworthy UTC
timestamp. A console showing local time cannot supply UTC on its own.
See [time sources](system-clock.md) and [entropy and roots](security.md).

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

## Providing the client

Keep a connection and its operations in one `provide { nds_tls.MbedTls }`
scope. The provider creates a private issuer for that scope. Pass the linear
`tls.Conn` to `tls.Tls` operations directly.

Blood 0.0.28's [HTTP client](https://github.com/anomalyco/blood/blob/c3b7430d145ebedb7248e0b92a86780d14c8c211/pkg/http/client/live.blood#L811)
requests `tls.Tls` directly. Supply `nds_tls.MbedTls` at the root alongside
the other services required by `http.ClientFetch`: `std.sys.Net`,
`std.sys.Clock`, `std.sys.Poll`, `std.sys.Random`, `std.sys.TlsRoots` and
`http.HostLookup`. For HTTPS, `ClientFetch` loads the system trust store via
`TlsRoots` and uses `Clock.wall()` as UTC. The fixture exercises TLS
independently of HTTP.

This provider is **client only**. `open_server` wipes the supplied
`tls.ServerConfig` and fails with `tls.Error.Disabled`. `accept` fails with
the same error. `close_server` consumes a foreign server handle without
touching its owner's state or the active client.

## Trust and negotiated limits

- **Caller trust.** The fields of `TrustStore` are
  private. The [public API](https://github.com/anomalyco/blood/blob/c3b7430d145ebedb7248e0b92a86780d14c8c211/pkg/tls/trust.blood)
  includes `new`, `insert_der`, `insert_denied_der`, `from_pem`, `from_source`,
  `system`, `anchors()`, `has_denied()` and `is_denied()`. Each `TrustAnchor.der` is
  public. The client retains a shared reference and loads only those DER
  anchors. An empty store or an unparseable anchor fails the open.
- **Two checks, one instant.** Supply a trusted UTC `now` when opening the
  connection. Mbed TLS uses its whole Unix seconds for path selection and
  certificate validity. The SDK sets `MBEDTLS_PLATFORM_TIME_MACRO` at build
  time. Its implementation reads a thread-local value only while executing
  that client's `mbedtls_ssl_handshake_step`. Every return restores the
  previous context, including partial input and failures. There is no RTC
  write or process-wide clock change. Other threads keep the platform
  clock. A time outside `time_t` fails the open.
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

## Building HTTPS

With `https = true` in `nds.toml`, run `blood-nds build` as usual. Game
sources in `c/` can include `<mbedtls/ssl.h>` and `<psa/crypto.h>` directly.
The kit supplies `NDS_HTTPS`, the include path, the client configuration,
the archive and the trust store. A game using only the C headers can leave
`.nds/nds_tls` out of its Blood workspace. `sync` only stages Blood packages
and assets. Builds with HTTPS off skip the package entirely.

The installed Nix command includes the prebuilt package. A checkout in
`nix develop .#dev` finds the same package in the BlocksDS tree.

On Windows, start with a working checkout CLI, Git for Windows (including
Git Bash), Blood 0.0.28, LLVM 21 and BlocksDS. Use absolute paths for
`WONDERFUL_TOOLCHAIN` and `BLOCKSDS`, and put the toolchain's `bin` on
`PATH`. Keep the kit's `nix/` directory with the checkout. A checkout
without the prebuilt package uses Bash, curl, tar with bzip2, Perl and
GNU coreutils to fetch and verify the [pinned downloads](../nix/mbedtls.json)
on the first HTTPS build. Git Bash includes these tools.

The kit caches the downloads and ARM9 package under
`$XDG_CACHE_HOME/blood-nds/mbedtls` (normally `~/.cache/blood-nds/mbedtls`,
or `build/mbedtls` when the shared cache is unavailable). A warm build
works offline. To prepare an offline first build, place the two original
files, `mbedtls-3.6.8.tar.bz2` and `cacert-2026-11-05.pem`, in that directory.
The build checks both SHA-256 hashes before use. A compiler, specs, recipe
or profile change selects a new package.

## Reproduce

With Blood 0.0.28 and the locked `tls` package cached, the in-memory host
tests run independently of the ROM build:

```sh
tests/tls-provider/host/run /path/to/mbedtls-3.6.8
```

To populate the cache and check the ROM in the kit's development environment
with the checkout CLI built:

```sh
(cd tests/tls-provider && ../../build/blood-nds sync && blood pkg fetch)
tests/tls-provider/run
# Run both the host tests and the ROM build:
tests/tls-provider/run /path/to/mbedtls-3.6.8
```

Use the unpacked [release pinned by the SDK](../nix/mbedtls.json). The host
test needs a C compiler, `ar` and the OpenSSL CLI. It builds the release with
server support, OS entropy, the kit’s TLS 1.3 policy and its 4096-byte
output limit. It generates test certificates valid in January 2040, runs the
Blood client and the C server in memory in debug and release, and removes
the temporary identities. The [fixture](../tests/tls-provider/host/client_tests.blood)
checks success on January 3, rejection before and after the leaf window,
restoration of the host clock, and refusal of server operations while a client
remains connected. A prebuilt host archive with the same `nix/tls13.h`
configuration and buffer limits can be supplied via `MBEDTLS_HOST_ARCHIVE`.

The ROM build checks the Wasm32 slice ABI, linked client, verification,
clock and entropy symbols, packed roots and absence of socket TLS wrappers.
On execution, the probe checks refusal of an empty store, loads the ROM
bundle with `tls.TrustStore.system()` and starts a ClientHello. Its zero
timestamp is for this test only: the probe stops before receiving any bytes.
Hardware memory use, entropy quality and end-to-end DSi operation require
separate validation.
