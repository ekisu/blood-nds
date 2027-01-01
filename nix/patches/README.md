# Patches and SDK changes

Use this list when updating a dependency. Keep the reason for a change, the
builds it affects and a way to check whether we still need it.

## Which code goes into a ROM?

[blocksds-image.nix](../blocksds-image.nix) unpacks the pinned BlocksDS
2.1.0 image and relocates the Wonderful tools for the Nix store.
[libnds.nix](../libnds.nix) uses those tools to build libnds and FatFs.
[blocksds.nix](../blocksds.nix) exposes the resulting headers, libraries
and licenses in the SDK. Maxmod still comes from the image.

```text
BlocksDS image ──► Wonderful, bin2c, grit ──► libnds + FatFs
       │                                          │
       └──────────────► assembled SDK ◄────────────┘
                              │
                     ┌────────┴──────────┐
              ARM9 applications    DSi ARM7 + Wi-Fi
```

[The linker](../../tools/build/link.blood) selects the Wi-Fi pair:

| Build | ARM9 Wi-Fi library | ARM7 program |
| --- | --- | --- |
| Ordinary DS | SDK `libdswifi9.a` | SDK `arm7_dswifi_maxmod.elf` |
| `dsi = true` and the lab | Rebuilt `libdswifi9.a` | Rebuilt `arm7.elf` |

Both DSi outputs come from [dswifi.nix](../dswifi.nix). The processors share
queue layouts and sizes. Update the two outputs together. Rebuilding a
library alone cannot change the code already linked into an SDK ARM7 image.

## DSi Wi-Fi

