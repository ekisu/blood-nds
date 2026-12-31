# Expose one SDK tree to the compiler, the DSi ARM7 build and games. Keep the
# image immutable: the headers, archives and licenses come from one libnds.
{ symlinkJoin, blocksdsImage, libnds, mbedtls }:
symlinkJoin (final: {
  pname = "blocksds";
  inherit (blocksdsImage) version;
  meta = { inherit (blocksdsImage.meta) description homepage platforms; };
  paths = [ blocksdsImage ];
  postBuild = ''
    sdk=$out/thirdparty/blocksds/core
    rm -r "$sdk/libs/libnds"
    ln -s ${libnds} "$sdk/libs/libnds"
    ln -s ${mbedtls} "$sdk/libs/blood-nds-mbedtls"
    test -f "$sdk/libs/libnds/lib/libnds9.a"
    test -f "$sdk/libs/libnds/lib/libnds7.a"
  '';

  passthru.variables = {
    WONDERFUL_TOOLCHAIN = "${final.finalPackage}";
    BLOCKSDS = "${final.finalPackage}/thirdparty/blocksds/core";
  };
})
