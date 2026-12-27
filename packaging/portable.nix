{ pkgs, ulisten, version }:

let
  arch = pkgs.stdenv.hostPlatform.parsed.cpu.name;
  runtimeNames = {
    x86_64 = "runtime-x86_64";
    aarch64 = "runtime-aarch64";
  };
  runtimeHashes = {
    x86_64 = "sha256-L8qLRDySUQ8Ug6iD9gBhrQm0a5eLJjHIB82HOkfsJg0=";
    aarch64 = "sha256-AMvfz5F8xsD/bTNH1Z4Moff0Wm3xpCig1tinhmTYdEQ=";
  };
  runtime = pkgs.fetchurl {
    url = "https://github.com/AppImage/type2-runtime/releases/download/20251108/${runtimeNames.${arch}}";
    hash = runtimeHashes.${arch};
  };
  muslCC = pkgs.pkgsStatic.stdenv.cc;
  muslC = "${muslCC}/bin/${muslCC.targetPrefix}cc";
  interp =
    if arch == "aarch64" then "/lib/ld-linux-aarch64.so.1"
    else "/lib64/ld-linux-x86-64.so.2";
  closureInfo = pkgs.closureInfo { rootPaths = [ ulisten ]; };

  portable = pkgs.stdenv.mkDerivation {
    pname = "ulisten-portable";
    inherit version;
    dontUnpack = true;
    nativeBuildInputs = with pkgs; [
      patchelf
      binutils
      coreutils
      findutils
      gnused
    ];
    buildCommand = ''
      set -euo pipefail
      OUT=$out
      mkdir -p \
        "$OUT/bin" \
        "$OUT/lib/ulisten" \
        "$OUT/share/icons/hicolor/256x256/apps" \
        "$OUT/share/applications" \
        "$OUT/share/ulisten/themes" \
        "$OUT/share/fonts" \
        "$OUT/etc/fonts" \
        "$OUT/etc/ssl/certs"

      install -m755 ${ulisten}/bin/ulisten "$OUT/lib/ulisten/ulisten"

      ldd ${ulisten}/bin/ulisten \
        | awk '
            $2 == "=>" && $3 ~ /^\/nix\/store\// { print $3; next }
            $1 ~ /^\/nix\/store\// { print $1 }
          ' | sort -u > needed-libs.txt

      dirs=$(while IFS= read -r lib; do dirname "$lib"; done < needed-libs.txt | sort -u)
      while IFS= read -r dir; do
        for f in "$dir"/*; do
          [ -e "$f" ] || continue
          base=$(basename "$f")
          case "$base" in
            *.so*) ;;
            *) continue ;;
          esac
          if [ -L "$f" ]; then
            target=$(readlink "$f")
            case "$target" in
              /*) cp -Lf --no-preserve=mode "$f" "$OUT/lib/$base" ;;
              *) cp -af --no-preserve=mode "$f" "$OUT/lib/$base" ;;
            esac
          else
            cp -af --no-preserve=mode "$f" "$OUT/lib/$base"
          fi
        done
      done <<EOF
      $dirs
      EOF

      while IFS= read -r p; do
        for sub in pipewire-0.3 spa-0.2 alsa-lib; do
          if [ -d "$p/lib/$sub" ] && [ ! -d "$OUT/lib/$sub" ]; then
            mkdir -p "$OUT/lib/$sub"
            cp -a "$p/lib/$sub/." "$OUT/lib/$sub/"
          fi
        done
      done < ${closureInfo}/store-paths

      glibc=$(grep -m1 -- '-glibc-[0-9]' ${closureInfo}/store-paths || true)
      if [ -n "$glibc" ] && [ -d "$glibc/lib" ]; then
        find "$glibc/lib" -maxdepth 1 \( -type f -o -type l \) \
          \( -name 'ld-linux-*.so.*' -o -name 'libnss_*.so.*' \) \
          -exec cp -Lf --no-preserve=mode -t "$OUT/lib" {} +
        chmod +x "$OUT/lib"/ld-linux-*.so.*
        if [ -d "$glibc/lib/gconv" ]; then
          mkdir -p "$OUT/lib/gconv"
          cp -a "$glibc/lib/gconv/." "$OUT/lib/gconv/"
        fi
      fi
      chmod -R u+w "$OUT/lib"

      # Fix absolute DT_NEEDED paths (e.g. mpv's libmujs) and pull in the
      # referenced library from the closure.
      find "$OUT/lib" -type f | while IFS= read -r f; do
        [ "$(od -An -tx1 -N4 "$f" | tr -d ' \n')" = "7f454c46" ] || continue
        readelf -d "$f" 2>/dev/null \
          | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' \
          | while IFS= read -r need; do
            case "$need" in
              /nix/store/*)
                base=$(basename "$need")
                cp -Lf --no-preserve=mode "$need" "$OUT/lib/$base"
                patchelf --replace-needed "$need" "$base" "$f" || true
                ;;
            esac
          done
      done

      find "$OUT/lib" -type f | while IFS= read -r f; do
        base=$(basename "$f")
        case "$base" in
          ld-linux-*|ld-*.so*) continue ;;
        esac
        if [ "$(od -An -tx1 -N4 "$f" | tr -d ' \n')" = "7f454c46" ]; then
          rpath=$(patchelf --print-rpath "$f" 2>/dev/null || true)
          if [ -n "$rpath" ]; then
            patchelf --remove-rpath "$f" 2>/dev/null || true
          fi
        fi
      done

      patchelf --remove-rpath "$OUT/lib/ulisten/ulisten"
      patchelf --set-interpreter "${interp}" "$OUT/lib/ulisten/ulisten" || true

      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSansMono.ttf "$OUT/share/fonts/"
      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSansMono-Bold.ttf "$OUT/share/fonts/"
      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSans.ttf "$OUT/share/fonts/"
      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSans-Bold.ttf "$OUT/share/fonts/"
      install -m644 ${./fonts.conf} "$OUT/etc/fonts/fonts.conf"
      install -m644 ${pkgs.cacert}/etc/ssl/certs/ca-bundle.crt \
        "$OUT/etc/ssl/certs/ca-bundle.crt"

      install -m644 ${../assets/ulisten.png} \
        "$OUT/share/icons/hicolor/256x256/apps/ulisten.png"
      install -m644 ${../packaging/ulisten.desktop} \
        "$OUT/share/applications/ulisten.desktop"
      cp -a ${../themes}/. "$OUT/share/ulisten/themes/"

      loader=$(basename "$(ls "$OUT/lib"/ld-linux-*.so.* | head -n 1)")
      ${muslC} -static -Os -s -DLOADER_NAME="\"$loader\"" \
        -o "$OUT/bin/ulisten" ${./launcher.c}
      patchelf --remove-rpath "$OUT/bin/ulisten" 2>/dev/null || true
    '';
  };

  tarball = pkgs.stdenv.mkDerivation {
    pname = "ulisten-tarball";
    inherit version;
    dontUnpack = true;
    nativeBuildInputs = with pkgs; [
      gnutar
      gzip
      coreutils
    ];
    buildCommand = ''
      set -euo pipefail
      mkdir -p "$out"
      pkgdir=$(mktemp -d)
      mkdir -p "$pkgdir/ulisten-${version}-${arch}"
      cp -a ${portable}/. "$pkgdir/ulisten-${version}-${arch}/"
      chmod +x "$pkgdir/ulisten-${version}-${arch}/bin/ulisten"
      tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
        --mode='u+rwX,go+rX,go-w' \
        -C "$pkgdir" -cf - "ulisten-${version}-${arch}" \
        | gzip -9n > "$out/ulisten-${version}-${arch}.tar.gz"
    '';
  };

  appimage = pkgs.stdenv.mkDerivation {
    pname = "ulisten-appimage";
    inherit version;
    dontUnpack = true;
    nativeBuildInputs = with pkgs; [
      squashfsTools
      coreutils
    ];
    buildCommand = ''
      set -euo pipefail
      mkdir -p "$out" AppDir/usr
      cp -a ${portable}/bin AppDir/usr/bin
      cp -a ${portable}/lib AppDir/usr/lib
      cp -a ${portable}/share AppDir/usr/share
      cp -a ${portable}/etc AppDir/usr/etc
      chmod -R u+w AppDir
      install -m644 ${../assets/ulisten.png} AppDir/ulisten.png
      ln -s ulisten.png AppDir/.DirIcon
      install -m644 ${../packaging/ulisten.desktop} AppDir/ulisten.desktop
      loader=$(basename "$(ls AppDir/usr/lib/ld-linux-*.so.* | head -n 1)")
      ${muslC} -static -Os -s -DULISTEN_LAYOUT_USR \
        -DLOADER_NAME="\"$loader\"" -o AppDir/AppRun ${./launcher.c}
      patchelf --remove-rpath AppDir/AppRun 2>/dev/null || true
      mksquashfs AppDir filesystem.squashfs -all-root -noappend -comp gzip \
        -no-progress > /dev/null
      cat ${runtime} filesystem.squashfs \
        > "$out/ulisten-${version}-${arch}.AppImage"
      chmod +x "$out/ulisten-${version}-${arch}.AppImage"
    '';
  };
in
{
  inherit portable tarball appimage;
}