Keep `nix/dswifi.patch` at its current path: out-of-tree builds also use it.
[dswifi.patch](../dswifi.patch) applies to [DSWifi 2.1.0](https://github.com/blocksds/dswifi/tree/6fa25cba647588d51a2511c3772609d1b8546ae0)
and its bundled lwIP. Review each group separately when updating:

| Where | What changes and why | Checks |
| --- | --- | --- |
| ARM7 `wfc.c` | Load a saved sixth connection even when its slot index is zero. Ignore empty entries. | `tests/saved` |
| ARM9 `access_point.c` | Look longer for a stronger access point, retry a quick refusal and back off after repeated drops. Avoid getting stuck on a single bad access point. | `tests/loose`, `tests/join` |
| ARM7 `wmi.twl.c`, `wpa.twl.c`, [wpa_keys.h](../../sdk/runtime/arm7/wpa_keys.h) | Check WPA2 message lengths, replay counters and message integrity codes before accepting keys. Avoid reinstalling the same key. | `tests/mic`, `tests/keys`, then association and rekey on a DSi |
| ARM7 `card.twl.c`, `sdio.twl.c`, `update.twl.c` | Bound every wait while the card starts. Start it again when it refuses, at growing intervals, or when it says nothing for 10 s. Stop when the ARM9 turns Wi-Fi off. See [below](#a-card-that-does-not-start). | `tests/card`, then repeated cold and warm starts on a DSi |
| ARM7 card and queues, `wifi_shared.h`, ARM9 `lwip/` | Buffer bursts, move packets with fewer copies and speed up checksums. The extra memory is budgeted for DSi builds. | Check simultaneous send and receive on a DSi; watch drops, memory use and throughput. |
| lwIP `tcp.c`, `lwipopts.h`, `sys.c` | Adjust socket and queue limits, the TCP timer and retransmission delays so a short radio outage need not stall a game for seconds. | `tests/tcp all` compares the two clocks under simulated loss and delay. |

The ARM9 runtime uses DSWifi's existing `Wifi_GetIPInfo` to read both IPv4
address and subnet mask for `nds.Wifi.ipv4()`. No driver patch is needed.
`tests/join` checks byte order, leaving a link, an IPv6-only link and
the `INADDR_NONE` result when lwIP is disabled.

[arm7.c](../../sdk/runtime/arm7/arm7.c) supplies the DSi core. The linker reserves 8 KiB
for user interrupt handlers ([#15](https://github.com/ekisu/blood-nds/pull/15)).
A streaming prototype used 2,064 bytes during WPA2 association; the SDK
default is 2,048. `dswifi.nix` checks the distance between `__sp_irq_user`
and `__sp_svc` in the linked ELF. [tests/arm7-stacks](../../tests/arm7-stacks)
also prints the main System stack top, static thread stacks and direct calls
to SHA-1 BIOS routines. To inspect an unstripped ELF in the development shell:

```sh
nix build .#dswifi
bash tests/arm7-stacks result/arm7.elf
```

### Which stack can the BIOS use? [#14](https://github.com/ekisu/blood-nds/issues/14)

On ARM7 the [dispatcher](https://github.com/blocksds/libnds/blob/0a32e336bf76f08b1e8dfd55d7fda7365d031dff/source/common/interruptDispatcher.s#L196-L216)
runs the card handler in Undefined mode. Its 8 KiB stack is separate from
the System stack of the interrupted thread. During WPA2, `data_handle_auth`
in `wmi.twl.c` checks the message through `wpa.twl.c`. Mbed TLS routes SHA-1
through `mbedtls/library/sha1_alt.twl.c` to `swiSHA1Init`, `swiSHA1Update`
and `swiSHA1Final`. The report can also show `swiSHA1Calc` from
`nandCrypt_Init`, which is unrelated to WPA2. Branches through linker
veneers identify callers but cannot measure stack use inside the BIOS.

| System context | Bounds in the pinned sources |
| --- | --- |
| Main | `getHeapLimit()` to `__sp_usr` at initialization, in libnds `source/common/cothread/threads.c`. Do not use the end of BSS as the lower bound. |
| Sleep | `sleep_stack`, 192 bytes in the same file. |
| FIFO | `fifo_thread_stack`, 1,024 bytes in libnds `source/common/fifosystem.c`. |
| Wi-Fi update | `Wifi_Update_Thread` requests 4,096 bytes in DSWifi `source/arm7/setup.c`; its allocation has no fixed ELF address. |

For a DSi comparison, record the active thread, its actual stack bounds and
minimum remaining space separately from handler stack use during association
and group rekey. Compare like workloads, with and without #15, stopping at
the first guard violation. Never paint live frames. An emulator's replacement
BIOS cannot establish a hardware margin. Keep the normal BIOS calls until
measurements justify a change.

### Comparing DSi access point selection

[The private Blood policy](../../sdk/nds/wifi.blood) takes a scan, per-BSSID
history and elapsed seconds. [tests/loose](../../tests/loose) runs the patched
driver on simulated inputs, then [generates assertions](../../tests/wifi-choice.h)
for the same inputs in a temporary package with the workspace's Blood version.
The comparison covers scan freshness, profile preference, signal strength,
retry delays and failure counts. Cancellation and expiry belong to the
caller and are tested [in Blood](../../sdk/nds/wifi_tests.blood).

Games and the Lab still call `Wifi_AutoConnect`. The driver's `wifi_judge`
checks for an IPv4 address when scoring a voluntary disconnect. The game
runtime also accepts IPv6-only links in `nds.Wifi.online`. Keep that distinction
visible when comparing results. Radio association is independent of
`nds.Sockets`, [nds.Dns](../../docs/dns.md) and [nds.Poll](../../docs/poll.md),
which provide `std.sys.Net`, `std.sys.Dns` and `std.sys.Poll` respectively.

Before switching either caller, preserve SSID matching, saved IP settings,
fresh scan detection, cancellation and progress while the game is busy.
Use [monotonic time](../../docs/system-clock.md) for retry delays. Repeat
join, loss and recovery on a DSi, including an IPv6-only network.

### A card that does not start

Upstream waits for the card in loops without an end and starts it only once.
A card that stopped answering froze the ARM7, and with it input and sound.
One that refused, or started and then said nothing, left the Wi-Fi off with
no way for the program to try again.

`Wifi_TWL_Update` starts the card with interrupts off, so each wait has a
limit:

- `wifi_sdio_waits` allows three commands without an answer in one start.
  After them every command fails at once. Outside a start the count is off,
  but a single command still has its own limit.
- The loops for voltage, function enable, mailbox words and firmware count
  their tries. The limits are counts, not times: measure them on hardware
  before lowering them.
- A start that failed is repeated after 0.5 s, then 1, 2, 4, 8 and every
  16 s, because each one can hold the ARM7 for some seconds. A card that
  started but is not ready is asked directly after 2 s and started again
  after 10 s.
- A start clears the lookahead of the previous one, which would describe a
  packet that no longer exists.

One interrupt reads at most 64 packets. The next frame reads what is left, in
any mode, since the card may not interrupt again for it. A card that goes silent
after it was ready is not started again.

[tests/card](../../tests/card) runs this code with a made-up card. Real
timings and the reason a card goes silent need a DSi.

## Other changes in the build

- [melondsds.patch](../melondsds.patch) lets melonDS DS start DSi homebrew
  with built-in BIOS images, generated firmware and no NAND dump. It leaves
  titles requiring NAND installation on the original path. It also makes the
  ARM9 open BIOS call the debug exception vector, as the console's does and
  libnds expects. Check `tests/lab-emu` and `tests/faults` with built-in
  system files when updating the libretro core. The JIT ignores memory
  protection; `NDS_EMU_JIT=0` selects the interpreter, which checks it.
- [wifi.h](../../sdk/runtime/arm9/wifi.h) wraps `wifi_lwip_init` and
  `sys_mark_tcpip_thread` so the TCP/IP thread waits for network setup.
  Revisit when upstream changes initialization order or locking.
- [fs_reader.h](../../sdk/runtime/arm9/fs_reader.h) wraps `fatInitLookupCache` outside the lab
  program. If NitroFS builds an incomplete lookup table for a fragmented ROM,
  reopen without the table. Check reads near the end of a fragmented ROM.
  The [`nds.Fs`](../../docs/fs.md) provider also relies on the
  card fallback when a file exceeds the 4 KiB lookup table. Its ARM9 mutex
  covers seek and read together. The volume lock alone covers individual
  calls. Keep the lookup table off handles that may extend the file.
  Recheck `tests/reader` and the fragmented card test in `tests/suite` after
  changing libnds or FatFs.
- [mbedtls.nix](../mbedtls.nix) builds the optional ARM9 TLS 1.3 client with
  [console settings](../mbedtls_nds.h) and [packed trust roots](../roots.pl).
  The [checkout builder](../mbedtls.sh) shares the [release pin](../mbedtls.json)
  and [ARM9 recipe](../build-mbedtls.sh) with Nix. When updating nixpkgs'
  `cacert`, pin a matching curl CA extract and compare the `certdata.txt`
  SHA-256 in its PEM header with the NSS input of `cacert`.
  The [TLS 1.3 profile](../tls13.h) also excludes TLS 1.2 key derivations.
  The build checks the ARM9 archive for the client handshake and verifies
  that X.509 calls `nds_mbed_time`. This hook supplies the caller’s UTC
  timestamp during memory-client handshake steps and delegates to `time()`
  elsewhere. Legacy protocol symbols fail the build. Rebuild the library
  and its headers together. DSWifi uses a separate ARM7 build for WPA2.
  [The standard providers](../../docs/security.md) share the ARM9 PSA
  generator and the ROM's DER records. Keep `MBEDTLS_ENTROPY_HARDWARE_ALT`
  and `MBEDTLS_NO_PLATFORM_ENTROPY` in sync with `mbedtls_hardware_poll`;
  check `tests/random` before Wi-Fi initialization, `tests/roots.c`, the
  emulated store and verified HTTPS on a DSi when updating the library.
  [mbed.c](../../sdk/runtime/arm9/mbed.c) exchanges TLS records in memory.
  Blood owns the sockets and HTTP framing. The game supplies its trust
  store to `tls.Tls`. `tests/run` checks the symbols in both
  [HTTP examples](../../docs/http.md). Run the [provider tests](../../docs/tls-provider.md)
  when changing the TLS version, signature schemes or buffer limits.

## libnds

The pins follow [BlocksDS 2.1.0](https://github.com/blocksds/sdk/tree/v2.1.0/libs)
to [libnds](https://github.com/blocksds/libnds/tree/0a32e336bf76f08b1e8dfd55d7fda7365d031dff)
and its [FatFs submodule](https://github.com/blocksds/wf-fatfs/tree/2b5c26e2a1eb4cdbbcb57070d49a6ebf7b60c7f9).
The upstream Makefiles generate assets, rename private FatFs symbols and
produce ARM7 and ARM9 archives in both release and debug configurations.
`checkPhase` compares their exported symbols and headers with the SDK image.

### [File sharing and replacement](libnds-fatfs.patch) · ARM9

`FF_FS_LOCK=32` makes FatFs arbitrate opens and mutations using the volume
and directory entry, including aliases. It affects all consumers of the
mount. This limit is separate from the eight `nds.Fs` slots. Close releases
the sharing record even if flushing failed. `f_sync` propagates a prior
FatFs abort and records a flush error in `FIL.err`. Only a successful flush
clears `FA_MODIFIED`. Test `fat_fsync` and `fat_close` after failures in
both the data and metadata paths, including errors reported after a write.

The POSIX adapter maps exclusive create without requiring truncation and
distinguishes full media, sharing conflicts and invalid parents. The unaligned
DLDI write path borrows a sector from the cache; it must not free the
cache's storage on failure.

`nds_fat_replace` is the one additional ARM9 export. The ordinary `f_rename`
keeps its no-overwrite behavior. The private function compares logical
drives before stripping prefixes and holds the volume lock while publishing
a closed regular file. For an existing target, it checks that the cluster
chains are disjoint, keeps both target names and updates the short entry.
The chain check is linear in both files' cluster counts. It syncs publication
before deleting the source entry, then frees the displaced chain. Failures
writing the second FAT or FSInfo are reported.

If publication becomes uncertain, the volume rejects access until remount,
including automatic temporary-file deletion by `std.sys.AtomicFile`.
The flag lives in RAM. A reset or remount clears it without repairing
cross-links or leaked clusters. Check the volume before using it again.
See [the provider limits](../../docs/fs.md) for the public guarantees.

Run `bash tests/fatfs PATH_TO_PATCHED_LIBNDS` on the host. This uses
the actual FatFs sources on a RAM disk, with simulated sector and sync
errors, plus extracted libnds adapters. Recheck `tests/writer`, the
emulated suite and a physical card when updating either pin.

### [Unaligned SD reads](libnds-sd.patch) · ARM9

In `source/arm9/storage/sdmmc.c`, a read into a buffer that shares a cache
line with unrelated data can return stale bytes. Touching the neighboring
bytes while ARM7 fills the buffer can bring the old line back into the ARM9
cache. FatFs also has internal buffers, so aligning application buffers alone
does not cover every read.

Use an aligned 4 KiB buffer for unaligned SD reads and hold the storage
mutex through each copy. Keep aligned reads and writes direct.
[tests/sd-read](../../tests/sd-read) checks 32 alignments, chunk boundaries,
a failed transfer and writes. Repeat the cache test on a DSi before retiring
the patch. See [#16](https://github.com/ekisu/blood-nds/pull/16).

### [TMIO interrupts](libnds-tmio.patch) · ARM7

In `source/arm7/tmio.twl.c`, a transfer can finish between reading the
status register and clearing it. Discarding that event can leave the caller
waiting forever. The SD/eMMC and Wi-Fi SDIO handlers acknowledge only bits
they saw and check for late events. Rechecking the condition before Halt
prevents sleeping through a completed transfer. The Halt call also declares
registers that the emulator's replacement BIOS can overwrite.

[tests/tmio](../../tests/tmio) injects late events and a stuck bit. Check
Halt and wake-up separately in the emulator and on a DSi. See
[#17](https://github.com/ekisu/blood-nds/pull/17).

### Updating the SDK

1. Update the image digest and both host hashes in `blocksds-image.nix`.
   Follow the submodule revisions again, update both source hashes in
   `libnds.nix` and check the DSWifi pin in `dswifi.nix`.
2. Compare an unpatched build with the new image first. Apply fixes in
   `patchPhase` using full source paths. Test the patched files directly.
3. Check the ARM9 and DSi ARM7 link maps. Ordinary DS builds continue to use
   the prelinked ARM7 from the image. Verify a DS game, a DSi game and the lab.
4. Remove a patch when unmodified upstream passes its regression and the
   relevant hardware checks. Keep the regression test.

## Running the checks

```sh
nix build .#libnds             # rebuild and compare the four archives
nix build .#dswifi              # includes the ARM7 stack check
nix develop .#dev --command tests/run
nix develop .#dev --command tests/tcp all
```

Run from the repository root. Host tests model the failure; they cannot
establish hardware timing or cache behavior.
