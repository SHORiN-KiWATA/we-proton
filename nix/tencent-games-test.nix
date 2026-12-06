# 腾讯游戏在 NixOS 上的实测环境（WE-Proton / wegame-launcher）
#
# 这是社区实测记录，不是让腾讯游戏"绕过反作弊"的补丁。
# 只提供在 NixOS 上复现测试所需的工具链，并如实记录三个游戏的测试结论。
#
# 实测结论（we-proton-ge11-14-33，2026-12，NixOS 26.11）：
#   - 穿越火线（经典）：❌ 完全无法游玩，ACE 弹"检测到非法修改行为"
#     （比 README 里的 ⚠️"数据异常"更严重：连游戏都进不去）。
#   - 穿越火线高清竞技大区 CFHD：❌ 大厅能显示，但鼠标光标消失、点不了菜单，
#     实测与 ACE 调用的 ntoskrnl.exe.SeQueryInformationToken 未实现而 abort 有关。
#   - 枪神纪：✅ 可正常游玩；需关闭 Wine 的 Windows 鼠标加速，手感仍略差但可玩。
#
# 用法：作为 flake input 引入（见同目录 flake.nix）：
#   nix flake update wegame-launcher-src   # 拉取 wegame-launcher 最新版本
#   把 nixosModules.tencent-games-test 加入 imports，nixos-rebuild switch 即可。
{ pkgs, lib, launcherSrc ? null, ... }:

let
  # wegame-launcher（GPL-3.0-only）：单文件 Python + GTK4 脚本，
  # 一键在独立 prefix 里安装并运行 WeGame，会自动下载 WE-Proton 与 Steam Runtime。
  # 源码来自 flake input（wegame-launcher-src），跟随 main 分支最新版本；
  # lock 文件固定具体 commit 保证可复现，nix flake update 即拉取新版。
  src = if launcherSrc != null then launcherSrc else pkgs.fetchzip {
    url = "https://github.com/SHORiN-KiWATA/wegame-launcher/archive/refs/heads/main.tar.gz";
    hash = pkgs.lib.fakeHash; # 单独使用本模块时需改成实际 hash；推荐用 flake.nix entry。
  };

  wegame-launcher = pkgs.stdenv.mkDerivation rec {
    pname = "wegame-launcher";
    version = "main";

    inherit src;

    # NixOS 修复：Steam Runtime 的 pressure-vessel 在 bwrap 自检里执行 `true`，
    # 但 NixOS 的 true 在 /run/current-system/sw/bin（bwrap 不挂载 /run），会报
    # `bwrap: execvp true: No such file or directory`。给 proton_command 套 steam-run
    # 提供 FHS /bin 即可修复（只 patch 这一处，不碰 gamescope 那条 return command）。
    postPatch = ''
      substituteInPlace wegame-launcher \
        --replace '    return command' \
                  '    return ["${pkgs.steam-run}/bin/steam-run", *command]' \
        --replace '    return ["${pkgs.steam-run}/bin/steam-run", *command] + ["--", sys.executable, os.path.realpath(__file__), GAMESCOPE_SESSION_ARG, "--"]' \
                  '    return command + ["--", sys.executable, os.path.realpath(__file__), GAMESCOPE_SESSION_ARG, "--"]'
    '';

    # wrapGAppsHook4 + gobject-introspection 让 PyGObject 找到 Gtk-4.0 typelib，
    # 否则启动报 "ModuleNotFoundError: No module named 'gi'" / "Namespace Gtk not available"。
    nativeBuildInputs = [
      pkgs.wrapGAppsHook4
      pkgs.gobject-introspection
    ];
    buildInputs = with pkgs; [
      (python3.withPackages (p: [ p.pygobject3 ]))
      gtk4
      libx11
      libxext
      libxrandr
      libxrender
      libxi
      libxcursor
      libxinerama
      libxcomposite
      libxfixes
      libxxf86vm
      freetype
      fontconfig
      gnutls
      vulkan-loader
    ];

    dontBuild = true;
    dontConfigure = true;

    installPhase = ''
      runHook preInstall
      install -Dm755 wegame-launcher $out/bin/wegame-launcher
      install -Dm644 wegame-launcher.desktop $out/share/applications/wegame-launcher.desktop
      install -Dm644 wegame.png $out/share/icons/hicolor/256x256/apps/wegame.png
      runHook postInstall
    '';

    preFixup = ''
      gappsWrapperArgs+=(--prefix LD_LIBRARY_PATH : ${lib.makeLibraryPath buildInputs})
    '';

    meta = with lib; {
      description = "用 WE-Proton 在 NixOS 上安装/运行 WeGame 的简易启动器（实测用）";
      homepage = "https://github.com/SHORiN-KiWATA/wegame-launcher";
      license = licenses.gpl3Only;
      mainProgram = "wegame-launcher";
      platforms = platforms.linux;
    };
  };

  # 关掉 Windows 鼠标加速（枪神纪必需）：Wine 默认模拟 Windows 的
  # "提高指针精确度"，老游戏用 GetCursorPos 读绝对坐标会错位（点第 7 行却点到第 1 行）。
  wegameFixMouse = pkgs.writeShellScriptBin "wegame-fix-mouse" ''
    set -euo pipefail
    ROOT="$HOME/.wegame-launcher"
    PREFIX="$ROOT/prefix/pfx"
    RUNNER=$(find "$ROOT/runner" -maxdepth 2 -name proton -type f 2>/dev/null | head -1)
    [ -f "$PREFIX/user.reg" ] || { echo "找不到 prefix，先 wegame-launcher install" >&2; exit 1; }
    [ -n "$RUNNER" ] || { echo "找不到 Proton runner" >&2; exit 1; }
    echo "请先关闭 WeGame 与游戏，再运行本命令。"
    read -r -p "已关闭？回车继续，Ctrl+C 取消... " _
    REG="$HOME/.cache/wegame-launcher/no-mouse-accel.reg"
    mkdir -p "$(dirname "$REG")"
    cat > "$REG" <<'EOF'
