# blood-nds

Make Nintendo DS games in [Blood](https://blood-lang.org). Your game is plain Blood: no C, no FFI, and its tests run on your computer.

```sh
nix run github:ekisu/blood-nds -- new mygame
cd mygame
nix develop           # Blood 0.0.21, LLVM, blood-nds and an emulator
blood-nds test
blood-nds run
```

The shell includes the [BlocksDS](https://blocksds.skylyrac.net) SDK; the first run downloads it. To use another install, set `BLOCKSDS` and `WONDERFUL_TOOLCHAIN`.

## A game

```
mygame/
  nds.toml        name, title in the DS menu, memory
  assets/*.png    one sprite each: hero.png becomes assets.HERO
  game/           your code and tests
  icon.bmp        optional menu icon, 32x32 with 16 colors
  flake.nix       pins the blood-nds version
```

`.nds/` and `build/` are generated. `.nds/nds` is the DS package, copied from the tool on every build so it always matches the C runtime. To move a game to a newer blood-nds, run `nix flake update blood-nds`. To try local changes to blood-nds in a game, create it with `--from path:/your/blood-nds`.

A function asks for the parts of the console it uses, and `main` provides the real ones:

```blood
pub fn frame(mut s: State) needs { nds.Frame, nds.Video } {
    let input = nds.Frame.next()        // waits for the next of 60 frames a second
    if input.holds(.Right) { s.x += 2i32 }
    nds.Video.draw(0u32, assets.HERO, s.x, s.y)
}

pub fn main() -> u8 {
    provide { nds.Console } {
        let s = State.new()
        while true { frame(mut s) }
    }
    0u8
}
```

Tests swap in a console made of memory, with the input written out:

```blood
test "right moves the hero" {
    provide { nds.Fake([nds.Input { held: nds.Key.Right.bit() }]) } {
        let s = State.new()
        frame(mut s)
        assert nds.FakeControl.sprite(0u32) == .Some(nds.Drawn { image: assets.HERO, x: 122i32, y: 88i32 })
    }
}
```

| Service | What it does |
| --- | --- |
| `nds.Frame` | Wait for the next frame, read keys and stylus |
| `nds.Video` | 128 sprites and a background color, on the bottom screen |
| `nds.Text` | 32x24 text, on the top screen |
| `nds.Sound` | One square-wave tone at a time |
| `nds.Save` | One save of up to 4 KB, as `NAME.sav` on the flashcard |

`examples/breakout` uses all of them.

## On a real DS

`blood-nds send HOST:PORT [DIR]` builds the game and uploads it to an FTP server such as ftpd. Copying `build/NAME.nds` to the card works too.

If the game crashes, the top screen turns red and says why and where: `index out of bounds in game.step`.

## Limits

- No tile maps, music, 3D or Wi-Fi yet.
- All images together must fit in 128 KB, at 2 bytes per pixel.
- The stack has 16 KB, so avoid deep recursion. Data in `Vec` and `str` lives in the heap (`heap_kb`).
- The DS has no floating point unit. Use integers, like the 1/256 pixels in `examples/breakout/game/rules.blood`.
- In hot loops, a `u32` counter is faster than `u64`.
- `std` services for files, network, processes and threads do not work; use the ones above.

## How it works

Blood has no 32-bit ARM target. It does have wasm32, whose LLVM IR already has 32-bit pointers. `libexec/lower` rewrites the wasm parts of that IR and hands it to LLVM's ARM backend; no WebAssembly is involved. `runtime/runtime.c` boots the console and implements the services over libnds.

The rewrite edits text the compiler prints, so blood-nds accepts one Blood version. To move to a new one, change it in `bin/blood-nds`, `flake.nix` and every `workspace.blood`, then run `tests/run`.

## Tests

`nix develop .#dev --command tests/run` tests the `nds` package, the example and a new game, then boots `tests/selftest` in an emulator. That ROM repeats text, 64-bit, float and heap work on the DS and compares the results with this computer.

## License

[MIT](LICENSE). ROMs also contain parts of [BlocksDS](https://blocksds.skylyrac.net/docs/guides/licenses/), under their own licenses.
