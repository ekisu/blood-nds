{
  inputs.blood-nds.url = "@BLOOD_NDS_URL@";

  # The shell brings blood-nds, the matching Blood compiler, LLVM and an emulator.
  outputs = { blood-nds, ... }: { inherit (blood-nds) devShells; };
}
