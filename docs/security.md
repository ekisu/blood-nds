# Random bytes and trusted roots on the console

Add `https = true` in `nds.toml` and provide either layer where it is
needed. Neither operation starts Wi-Fi or asks a computer for data.

```blood
provide { nds.Random } {
    let bytes = std.sys.Random.bytes(32)?
    // Consume the bytes here. Avoid logging them or keeping extra copies.
    bytes.zeroize()
}
```

`nds.Random` supplies `std.sys.Random`. A nonempty request uses Mbed TLS
PSA (`psa_crypto_init`, then `psa_generate_random`) on the TLS stack. The
first request can block while the SDK samples the microphone. If the game is
recording, the SDK samples that recording; do not transmit it. Timing and the
seed on the card supplement microphone noise. The SDK consults DSWifi only
if initialized. The existing microphone checks reject several simple failure
modes; they do not establish an entropy bound or make this an audited RNG.

Each call returns exactly the requested count or fails. Zero bytes need no
hardware. A failed block wipes earlier output before raising `EIO`.
`EIO` also covers missing Mbed TLS, an unusable microphone and emulator
test builds (`NDS_EMU`), where replayable state is unsuitable for keys.
Use a test layer for deterministic values. Keep requests small; the result
lives on the game's heap.

```blood
provide { nds.TlsRoots } {
    let roots = std.sys.TlsRoots.system_roots()?
    // Pass roots to a consumer of std.sys.RootSource.
}
```

`nds.TlsRoots` reads the same `roots.bin` that Mbed TLS uses to find
issuers. The build packs the trusted CA list with `nix/roots.pl`. Each
record has a size, subject offset and length, DER, and padding. The final
zero size needs no subject fields. The linker supplies the end of the blob
independently of the size fields. Malformed records fail with `Invalid`;
a missing or empty store fails with `NotFound`. Nothing falls back to host
trust, user files or an unverified connection.

The result is `RootSource.Der` sorted by DER bytes. The shipped list is
already a CA bundle, with no separate OS deny list. Loading it materializes
every certificate on the heap. The native client continues to look up just
the candidates for the current issuer. Loading roots does not verify a peer,
supply UTC or select the TLS engine used by an HTTP library.

Rebuild the CLI, synced SDK and emulator together when changing these
bindings. `tests/roots.c` exercises the packed layout, `tests/random` checks
the microphone policy without initializing Wi-Fi, and `tests/suite` checks
the providers across the emulated console boundary.
