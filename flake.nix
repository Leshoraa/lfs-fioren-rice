{
  description = "lfs-fioren-rice Wayland desktop stack (progressive, underterm, fioren-bar, pcmanfm-qt, fioren-rec)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
    progressive-src = {
      url = "github:nszmak35/progressive/85ff702";
      flake = false;
    };
    underterm-src = {
      url = "github:tarilka0gg/underterm/5e32030";
      flake = false;
    };
  };

  outputs = { self, nixpkgs, progressive-src, underterm-src }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; };

      wlrootsPkg = pkgs.wlroots_0_20;
      scenefxPkg = pkgs.scenefx_0_5;

      progressive = pkgs.stdenv.mkDerivation {
        pname = "progressive";
        version = "0.1-85ff702";
        src = progressive-src;

        nativeBuildInputs = [
          pkgs.pkg-config
          pkgs.wayland-scanner
          pkgs.python3
          pkgs.makeWrapper
        ];

        buildInputs = [
          wlrootsPkg
          scenefxPkg
          pkgs.wayland
          pkgs.wayland-protocols
          pkgs.libxkbcommon
          pkgs.libinput
          pkgs.pixman
          pkgs.libdrm
          pkgs.python3
          pkgs.mesa
          pkgs.libGL
        ];

        postPatch = ''
          python3 ${./progressive/patch-progressive.py} .
        '';

        buildPhase = ''
          runHook preBuild
          make CC="$CC" PREFIX="$out" SYSCONFDIR=/etc XWAYLAND= XLIBS=
          runHook postBuild
        '';

        installPhase = ''
          runHook preInstall
          install -Dm 755 progressive "$out/bin/progressive"
          install -Dm 755 progressivectl "$out/bin/progressivectl"
          wrapProgram "$out/bin/progressive" \
            --set-default LIBGL_DRIVERS_PATH "${pkgs.mesa}/lib/dri" \
            --set-default GBM_BACKENDS_PATH "${pkgs.mesa}/lib/gbm" \
            --set-default __EGL_VENDOR_LIBRARY_FILENAMES "${pkgs.mesa}/share/glvnd/egl_vendor.d/50_mesa.json" \
            --set-default XKB_CONFIG_ROOT "${pkgs.xkeyboard_config}/share/X11/xkb"
          runHook postInstall
        '';
      };

      underterm = pkgs.stdenv.mkDerivation {
        pname = "underterm";
        version = "0.1-5e32030";
        src = underterm-src;

        nativeBuildInputs = [
          pkgs.pkg-config
          pkgs.wayland-scanner
          pkgs.python3
          pkgs.ncurses
          pkgs.makeWrapper
        ];

        buildInputs = [
          pkgs.wayland
          pkgs.wayland-protocols
          pkgs.pixman
          pkgs.fontconfig
          pkgs.freetype
          pkgs.harfbuzz
          pkgs.libpng
          pkgs.zlib
          pkgs.libxkbcommon
          pkgs.xorgproto
        ];

        postPatch = ''
          for f in Makefile wl-port/mkwl.py; do
            [ -f "$f" ] && substituteInPlace "$f" --replace-quiet "/usr/share/wayland-protocols" "${pkgs.wayland-protocols}/share/wayland-protocols"
          done
        '';

        buildPhase = ''
          runHook preBuild
          make CC="$CC" PREFIX="$out" wayland
          runHook postBuild
        '';

        installPhase = ''
          runHook preInstall
          mkdir -p "$out/bin" "$out/share/terminfo"
          make PREFIX="$out" TERMINFO="$out/share/terminfo" install || {
            install -Dm 755 underterm "$out/bin/underterm"
          }
          wrapProgram "$out/bin/underterm" \
            --set-default XKB_CONFIG_ROOT "${pkgs.xkeyboard_config}/share/X11/xkb"
          runHook postInstall
        '';
      };

      fioren-bar = pkgs.stdenv.mkDerivation {
        pname = "fioren-bar";
        version = "1.0";
        src = ./fioren-bar;

        nativeBuildInputs = [
          pkgs.pkg-config
          pkgs.wayland-scanner
          pkgs.makeWrapper
        ];

        buildInputs = [
          pkgs.wayland
          pkgs.wayland-protocols
          pkgs.cairo
          pkgs.pango
          pkgs.glib
          pkgs.alsa-lib
          pkgs.libxkbcommon
        ];

        buildPhase = ''
          runHook preBuild
          make clean
          make CC="$CC"
          runHook postBuild
        '';

        installPhase = ''
          runHook preInstall
          install -Dm 755 fioren-bar "$out/bin/fioren-bar"
          wrapProgram "$out/bin/fioren-bar" \
            --set-default XKB_CONFIG_ROOT "${pkgs.xkeyboard_config}/share/X11/xkb"
          runHook postInstall
        '';
      };

      pcmanfm-qt = pkgs.symlinkJoin {
        name = "pcmanfm-qt-wrapped";
        paths = [ pkgs.lxqt.pcmanfm-qt pkgs.qt6Packages.qt6ct pkgs.papirus-icon-theme ];
        nativeBuildInputs = [ pkgs.makeWrapper ];
        postBuild = ''
          for b in pcmanfm-qt qt6ct; do
            if [ -e "$out/bin/$b" ]; then
              wrapProgram "$out/bin/$b" \
                --set-default QT_QPA_PLATFORM wayland \
                --set-default QT_QPA_PLATFORMTHEME qt6ct \
                --prefix QT_PLUGIN_PATH : "${pkgs.qt6Packages.qt6ct}/lib/qt-6/plugins" \
                --prefix XDG_DATA_DIRS : "${pkgs.papirus-icon-theme}/share"
            fi
          done
        '';
      };

      kdialog = pkgs.symlinkJoin {
        name = "kdialog-wrapped";
        paths = [ pkgs.kdePackages.kdialog ];
        nativeBuildInputs = [ pkgs.makeWrapper ];
        postBuild = ''
          if [ -e "$out/bin/kdialog" ]; then
            wrapProgram "$out/bin/kdialog" \
              --set-default QT_QPA_PLATFORM wayland \
              --set-default QT_QPA_PLATFORMTHEME qt6ct \
              --prefix QT_PLUGIN_PATH : "${pkgs.qt6Packages.qt6ct}/lib/qt-6/plugins" \
              --prefix XDG_DATA_DIRS : "${pkgs.papirus-icon-theme}/share"
          fi
        '';
      };

      fioren-rec = pkgs.stdenv.mkDerivation {
        pname = "fioren-rec";
        version = "1.0";
        src = ./fioren-rec;

        nativeBuildInputs = [
          pkgs.pkg-config
          pkgs.wayland-scanner
        ];

        buildInputs = [
          pkgs.wayland
          pkgs.wayland-protocols
          pkgs.ffmpeg
          pkgs.pipewire
        ];

        buildPhase = ''
          runHook preBuild
          make clean
          make CC="$CC"
          runHook postBuild
        '';

        installPhase = ''
          runHook preInstall
          install -Dm 755 fioren-rec "$out/bin/fioren-rec"
          runHook postInstall
        '';
      };

      fioren-desktop = pkgs.symlinkJoin {
        name = "fioren-desktop";
        paths = [
          progressive
          underterm
          fioren-bar
          pcmanfm-qt
          kdialog
          fioren-rec
          pkgs.seatd
          pkgs.dbus
          pkgs.pipewire
          pkgs.wireplumber
          pkgs.playerctl
          pkgs.cava
          pkgs.libnotify
          pkgs.grim
          pkgs.slurp
          pkgs.wl-clipboard
          pkgs.starship
          pkgs.nerd-fonts.jetbrains-mono
          pkgs.noto-fonts
          pkgs.fontconfig
        ];
      };
    in
    {
      packages.${system} = {
        inherit progressive underterm fioren-bar pcmanfm-qt kdialog fioren-rec fioren-desktop;
        default = fioren-desktop;
      };
    };
}
