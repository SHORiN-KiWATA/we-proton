# 关掉 Windows 鼠标加速（枪神纪必需）：Wine 默认模拟 Windows 的
# "提高指针精确度"，老游戏用 GetCursorPos 读绝对坐标会错位（点第 7 行却点到第 1 行）。
# 用法：nix run github:yjymosheng/we-proton/nix#fix-mouse
{ pkgs, lib, ... }:

let
  script = pkgs.writeShellScriptBin "wegame-fix-mouse" ''
    set -euo pipefail
    ROOT="$HOME/.wegame-launcher"
    PREFIX="$ROOT/prefix/pfx"
    RUNNER=$(find "$ROOT/runner" -maxdepth 2 -name proton -type f 2>/dev/null | head -1)
    [ -f "$PREFIX/user.reg" ] || { echo "找不到 prefix，先 nix run ...#wegame-launcher install" >&2; exit 1; }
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
in
pkgs.stdenv.mkDerivation {
  pname = "wegame-fix-mouse-wrapped";
  version = "1.0";
  nativeBuildInputs = [ pkgs.makeWrapper ];
  buildInputs = [ script pkgs.steam-run ];
  dontUnpack = true;
  installPhase = ''
    mkdir -p $out/bin
    makeWrapper ${script}/bin/wegame-fix-mouse $out/bin/wegame-fix-mouse \
      --prefix PATH : ${lib.makeBinPath [ pkgs.steam-run ]}
  '';
}
