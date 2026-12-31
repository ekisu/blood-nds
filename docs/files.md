# Reading game files with Blood's byte buffers

Use `nds.Files` for the card and `nitro:/`, and `std.sys.Fs` for host tools.
They have different capabilities in Blood 0.0.26. For packed assets,
read **an exact range of bytes from one open file**.

For example, read a four-byte record from a pack into a reusable buffer:

```blood
fn record(file: nds.Opened, index: u32, mut buffer: std.bytes.Bytes) -> Option<u32> needs { nds.Files } {
    buffer.clear()
    if !file.read_exact_into(index.to_u64() * 4, 4, mut buffer) { return .None }
    let reader = std.bytes.Reader.new(buffer.view_of())
    reader.u32_le()
}

fn first() -> Option<u32> needs { nds.Files } {
    let .Some(file) = nds.Files.open("nitro:/records.bin") else { return .None }
    defer nds.Files.close(move file)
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
`Files.read_at` for partial results, `Files.read_pixels` for whole
little-endian 16-bit pixels, and `std.sys.Fs.read_exact_at` on the host
when you need a `Vec<u8>` and a typed error.

## Can one service implement the other?

| Operation | `nds.Files` on SD/FAT and NitroFS | `std.sys.Fs` and consequences for a bridge |
|---|---|---|
| Names and mounts | `/` on the default card (`sd:/` on DSi or `fat:/` for DLDI), `nitro:/` for read-only `assets/files`. The C path buffer takes up to 511 **bytes** plus NUL. Embedded NUL ends the C name. FAT aliases and case rules can make several spellings name one object. | Host path resolution, symlinks and `OsPath` raw names have different rules. A host fixture needs explicit roots and path checks, including NUL rejection. A host path join alone cannot model the mounts. |
| Directories | 23 live paged lists, oldest evicted; `list_on` returns `None` for a lost handle, a short page at end. Stop abandoned lists. `count` and FAT `short_name` are separate. FAT and ROM names pass through a 256-byte C name field and lossy UTF-8 decoding. Read errors can end a list. | `list` materializes all UTF-8 names, kinds and hidden flags; `list_lossless` also reports invalid names as bytes. Slicing a whole listing loses the memory and frame benefit. Re-encoding replacement characters cannot recover original names. |
| Metadata | `Entry` has a `u32` size, folder flag and optional FAT time (two-second resolution); no ROM date. ROM listing checks file sizes separately. | `stat` describes a path itself; `stat_fd` describes an open object, with identity, `u64` length and timestamps. A fresh path lookup cannot establish descriptor identity. |
| Ownership and reopening | Eight linear, read-only `Opened` slots. The caller must leave the file alone. ARM9 may reopen **during open** to discard an incomplete FAT lookup table (4 KiB budget per open card file). NitroFS has a separate fallback for its ROM table. Subsequent reads borrow that slot. | `std.os.Fd` is linear and provider-specific. `Fs` is shareable, with read/write, append, create, exclusive and no-follow modes and cursor operations. Closing can fail; a slot number belongs only to its own table. Reopening by name per read can splice versions; an open `MemFs` descriptor survives path replacement. |
| Reads and errors | `read_at` seeks to a signed 32-bit start, fills a slice and returns a count. Short/zero can mean EOF, seek failure or I/O error. Each `read_part` opens the path anew; `read` sizes by path first. A whole file or a large `read_part` request can exhaust the game heap. | `read_at` takes `u64` ranges, appends to `Bytes`, preserves the cursor and rolls back on `IoError`. `read_exact_at` distinguishes `UnexpectedEof` from I/O errors. `read_regular_bounded` opens once, checks `stat_fd` and probes for growth. The SDK cannot infer these guarantees from a byte count, `None` or `false`. |
| Changes | Card writes and appends can leave partial data. Rename refuses an existing target and guards against moving a directory into itself via FAT aliases. ROM is read-only. `nds.Save` is a separate 4096-byte save. | `write_atomic` needs exclusive creation and replacement by rename; durable writes also need file and directory sync. `Fs.rename` can replace. Checking for existence first races; deleting first risks losing the original. No SDK equivalent of descriptor locks, truncate or positional writes. |
| Copy and space | One background copy, no overwrite, progress and cancellation with the written prefix retained. Free space may still be counting. | `copy_file` publishes atomically, replacing by default. It has no such progress, cancellation or card-space protocol. |

A general `Fs` provider over `Files` would need new lower-level operations
for descriptor identity, precise errors, cursor and metadata handling
even for reads. Start by distinguishing EOF from I/O failure in the
runtime and returning size and identity for the same open handle. Test
those through both the ARM9 and emulated call paths before attempting
`read_regular_bounded`. In the reverse direction `Fs` could supply bytes for a
host fixture, but would still need console-specific directory, naming,
timing and copy behavior. `nds.FakeFiles` already models the SDK's slots
and paging in memory; it snapshots lists and uses literal string keys.
Use the console runtime to test FAT aliases, actual media limits and ROM
permissions. Keep the SDK service for these capabilities.

### Why even a read-only forwarding layer fails

`std.sys.Fs` is `shareable`: workers may call it concurrently. `nds.Files`
is local. To reproduce the compiler check independently of the rest of
`Fs`, put this in a scratch game's namespace and run `blood check --offline`
after `blood-nds sync`:

```blood
pub shareable service Length {
    fn size(path: str) -> Option<u64>;
}

pub layer SizeFromFiles: Length needs { nds.Files } {
    fn size(path: str) -> Option<u64> { nds.Files.size(path) }
}
```

Blood 0.0.26 rejects the layer with `layer_service_mismatch`. Removing
`shareable` from `Length` makes the example compile. Adding it to
`nds.Files` would expose shared state: ARM9's `path_of`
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

The SDK tests compare exact reads and replacement under `FakeFiles` and
`std.sys.MemFs`. The suite exercises fragmented card reads across the
emulated reply limit and reads a record at the end of a ROM file.
See [the ARM9 implementation](../sdk/runtime/arm9/device.c),
[the Blood binding](../sdk/nds/hardware.blood) and
[the tests](../sdk/nds/opened_tests.blood).

The std map and first-party catalog have no separate `Fses` service or
package. `SystemFs`, `MemFs`, `SimFs` (over `std.sim.Disk`) and `Fs.Empty`
are providers of `std.sys.Fs`; `FsSys` is host FFI. `std.fs_ops.walk_dir`,
`std.io.FdLineReader` and the fallback of `std.sys.Net.sendfile` consume
`Fs`. The `walk` and `watch` packages require host services and FFI;
`kv` needs locks, `stat_fd` and sync. None supplies a card driver.
Before claiming writable `Fs` support, exercise `std.test`'s
`verify_write_atomic_contract`, `verify_write_at_contract`,
`verify_range_lock_contract` and `verify_copy_contract` against that
provider, including full-card and interrupted writes on the target.