REGEDIT4

[HKEY_CURRENT_USER\Control Panel\Mouse]
"MouseSpeed"="0"
"MouseThreshold1"="0"
"MouseThreshold2"="0"
EOF
    export STEAM_COMPAT_DATA_PATH="$ROOT/prefix" \
           STEAM_COMPAT_CLIENT_INSTALL_PATH="$ROOT/steam" \
           SteamAppId=0 SteamGameId=0 UMU_ID=wegame-launcher UMU_USE_STEAM=0 \
           PROTON_USE_WOW64=1 PROTON_USE_XALIA=0
    steam-run "$RUNNER" run regedit /S "Z:$(echo "$REG" | sed "s|$HOME||")"
    echo "完成。重开游戏测试手感。"
  '';

  # 冒烟自检：确认工具链就绪并打印手动测试步骤。
  smokeTest = pkgs.writeShellScriptBin "tencent-games-smoke-test" ''
    set -euo pipefail
    echo "=== 腾讯游戏 Linux 测试环境自检 ==="
    command -v wegame-launcher && wegame-launcher --help >/dev/null && echo "launcher OK"
    command -v steam >/dev/null && echo "steam OK" || echo "steam 未装"
    wegame-launcher status || true
    cat <<'EOF'

    实测结论（we-proton-ge11-14-33）：
      - 穿越火线经典：❌ ACE 弹"非法修改行为"，完全无法玩
      - CFHD 高清大区：❌ 大厅能显示但鼠标不可用（ACE ntoskrnl abort）
      - 枪神纪：✅ 可玩；先运行 wegame-fix-mouse 关鼠标加速
    请只用小号测试；不要尝试绕过反作弊。
    EOF
  '';
in
{
  environment.systemPackages = with pkgs; [
    wegame-launcher
    wegameFixMouse
    smokeTest
    steam
    gamemode
    mangohud
    passt
  ];

  programs.gamemode.enable = true;
}
