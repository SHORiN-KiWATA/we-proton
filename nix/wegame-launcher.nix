# wegame-launcher：单文件 Python + GTK4 脚本，一键在独立 prefix 安装并运行 WeGame。
# 源码来自 flake input，跟随 wegame-launcher 的 main 分支最新 commit（由 flake.lock 固定）。
{ pkgs, lib, src, ... }:

pkgs.stdenv.mkDerivation rec {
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
}
