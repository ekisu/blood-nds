# Files on the card and in the ROM

Use the smallest service your game needs. `nds.Device` includes both file services and `nds.Transfer`.
`nds.Console` and `nds.Console.Emulated` provide both over the same card.

| Service | Operations |
| --- | --- |
| `nds.Fs` | `size`, `read`, `read_part`, `open`, `read_at`, `close`, `write`, `append`, `remove`, `make_folder`, `list`, `about`, `rename` |
| `nds.Storage` | `read_pixels`, `count`, `start_list`, `list_on`, `stop_list`, `short_name`, `set_changed`, `room` |

Background copies use `nds.Transfer.copy`, `nds.Transfer.copied` and `nds.Transfer.stop_copy`.
A game save of up to 4096 bytes has its own service, `nds.Save`.

`nds.Fs.list` returns the whole directory. To spread work over frames, call
`nds.Storage.start_list` once, then `list_on` with a positive page size.
A short page finishes the listing. `None` means the handle is no longer
open. Call `stop_list` if you stop early. For just the number of entries
use `nds.Storage.count`. `nds.Fs.about` reads metadata for one path;
`nds.Storage.set_changed` writes a FAT timestamp.

The [level titles example](../examples/files/game/main.blood) reads one page
with `needs { nds.Storage }` and opens each small file with `needs { nds.Fs }`.
Run `blood-nds test` and `blood-nds emu run 5` in `examples/files`.

For in-memory tests, `provide { nds.FakeFs }` supplies both services and
`nds.FakeStorageControl.set_room` limits the simulated card. `nds.FakeDevice`
includes that same layer. Keep an `nds.Opened` in the scope of its provider:
`nds.Storage.read_pixels` borrows a slot from `nds.Fs.open` and returns a
count of whole little-endian 16-bit values. Its offset is in bytes. Always
close the slot with `nds.Fs.close(move file)`.

## Reading exact ranges into Blood's byte buffers

For example, read a four-byte record from a pack into a reusable buffer:

```blood
fn record(file: nds.Opened, index: u32, mut buffer: std.bytes.Bytes) -> Option<u32> needs { nds.Fs } {
    buffer.clear()
    if !file.read_exact_into(index.to_u64() * 4, 4, mut buffer) { return .None }
    let reader = std.bytes.Reader.new(buffer.view_of())
    reader.u32_le()
}

fn first() -> Option<u32> needs { nds.Fs } {
    let .Some(file) = nds.Fs.open("nitro:/records.bin") else { return .None }
    defer nds.Fs.close(move file)
    let buffer = std.bytes.Bytes.with_capacity(4)
    record(file, 0u32, mut buffer)
}
```

`Opened.read_exact_into` appends to the existing bytes. Reserve room up
front: it rejects `len > into.cap() - into.len()` and never grows the
buffer. Choose a capacity within your heap budget and check format limits
separately (capacity may be rounded up). It checks the offset and length
as `u64` before narrowing: start at most `0x7fffffff`, exclusive end at
most `0x80000000`. A zero-length read at a valid offset succeeds without
I/O. A short read, including an error, returns `false` and restores the
original length and contents. No extra file slot, path lookup or second
file-sized buffer is needed. The file must stay unchanged until closed.

The helper fills initialized slices of the buffer in calls of at most
256 KiB, the reply limit of `nds.Console.Emulated` (`CallBox.out`). This
is synchronous; choose smaller records for a frame budget. Use
`nds.Fs.read_at` for partial results, `nds.Storage.read_pixels` for whole
little-endian 16-bit pixels, and `std.sys.Fs.read_exact_at` on the host
when you need a `Vec<u8>` and a typed error.

## How the DS services differ from `std.sys.Fs` in Blood 0.0.28

