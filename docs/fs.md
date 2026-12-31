# Card and NitroFS files with `std.sys.Fs`

Use `nds.Fs` to provide Blood 0.0.28's `std.sys.Fs` for regular files.
A file in `assets/files/levels/one.txt` is available as
`nitro:/levels/one.txt`. `/levels/one.txt` is on the default card.
On a DSi the internal SD card is `sd:/`; a flashcard uses `fat:/`.

```blood
namespace game

fn level(path: str) -> std.bytes.Bytes needs { std.sys.Fs } fails { std.sys.IoError } {
    std.sys.Fs.read_regular_bounded(path, 8192)?
}

pub fn main() -> u8 {
    provide { nds.Console, nds.Fs } {
        match try level("nitro:/levels/one.txt") {
            .Ok(data) => { nds.Log.line("level: ${data.len()} bytes"); 0u8 },
            .Err(e) => { nds.Log.line("$e"); 1u8 },
        }
    }
}
```

`read_regular_bounded` checks the length on the open file. It fails with
`Invalid` if the file exceeds your limit. Pick a limit that fits the game
heap. `read`, `read_text` and `read_into` load the whole file without a
game-specific limit. Reads are synchronous; plan large loads outside the
frame loop. Close readers before opening a writer or replacing a file.
This includes aliases, transfers and your own C code using the same volume.

For repeated reads, keep one descriptor and reuse a buffer:

```blood
fn tile(fd: std.os.Fd, index: u32, mut buf: std.bytes.Bytes)
    needs { std.sys.Fs } fails { std.sys.IoError } {
    buf.clear()
    if std.sys.Fs.read_at(fd, index.to_u64() * 512, 512, mut buf)? != 512 {
        fail std.sys.io(.UnexpectedEof, "")
    }
}

fn load(path: str) needs { std.sys.Fs } fails { std.sys.IoError } {
    let fd = std.sys.Fs.open(path, .Read)?
    defer std.sys.Fs.close_quiet(move fd)
    let buf = std.bytes.Bytes.with_capacity(512)
    tile(fd, 4u32, mut buf)?
    // Use buf.view_of() before reading the next tile.
    tile(fd, 1u32, mut buf)?
}
```

## Writing to the card

Use a sibling temporary file and replacement when publishing a complete file:

```blood
fn publish(path: str, data: [u8]) needs { std.sys.Fs } fails { std.sys.IoError } {
    std.sys.Fs.write_atomic(path, data)?
}
```

`write` and `write_os` on `nds.Fs` use the same **best-effort** replacement.
`std.sys.AtomicFile` creates the temporary file exclusively, writes it,
closes it and calls `rename_os`. The patched FatFs serializes replacement
on the mounted volume. With an existing destination, it reuses the directory
entry, preserving the name, instead of unlinking the destination first.
Names on different volumes cannot be renamed across drives. NitroFS is
read-only.

There is no journal. An I/O fault while changing metadata, removal of the
card or a power cut can leave an ambiguous result, lost clusters or damage
to the volume. After an I/O failure, stop writing and check the volume before
retrying. Do not rely on recovery of the previous file. For important data
keep a separate backup.

For streaming, open a descriptor explicitly. Check `close` on the successful
path: it can report deferred errors.

```blood
fn append(path: str, bytes: [u8]) needs { std.sys.Fs } fails { std.sys.IoError } {
    let fd = std.sys.Fs.open(path, .Append)?
    try {
        std.sys.Fs.write_all(fd, bytes)?
    } catch {
        e => { std.sys.Fs.close_quiet(move fd); fail e },
    }
    std.sys.Fs.close(move fd)?
}
```

`write_all` advances the cursor. `write_at` keeps the cursor, fills a gap
with zeroes, and refuses append descriptors. A failed direct write may
have written a prefix. `.Truncate` discards the old content at open.
Coordinate users of the same descriptor: large writes use several calls
and other operations on that descriptor can run between chunks.

After a FatFs I/O error, close the descriptor. Later `sync(.Ordered)` and
`close` report the recorded failure even if the device is available again.
Closing still releases the handle. Check the first error: retrying `sync`
cannot recover lost data.

`sync(fd, .Ordered)` asks libnds to flush FatFs buffers. `.Stable` is
unsupported; the SD and DLDI drivers cannot confirm a device-cache flush.
Directory sync is unsupported too. **Do not use `write_durable` here.**
With `.Stable` it fails before publication; with `.Ordered` it can report
a directory-sync failure after publishing the new file.

## Supported operations

- `open` and `open_mode_os`: `.Read`, `.ReadNonBlock` and
  `.ReadNonBlockNoFollow` for reads. The card also supports `.WriteOnly`,
  `.ReadWrite`, `.ReadWriteCreate`, their `NoFollow` forms, `.Truncate`,
  `.Append`, `.CreateNew`, `.ReadWriteCreateNew` and `.ReadWriteCreateTrunc`.
  `.ReadCreate` is unsupported. Permission bits are ignored on FAT.
  The drives have no symlinks. Regular file I/O
  can still wait for the device. Paths must be valid UTF-8, nonempty and
  at most 511 bytes, without embedded NUL. `read_into_os` also checks UTF-8.
- `size` and `stat_fd` refer to the same open regular file. Length is
  limited to 2,147,483,647 bytes. File identity is unavailable; timestamps
  and mode are zero. Do not treat two missing identities as a match.
- `read_some` and `read_some_max` append up to 4096 bytes and advance the
  cursor. `read_at` appends bytes at an absolute offset without advancing
  the cursor. EOF can give a short count. `read_exact_at` reports
  `UnexpectedEof` instead. A failed append restores the original bytes
  and length; the capacity may have grown.
- `close` consumes the descriptor and reports errors. `close_quiet` is
  convenient for deferred cleanup. Up to eight files can be open through
  this provider. Keep descriptors with their provider: these are virtual
  tokens, not sockets, native descriptors or `nds.Opened` slots.
- `rename`, `remove` and their `OsPath` forms operate on regular files.
  Open handles can block mutation even through a different FAT alias.
- Directory enumeration, path metadata, descriptor truncation, memory
  mapping and advisory locking remain unsupported (`ENOTSUP`).

Use `nds.Files` for directory operations, FAT metadata, or
reading pixels directly into a `u16` slice. `nds.Transfer` supplies
background copies and cancellation. For a PC test without a console, use
`std.sys.MemFs` with the same game helper.

## Reproducing the tests

- `cd sdk/nds && blood test --offline` exercises path checks, 64-bit
  bounds and rollback after an injected second-chunk failure.
- In `tests/reader`, `blood-nds emu run 20` runs the game on the ARM9.
  Two cothreads read different offsets on the same descriptor, then the
  game checks its sequential cursor. It also tests slot exhaustion and
  stale handles. Use a disposable emulated card.
- In `tests/writer`, `blood-nds emu run 40` checks exclusive creation,
  append, positional I/O, sharing conflicts, replacement and cleanup.
  Use a disposable card. Look for `writer result=0` in `build/emu/out.log`.
- In `tests/suite`, `blood-nds test -k 'std.sys.Fs' -k 'a file in more parts'`
  runs Blood on the host with `nds.Console.Emulated` and `nds.Fs`.
  The ARM9 owns the files. A 262,146-byte read crosses the 256 KiB reply
  limit near the end of a fragmented file. Each reply is synchronous.
