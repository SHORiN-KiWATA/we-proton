{
  description = "NixOS module for testing Tencent games with WE-Proton";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

    # wegame-launcher 没有提供 flake.nix，这里用 tarball input 跟踪 main 分支。
    # 默认 flake.lock 固定具体 commit 保证可复现；
    # 运行 `nix flake update wegame-launcher-src` 即拉取上游最新版本。
    wegame-launcher-src = {
      url = "github:SHORiN-KiWATA/wegame-launcher/main";
      flake = false;
    };
  };

  outputs = { self, nixpkgs, wegame-launcher-src, ... }:
    let
      lib = nixpkgs.lib;
      system = "x86_64-linux";
      pkgs = import nixpkgs {
        inherit system;
        config.allowUnfree = true;
      };
      tencent-games-test = import ./tencent-games-test.nix {
        inherit pkgs lib;
        launcherSrc = wegame-launcher-src;
      };
    in {
      nixosModules.tencent-games-test = tencent-games-test;
    };
}