| Operation | `nds.Fs` and `nds.Storage` on SD/FAT and NitroFS | `std.sys.Fs` and consequences for a bridge |
|---|---|---|
| Names and mounts | `/` on the default card (`sd:/` on DSi or `fat:/` for DLDI), `nitro:/` for read-only `assets/files`. The C path buffer takes up to 511 **bytes** plus NUL. Embedded NUL ends the C name. FAT aliases and case rules can make several spellings name one object. | Host path resolution, symlinks and `OsPath` raw names have different rules. A host fixture needs explicit roots and path checks, including NUL rejection. A host path join alone cannot model the mounts. |
| Directories | 23 live paged lists, oldest evicted; `list_on` returns `None` for a lost handle, a short page at end. Stop abandoned lists. `count` and FAT `short_name` are separate. FAT and ROM names pass through a 256-byte C name field and lossy UTF-8 decoding. Read errors can end a list. | `list` materializes all UTF-8 names, kinds and hidden flags; `list_lossless` also reports invalid names as bytes. Slicing a whole listing loses the memory and frame benefit. Re-encoding replacement characters cannot recover original names. |
| Metadata | `Entry` has a `u32` size, folder flag and optional FAT time (two-second resolution); no ROM date. ROM listing checks file sizes separately. | `stat` describes a path itself; `stat_fd` describes an open object, with identity, `u64` length and timestamps. A fresh path lookup cannot establish descriptor identity. |
| Ownership and reopening | Eight linear, read-only `Opened` slots. The caller must leave the file alone. ARM9 may reopen **during open** to discard an incomplete FAT lookup table (4 KiB budget per open card file). NitroFS has a separate fallback for its ROM table. Subsequent reads borrow that slot. | `std.os.Fd` is linear and provider-specific. `std.sys.Fs` is shareable, with read/write, append, create, exclusive and no-follow modes and cursor operations. Closing can fail; a slot number belongs only to its own table. Reopening by name per read can splice versions; an open `MemFs` descriptor survives path replacement. |
| Reads and errors | `read_at` seeks to a signed 32-bit start, fills a slice and returns a count. Short/zero can mean EOF, seek failure or I/O error. Each `read_part` opens the path anew; `read` sizes by path first. A whole file or a large `read_part` request can exhaust the game heap. | `read_at` takes `u64` ranges, appends to `Bytes`, preserves the cursor and rolls back on `IoError`. `read_exact_at` distinguishes `UnexpectedEof` from I/O errors. `read_regular_bounded` opens once, checks `stat_fd` and probes for growth. The SDK cannot infer these guarantees from a byte count, `None` or `false`. |
| Changes | Card writes and appends can leave partial data. Rename refuses an existing target and guards against moving a directory into itself via FAT aliases. ROM is read-only. `nds.Save` is a separate 4096-byte save. | `write_atomic` needs exclusive creation and replacement by rename; durable writes also need file and directory sync. `std.sys.Fs.rename` can replace. Checking for existence first races; deleting first risks losing the original. No SDK equivalent of descriptor locks, truncate or positional writes. |
| Copy and space | One background copy, no overwrite, progress and cancellation with the written prefix retained. Free space may still be counting. | `copy_file` publishes atomically, replacing by default. It has no such progress, cancellation or card-space protocol. |

A `std.sys.Fs` provider over `nds.Fs` would need new lower-level operations
for descriptor identity, precise errors, cursor and metadata handling
even for reads. Start by distinguishing EOF from I/O failure in the
runtime and returning size and identity for the same open handle. Test
those through both the ARM9 and emulated call paths before attempting
`read_regular_bounded`. In the reverse direction `std.sys.Fs` could supply bytes for a
host fixture, but would still need console-specific directory, naming,
timing and copy behavior. `nds.FakeFs` already models the SDK's slots
and paging in memory; it snapshots lists and uses literal string keys.
Use the console runtime to test FAT aliases, actual media limits and ROM
permissions.

### Why even a read-only forwarding layer fails

`std.sys.Fs` is `shareable`: workers may call it concurrently. `nds.Fs`
is local. To reproduce the compiler check independently of the rest of
`std.sys.Fs`, put this in a scratch game's namespace and run `blood check --offline`
after `blood-nds sync`:

```blood
pub shareable service Length {
    fn size(path: str) -> Option<u64>;
}

pub layer SizeFromCard: Length needs { nds.Fs } {
    fn size(path: str) -> Option<u64> { nds.Fs.size(path) }
}
```

Blood 0.0.28 rejects the layer with `layer_service_mismatch`. Removing
`shareable` from `Length` makes the example compile. Adding it to
`nds.Fs` would expose shared state: ARM9's `path_of`
reuses a static buffer, and `nds_file_at` seeks and then reads the same
descriptor. A concurrent provider would need to serialize these operations
and protect slot lifetimes.

## How to check the boundary

With the pinned toolchain, run from the checkout:

```sh
blood map std --all --names --limit 50000 | grep -Ei '(^|\.)(Fs|Fses|MemFs|SimFs|FsSys|Disk)$'
blood show --sig --docs std.sys.Fs std.os.Fd std.sys.OpenHow std.sys.Stat
blood show std.sys.Fs.read_regular_bounded_fd std.sys.Fs.read_exact_at
blood pkg search
(cd sdk/nds && blood test --offline)
(cd tests/suite && blood-nds test -k 'a file in more parts' -k 'everything but the noise')
```

The SDK tests compare exact reads and replacement under `FakeFs` and
`std.sys.MemFs`. The suite exercises fragmented card reads across the
emulated reply limit and reads a record at the end of a ROM file.
See [the ARM9 implementation](../sdk/runtime/arm9/device.c),
[the Blood binding](../sdk/nds/hardware.blood) and
[the tests](../sdk/nds/opened_tests.blood).

The std map and first-party catalog have no separate `Fses` service or
package. `SystemFs`, `MemFs`, `SimFs` (over `std.sim.Disk`) and `std.sys.Fs.Empty`
are providers of `std.sys.Fs`; `FsSys` is host FFI. `std.fs_ops.walk_dir`,
`std.io.FdLineReader` and the fallback of `std.sys.Net.sendfile` consume
`std.sys.Fs`. The `walk` and `watch` packages require host services and FFI;
`kv` needs locks, `stat_fd` and sync. None supplies a card driver.
Before claiming writable `std.sys.Fs` support, exercise `std.test`'s
`verify_write_atomic_contract`, `verify_write_at_contract`,
`verify_range_lock_contract` and `verify_copy_contract` against that
provider, including full-card and interrupted writes on the target.
