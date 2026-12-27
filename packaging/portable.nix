{ pkgs, ulisten, version }:

let
  arch = pkgs.stdenv.hostPlatform.parsed.cpu.name;
  runtimeNames = {
    x86_64 = "runtime-x86_64";
    aarch64 = "runtime-aarch64";
  };
  runtimeHashes = {
    x86_64 = "sha256-JNqODhSbchHL+wClRRiaEQHLGNHyfUz8GJWDfSwwvDA=";
    aarch64 = "sha256-IH+JVVAM/o3VuCTKdRR4fAI5deCDsCafwUYAw4ARHYU=";
  };
  runtime = pkgs.fetchurl {
    url = "https://github.com/AppImage/AppImageKit/releases/download/12/${runtimeNames.${arch}}";
    hash = runtimeHashes.${arch};
  };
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
        "$OUT/usr/bin" \
        "$OUT/usr/lib" \
        "$OUT/usr/share/icons/hicolor/256x256/apps" \
        "$OUT/usr/share/ulisten/themes" \
        "$OUT/usr/share/fonts" \
        "$OUT/usr/etc/fonts" \
        "$OUT/usr/etc/ssl/certs"

      install -m755 ${ulisten}/bin/ulisten "$OUT/usr/bin/ulisten"

      ldd ${ulisten}/bin/ulisten \
        | awk '$2 == "=>" && $3 ~ /^\/nix\/store\// { print $3 }' \
        | sort -u > needed-libs.txt
      while IFS= read -r lib; do
        real=$(readlink -f "$lib")
        dir=$(dirname "$lib")
        for f in "$dir"/*; do
          [ -e "$f" ] || continue
          [ "$(readlink -f "$f")" = "$real" ] || continue
          cp -af --no-preserve=mode "$f" "$OUT/usr/lib/$(basename "$f")"
        done
      done < needed-libs.txt

      while IFS= read -r p; do
        for sub in pipewire-0.3 spa-0.2 alsa-lib; do
          if [ -d "$p/lib/$sub" ] && [ ! -d "$OUT/usr/lib/$sub" ]; then
            mkdir -p "$OUT/usr/lib/$sub"
            cp -a "$p/lib/$sub/." "$OUT/usr/lib/$sub/"
          fi
        done
      done < ${closureInfo}/store-paths

      glibc=$(grep -m1 -- '-glibc-[0-9]' ${closureInfo}/store-paths || true)
      if [ -n "$glibc" ] && [ -d "$glibc/lib" ]; then
        find "$glibc/lib" -maxdepth 1 \( -type f -o -type l \) \
          \( -name 'ld-linux-*.so.*' -o -name 'libnss_*.so.*' \) \
          -exec cp -Lf --no-preserve=mode -t "$OUT/usr/lib" {} +
        chmod +x "$OUT/usr/lib"/ld-linux-*.so.*
        if [ -d "$glibc/lib/gconv" ]; then
          mkdir -p "$OUT/usr/lib/gconv"
          cp -a "$glibc/lib/gconv/." "$OUT/usr/lib/gconv/"
        fi
      fi
      chmod -R u+w "$OUT/usr/lib"

      find "$OUT/usr/lib" -type f | while IFS= read -r f; do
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

      patchelf --remove-rpath "$OUT/usr/bin/ulisten"
      patchelf --set-interpreter "${interp}" "$OUT/usr/bin/ulisten" || true

      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSansMono.ttf "$OUT/usr/share/fonts/"
      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSansMono-Bold.ttf "$OUT/usr/share/fonts/"
      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSans.ttf "$OUT/usr/share/fonts/"
      cp ${pkgs.dejavu_fonts}/share/fonts/truetype/DejaVuSans-Bold.ttf "$OUT/usr/share/fonts/"
      install -m644 ${./fonts.conf} "$OUT/usr/etc/fonts/fonts.conf"
      install -m644 ${pkgs.cacert}/etc/ssl/certs/ca-bundle.crt \
        "$OUT/usr/etc/ssl/certs/ca-bundle.crt"

      install -m644 ${../assets/ulisten.png} "$OUT/ulisten.png"
      ln -s ulisten.png "$OUT/.DirIcon"
      install -m644 ${../assets/ulisten.png} \
        "$OUT/usr/share/icons/hicolor/256x256/apps/ulisten.png"
      install -m644 ${../packaging/ulisten.desktop} "$OUT/ulisten.desktop"
      cp -a ${../themes}/. "$OUT/usr/share/ulisten/themes/"

      install -m755 ${./AppRun} "$OUT/AppRun"
      loader=$(basename "$(ls "$OUT/usr/lib"/ld-linux-*.so.* | head -n 1)")
      sed -i "s|@LOADER@|$loader|g" "$OUT/AppRun"
      ln -s AppRun "$OUT/ulisten"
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
      chmod +x "$pkgdir/ulisten-${version}-${arch}/AppRun"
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
      mkdir -p "$out"
      cp -a ${portable} AppDir
      chmod -R u+w AppDir
      chmod +x AppDir/AppRun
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
