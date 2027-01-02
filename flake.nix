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
          pkgs.openssl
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

      papirus-fioren = pkgs.runCommand "papirus-fioren" { } ''
        PAP_SRC="${pkgs.papirus-icon-theme}/share/icons/Papirus"
        OUT="$out/share/icons/Papirus-Fioren"
        mkdir -p "$OUT"
        cat > "$OUT/index.theme" <<'THEME_EOF'
        [Icon Theme]
        Name=Papirus-Fioren
        Comment=Fioren monochrome grey folder overlay over Papirus-Dark
        Inherits=Papirus-Dark,breeze-dark,hicolor
        Example=folder
        FollowsColorScheme=true
        Directories=16x16/places,22x22/places,24x24/places,32x32/places,48x48/places,64x64/places,96x96/places,128x128/places,22x22/apps,22x22/categories,24x24/apps,24x24/categories,32x32/apps,32x32/categories,48x48/apps,48x48/categories,64x64/apps,64x64/categories
        ScaledDirectories=16x16@2x/places,22x22@2x/places,24x24@2x/places,32x32@2x/places,48x48@2x/places,64x64@2x/places,22x22@2x/apps,22x22@2x/categories,24x24@2x/apps,24x24@2x/categories,32x32@2x/apps,32x32@2x/categories,48x48@2x/apps,48x48@2x/categories,64x64@2x/apps,64x64@2x/categories

        [16x16/places]
        Context=Places
        Size=16
        Type=Fixed

        [16x16@2x/places]
        Context=Places
        Size=16
        Scale=2
        Type=Fixed

        [22x22/places]
        Context=Places
        Size=22
        Type=Fixed

        [22x22@2x/places]
        Context=Places
        Size=22
        Scale=2
        Type=Fixed

        [24x24/places]
        Context=Places
        Size=24
        Type=Fixed

        [24x24@2x/places]
        Context=Places
        Size=24
        Scale=2
        Type=Fixed

        [32x32/places]
        Context=Places
        Size=32
        Type=Fixed

        [32x32@2x/places]
        Context=Places
        Size=32
        Scale=2
        Type=Fixed

        [48x48/places]
        Context=Places
        Size=48
        Type=Fixed

        [48x48@2x/places]
        Context=Places
        Size=48
        Scale=2
        Type=Fixed

        [64x64/places]
        Context=Places
        Size=64
        Type=Fixed

        [64x64@2x/places]
        Context=Places
        Size=64
        Scale=2
        Type=Fixed

        [96x96/places]
        Context=Places
        Size=96
        Type=Fixed

        [128x128/places]
        Context=Places
        Size=128
        Type=Fixed

        [22x22/apps]
        Context=Applications
        Size=22
        Type=Fixed

        [22x22@2x/apps]
        Context=Applications
        Size=22
        Scale=2
        Type=Fixed

        [22x22/categories]
        Context=Categories
        Size=22
        Type=Fixed

        [22x22@2x/categories]
        Context=Categories
        Size=22
        Scale=2
        Type=Fixed

        [24x24/apps]
        Context=Applications
        Size=24
        Type=Fixed

        [24x24@2x/apps]
        Context=Applications
        Size=24
        Scale=2
        Type=Fixed

        [24x24/categories]
        Context=Categories
        Size=24
        Type=Fixed

        [24x24@2x/categories]
        Context=Categories
        Size=24
        Scale=2
        Type=Fixed

        [32x32/apps]
        Context=Applications
        Size=32
        Type=Fixed

        [32x32@2x/apps]
        Context=Applications
        Size=32
        Scale=2
        Type=Fixed

        [32x32/categories]
        Context=Categories
        Size=32
        Type=Fixed

        [32x32@2x/categories]
        Context=Categories
        Size=32
        Scale=2
        Type=Fixed

        [48x48/apps]
        Context=Applications
        Size=48
        Type=Fixed

        [48x48@2x/apps]
        Context=Applications
        Size=48
        Scale=2
        Type=Fixed

        [48x48/categories]
        Context=Categories
        Size=48
        Type=Fixed

        [48x48@2x/categories]
        Context=Categories
        Size=48
        Scale=2
        Type=Fixed

        [64x64/apps]
        Context=Applications
        Size=64
        Type=Fixed

        [64x64@2x/apps]
        Context=Applications
        Size=64
        Scale=2
        Type=Fixed

        [64x64/categories]
        Context=Categories
        Size=64
        Type=Fixed

        [64x64@2x/categories]
        Context=Categories
        Size=64
        Scale=2
        Type=Fixed
        THEME_EOF
        for sz in 16x16 16x16@2x 22x22 22x22@2x 24x24 24x24@2x 32x32 32x32@2x 48x48 48x48@2x 64x64 64x64@2x 96x96 128x128; do
          src_dir="$PAP_SRC/$sz/places"
          dst_dir="$OUT/$sz/places"
          [ -d "$src_dir" ] || continue
          mkdir -p "$dst_dir"
          if [ -e "$src_dir/folder-grey.svg" ]; then
            ln -sfn "$src_dir/folder-grey.svg" "$dst_dir/folder.svg"
            for alias in inode-directory.svg gtk-directory.svg stock_folder.svg; do
              ln -sfn folder.svg "$dst_dir/$alias"
            done
          fi
          for link in "$src_dir"/*.svg; do
            [ -L "$link" ] || continue
            name="''${link##*/}"
            case "$name" in
              folder-blue*|user-blue*) continue ;;
            esac
            tgt="$(readlink "$link" 2>/dev/null || true)"
            case "$tgt" in
              *-blue*)
                gtgt="$(printf '%s' "$tgt" | sed 's/-blue/-grey/g')"
                if [ -e "$src_dir/$gtgt" ]; then
                  ln -sfn "$src_dir/$gtgt" "$dst_dir/$name"
                fi
                ;;
            esac
          done
          for link in "$src_dir"/*.svg; do
            [ -L "$link" ] || continue
            name="''${link##*/}"
            [ -e "$dst_dir/$name" ] && continue
            tgt="$(readlink "$link" 2>/dev/null || true)"
            case "$tgt" in
              folder.svg|folder-open.svg|user-home.svg|user-home-open.svg|user-desktop.svg|folder-download.svg|folder-documents.svg|folder-pictures.svg|folder-music.svg|folder-video.svg|folder-network.svg|folder-publicshare.svg|folder-templates.svg|folder-locked.svg)
                if [ -e "$dst_dir/$tgt" ]; then
                  ln -sfn "$tgt" "$dst_dir/$name"
                fi
                ;;
            esac
          done
          if [ -e "$src_dir/folder-grey-network.svg" ]; then
            ln -sfn "$src_dir/folder-grey-network.svg" "$dst_dir/network-workgroup.svg"
          fi
          case "$sz" in
            96x96|128x128) ;;
            *)
              if [ -e "$src_dir/folder-grey-applications.svg" ]; then
                for cat in apps categories; do
                  mkdir -p "$OUT/$sz/$cat"
                  ln -sfn "$src_dir/folder-grey-applications.svg" "$OUT/$sz/$cat/system-software-install.svg"
                done
              fi
              ;;
          esac
        done
      '';

      fioren-videothumb = pkgs.runCommand "fioren-videothumb" { } ''
        mkdir -p "$out/bin" "$out/share/thumbnailers"
        cat > "$out/bin/fioren-videothumb" <<'EOF'
        #!/bin/sh
        set -eu
        [ "$#" -ge 2 ] || exit 1
        IN="$1"
        OUT="$2"
        SZ="''${3:-256}"
        case "$SZ" in
          '''|*[!0-9]*) SZ=256 ;;
        esac
        [ "$SZ" -ge 32 ] || SZ=32
        [ "$SZ" -le 512 ] || SZ=512
        if "${pkgs.ffmpeg-headless}/bin/ffmpeg" -nostdin -v error -y -threads 1 -noaccurate_seek -ss 1 \
            -i "$IN" -map 0:v:0 -an -sn -dn -frames:v 1 \
            -vf "scale='min($SZ,iw)':-2" -c:v png -f image2 "$OUT" 2>/dev/null \
            && [ -s "$OUT" ]; then
          exit 0
        fi
        exec "${pkgs.ffmpeg-headless}/bin/ffmpeg" -nostdin -v error -y -threads 1 \
          -i "$IN" -map 0:v:0 -an -sn -dn -frames:v 1 \
          -vf "scale='min($SZ,iw)':-2" -c:v png -f image2 "$OUT"
        EOF
        chmod 755 "$out/bin/fioren-videothumb"
        cat > "$out/share/thumbnailers/fioren-video.thumbnailer" <<EOF
        [Thumbnailer Entry]
        TryExec=$out/bin/fioren-videothumb
        Exec=$out/bin/fioren-videothumb %i %o %s
        MimeType=video/mp4;video/x-matroska;video/webm;video/quicktime;video/x-msvideo;video/x-ms-wmv;video/x-flv;video/mpeg;video/mp2t;video/3gpp;video/ogg;video/x-ogm+ogg;video/x-m4v;
        EOF
      '';

      pcmanfm-qt = pkgs.symlinkJoin {
        name = "pcmanfm-qt-wrapped";
        paths = [ pkgs.lxqt.pcmanfm-qt pkgs.qt6Packages.qt6ct pkgs.papirus-icon-theme papirus-fioren fioren-videothumb ];
        nativeBuildInputs = [ pkgs.makeWrapper ];
        postBuild = ''
          for b in pcmanfm-qt qt6ct; do
            if [ -e "$out/bin/$b" ]; then
              wrapProgram "$out/bin/$b" \
                --set-default QT_QPA_PLATFORM wayland \
                --set-default QT_QPA_PLATFORMTHEME qt6ct \
                --set-default QT_AUTO_SCREEN_SCALE_FACTOR 0 \
                --set-default QT_SCALE_FACTOR 1.2 \
                --prefix QT_PLUGIN_PATH : "${pkgs.qt6Packages.qt6ct}/lib/qt-6/plugins" \
                --prefix XDG_DATA_DIRS : "${fioren-videothumb}/share:${papirus-fioren}/share:${pkgs.papirus-icon-theme}/share"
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
              --set-default QT_AUTO_SCREEN_SCALE_FACTOR 0 \
              --set-default QT_SCALE_FACTOR 1.2 \
              --prefix QT_PLUGIN_PATH : "${pkgs.qt6Packages.qt6ct}/lib/qt-6/plugins" \
              --prefix XDG_DATA_DIRS : "${papirus-fioren}/share:${pkgs.papirus-icon-theme}/share"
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
