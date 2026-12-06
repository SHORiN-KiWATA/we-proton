{
  description = "实测 NixOS 下腾讯游戏与 WE-Proton 的兼容状态（可直接 nix run）";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

    # wegame-launcher 没有提供 flake.nix，这里用 tarball input 跟踪 main 分支。
    # flake.lock 固定具体 commit 保证可复现；
    # 运行 `nix flake update wegame-launcher-src` 即拉取上游最新版本。
    wegame-launcher-src = {
      url = "github:SHORiN-KiWATA/wegame-launcher/main";
      flake = false;
    };
  };

  outputs = { self, nixpkgs, wegame-launcher-src, ... }:
    let
      lib = nixpkgs.lib;
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems = f: lib.genAttrs systems (system: f (import nixpkgs {
        inherit system;
        config.allowUnfree = true;
      }));
    in {
      packages = forAllSystems (pkgs: {
        wegame-launcher = import ./wegame-launcher.nix {
          inherit pkgs lib;
          src = wegame-launcher-src;
        };
      });

      # 直接运行：nix run github:yjymosheng/we-proton/nix#wegame-launcher
      apps = forAllSystems (pkgs: {
        default = {
          type = "app";
          program = "${self.packages.${pkgs.stdenv.hostPlatform.system}.wegame-launcher}/bin/wegame-launcher";
          meta.description = "用 WE-Proton 在 NixOS 上安装并运行 WeGame";
        };
        wegame-launcher = self.apps.${pkgs.stdenv.hostPlatform.system}.default;
        fix-mouse = {
          type = "app";
          program = "${import ./fix-mouse.nix { inherit pkgs lib; }}/bin/wegame-fix-mouse";
          meta.description = "关闭 Wine 的 Windows 鼠标加速（枪神纪需要）";
        };
      });
    };
}
