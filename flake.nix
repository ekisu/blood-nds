{
  description = "Nintendo DS games in Blood";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = {
        x86_64-linux = { asset = "linux-x86_64"; sha256 = "6722f48ec0407017595c0539682077132385607710f1657e3766884a6483365b"; };
        aarch64-linux = { asset = "linux-arm64"; sha256 = "657610f36a2c0b04148a651f2f1308f58ef304e11f2991a4b7e0ad2207db1bce"; };
      };
      each = f: builtins.mapAttrs (system: release: f nixpkgs.legacyPackages.${system} system release) systems;
    in
    {
      packages = each (pkgs: system: release: rec {
        # Must match BLOOD_VERSION in tools/build/toolchain.blood: tools/llvm/rewrite.blood depends on this compiler's output.
        blood = pkgs.stdenvNoCC.mkDerivation rec {
          pname = "blood";
          version = "0.0.28";
          src = pkgs.fetchurl {
            url = "https://github.com/anomalyco/blood/releases/download/v${version}/blood-${version}-${release.asset}.tar.gz";
            inherit (release) sha256;
          };
          sourceRoot = ".";
          nativeBuildInputs = [ pkgs.patchelf ];
          dontConfigure = true;
          dontBuild = true;
          dontFixup = true;
          installPhase = ''
            root=$(dirname "$(find . -name std-store -maxdepth 3 | head -1)")
            mkdir -p $out/lib $out/bin
            cp -r --preserve=timestamps "$root" $out/lib/blood
            # The release uses the distribution's /lib loader. The CLI build and
            # `blood pkg fetch` also run inside the Nix sandbox.
            patchelf --set-interpreter ${pkgs.stdenv.cc.bintools.dynamicLinker} \
              --set-rpath ${pkgs.stdenv.cc.libc}/lib $out/lib/blood/blood
            ln -s ../lib/blood/blood $out/bin/blood
          '';
        };

        # nixpkgs' clang with its headers beside it. For packages with C, such as `ui`, Blood reads
        # headers only from the compiler's own lib/clang and include, and does not follow links out.
        clang =
          let libc = pkgs.lib.getDev pkgs.stdenv.cc.libc; in
          pkgs.runCommand "clang-with-headers" { } ''
            cp -r ${pkgs.clang} $out
            chmod -R u+w $out
            mkdir -p $out/lib/clang
            cp -rL ${pkgs.clang}/resource-root $out/lib/clang/${pkgs.lib.versions.major pkgs.clang.version}
            cp -rL ${libc}/include $out/include
            chmod -R u+w $out
            rm -r $out/resource-root
            grep -rlIF -e ${pkgs.clang} -e ${libc}/include $out/bin $out/nix-support | xargs sed -i \
              "s|${pkgs.clang}/resource-root|$out/lib/clang/${pkgs.lib.versions.major pkgs.clang.version}|g; s|${pkgs.clang}|$out|g; s|${libc}/include|$out/include|g"
          '';

        blocksdsImage = pkgs.callPackage ./nix/blocksds-image.nix { };
        libnds = pkgs.callPackage ./nix/libnds.nix { inherit blocksdsImage; };
        blocksds = pkgs.callPackage ./nix/blocksds.nix { inherit blocksdsImage libnds mbedtls; };
        mbedtls = pkgs.callPackage ./nix/mbedtls.nix { inherit blocksdsImage; };
        dswifi = pkgs.callPackage ./nix/dswifi.nix { inherit blocksds; };

        # melonDS DS with the open BIOS that melonDS has for the DSi, so dsi = true needs no files of a console.
        melondsds = pkgs.libretro.melondsds.overrideAttrs (old: { patches = (old.patches or [ ]) ++ [ ./nix/melondsds.patch ]; });

        # Use the VFS declarations of the exact libretro-common that the core uses.
        emulator =
          let
            prefix = "-DFETCHCONTENT_SOURCE_DIR_LIBRETRO-COMMON:STRING=";
            common = pkgs.lib.removePrefix prefix (pkgs.lib.findFirst (pkgs.lib.hasPrefix prefix)
              (throw "melondsds no longer specifies libretro-common") melondsds.cmakeFlags);
          in pkgs.runCommandCC "blood-nds-emulator" { buildInputs = [ pkgs.openssl ]; } ''
            mkdir -p $out/bin $out/lib
            cp ${melondsds}/lib/retroarch/cores/melondsds_libretro.so $out/lib/
            cp ${./tools/emulator/card.h} card.h
            $CC -O2 -Wall -Wextra -Werror -I. -I${common}/include -I${./sdk/nds} -I${./sdk/runtime/shared} -DNDS_EMU_CORE="\"$out/lib/melondsds_libretro.so\"" ${./tools/emulator/emu.c} -o $out/bin/nds-emu -ldl -lcrypto
          '';

        # Compiles split.cpp and links the host workspace with it. Only this
        # compiler gets the search paths for the LLVM 21 C++ API.
        hostClang = clang.overrideAttrs (old: {
          name = "clang-with-llvm";
          buildCommand = old.buildCommand + ''
            echo "-cxx-isystem ${pkgs.llvmPackages_21.llvm.dev}/include" >> $out/nix-support/libcxx-cxxflags
            # Blood runs test binaries outside the package fixup phase, with
            # a clean environment. They need the runtime paths at link time.
            llvmLib=${pkgs.llvmPackages_21.llvm.lib}/lib
            echo "-L$llvmLib -rpath $llvmLib -rpath ${pkgs.stdenv.cc.cc.lib}/lib" >> $out/nix-support/cc-ldflags
          '';
        });

        # Blood does not cache C++ or the tests linked with it, so nds_llvm links this library instead.
        # tests/run compares the copy of the source with the checkout.
        splitter = pkgs.runCommand "nds-split" { } ''
          mkdir -p $out/lib $out/src
          cp ${./tools/llvm/split.cpp} $out/src/split.cpp
          ${hostClang}/bin/clang -std=c++17 -O2 -fno-rtti -fPIC -c $out/src/split.cpp -o split.o
          ${pkgs.llvmPackages_21.llvm}/bin/llvm-ar rcsD $out/lib/libnds_split.a split.o
        '';

        # Let Blood verify the locked dependencies. Keep its package trees and receipts,
        # but leave the mutable Git mirrors out of the fixed-output derivation.
        hostDeps = pkgs.stdenvNoCC.mkDerivation {
          name = "blood-nds-host-deps";
          src = self;
          nativeBuildInputs = [ blood pkgs.gitMinimal pkgs.cacert ];
          dontConfigure = true;
          dontBuild = true;
          dontFixup = true;
          installPhase = ''
            export HOME=$TMPDIR BLOOD_PKG_CACHE=$TMPDIR/pkgs
            blood pkg fetch
            rm -rf "$BLOOD_PKG_CACHE/git"
            mv "$BLOOD_PKG_CACHE" "$out"
          '';
          outputHashMode = "recursive";
          outputHash = "sha256-JFLa6nhvLfiEXTfBWXEJneb2uMtZugDue4xpwiGHFqA=";
        };

        blood-nds = pkgs.stdenvNoCC.mkDerivation {
          name = "blood-nds";
          src = self;
          nativeBuildInputs = [ blood pkgs.makeWrapper ];
          dontConfigure = true;
          buildPhase = ''
            export HOME=$TMPDIR BLOOD_CC=${hostClang}/bin/clang LIBRARY_PATH=${splitter}/lib
            # Blood requires the cache directory to belong to the user running it.
            cp -r ${hostDeps} "$TMPDIR/host-pkgs"
            chmod -R u+w "$TMPDIR/host-pkgs"
            BLOOD_PKG_CACHE="$TMPDIR/host-pkgs" blood build blood_nds.main --release --offline --frozen -o build/blood-nds
          '';
          installPhase = ''
            mkdir -p $out/share/blood-nds $out/bin $out/libexec
            cp -r apps sdk tools template $out/share/blood-nds/
            mkdir $out/share/blood-nds/nix
            cp nix/mbedtls_nds.h nix/tls13.h $out/share/blood-nds/nix/
            ln -s ${mbedtls} $out/share/blood-nds/sdk/mbedtls
            cp build/blood-nds $out/libexec/
            makeWrapper $out/libexec/blood-nds $out/bin/blood-nds \
              --set BLOOD_NDS_HOME $out/share/blood-nds \
              --set-default BLOOD_CC ${clang}/bin/clang \
              --set-default BLOCKSDS ${blocksds.variables.BLOCKSDS} \
              --set-default WONDERFUL_TOOLCHAIN ${blocksds.variables.WONDERFUL_TOOLCHAIN} \
              --set-default BLOOD_NDS_WIFI ${dswifi} \
              --set-default BLOOD_NDS_EMU ${emulator} \
              --prefix PATH : ${pkgs.lib.makeBinPath [ blood pkgs.coreutils pkgs.llvmPackages_21.llvm pkgs.imagemagick pkgs.curl pkgs.git ]}
          '';
          # tests/run uses the checkout. Exercise the installed wrapper and its copy of the SDK too.
          doInstallCheck = true;
          installCheckPhase = ''
            "$out/bin/blood-nds" new sample
            (cd sample && "$out/bin/blood-nds" sync)
            cmp sdk/nds/nds.blood sample/.nds/nds/nds.blood
            cmp sdk/runtime/shared/emu.h sample/.nds/nds/emu.h
            test -s sample/.nds/nds/calls.inc
            test -s sample/build/gen/assets.c
            sed -i 's/^https = false/https = true/' sample/nds.toml
            mkdir sample/c
            cp tests/tls-provider/c/profile.c sample/c/
            (cd sample && "$out/bin/blood-nds" build)
            test -s sample/build/sample.nds
            cp -r examples/sequencer sample-dual
            chmod -R u+w sample-dual
            (cd sample-dual && "$out/bin/blood-nds" build)
            test -s sample-dual/build/arm7/arm7.elf
            cmp sdk/nds7/services.blood sample-dual/.nds/nds7/services.blood
            cmp sdk/nds_ipc/ipc.blood sample-dual/.nds/nds_ipc/ipc.blood
            grep -Fxq 'const CAPACITY: u64 = 2048' sample-dual/.nds/nds_ipc/capacity.blood
          '';
        };

        default = blood-nds;
      });

      # Games reuse this shell: see template/flake.nix.
      devShells = each (pkgs: system: _: {
        default = pkgs.mkShellNoCC {
          packages = [ self.packages.${system}.blood-nds self.packages.${system}.blood pkgs.clang pkgs.desmume pkgs.util-linux ]; # unshare, for offline servers
          BLOOD_CC = "${self.packages.${system}.clang}/bin/clang"; # links the tests that run on this computer
          # Blood looks for the libraries itself, in the folders of other distributions and here. When it does not
          # find them, it runs again the tests that passed.
          LIBRARY_PATH = "${pkgs.stdenv.cc.libc}/lib";
          shellHook = "unset NIX_CFLAGS_COMPILE NIX_LDFLAGS"; # headers of other packages in the shell stop the build of `ui`
        };
        # For tests/run in this repository: the tool from the checkout.
        dev = pkgs.mkShellNoCC {
          # Without the installed blood-nds, which would be built again for each commit. `nix build` checks it.
          packages = [ self.packages.${system}.blood pkgs.clang pkgs.desmume pkgs.util-linux pkgs.llvmPackages_21.llvm pkgs.imagemagick pkgs.curl pkgs.git pkgs.perl ];
          shellHook = "unset NIX_CFLAGS_COMPILE NIX_LDFLAGS";
          BLOOD_CC = "${self.packages.${system}.hostClang}/bin/clang";
          LIBRARY_PATH = pkgs.lib.makeLibraryPath [ self.packages.${system}.splitter pkgs.stdenv.cc.libc pkgs.llvmPackages_21.llvm.lib pkgs.stdenv.cc.cc.lib ];
          BLOOD_NDS_SPLITTER = self.packages.${system}.splitter;
          BLOOD_NDS_HOST_DEPS = self.packages.${system}.hostDeps;
          inherit (self.packages.${system}.blocksds.variables) BLOCKSDS WONDERFUL_TOOLCHAIN;
          BLOOD_NDS_WIFI = self.packages.${system}.dswifi;
          BLOOD_NDS_LWIP = "${self.packages.${system}.dswifi.src}/lwip"; # for tests/tcp
          BLOOD_NDS_EMU = self.packages.${system}.emulator;
        };
      });
    };
}
