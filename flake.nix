{
  description = "Minimal M3U music player using raw Wayland, Cairo/Pango, libmpv and MPRIS";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-parts.url = "github:hercules-ci/flake-parts";
    flake-parts.inputs.nixpkgs-lib.follows = "nixpkgs";
  };

  outputs =
    inputs@{ flake-parts, ... }:
    flake-parts.lib.mkFlake { inherit inputs; } {
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];

      perSystem =
        { pkgs, self', ... }:
        let
          nativeBuildInputs = with pkgs; [
            pkg-config
            wayland-scanner
            wayland-protocols
          ];
          buildInputs = with pkgs; [
            wayland
            libxkbcommon
            cairo
            pango
            libjpeg_turbo
            mpv
            libyaml
            dbus
            curl
            json_c
            glib
            harfbuzz
          ];
          # Keep a clean source tree even when the repo is not a git checkout
          # (otherwise the local build/ directory would be copied in).
          src = pkgs.lib.cleanSourceWith {
            src = ./.;
            filter =
              path: _type:
              let
                base = baseNameOf (toString path);
              in
              base != "build" && base != "result"
              && !(pkgs.lib.hasPrefix "result-" base);
          };
          common = {
            inherit nativeBuildInputs buildInputs src;
            LDFLAGS = "-Wl,-rpath,${pkgs.lib.makeLibraryPath buildInputs}";
          };

          ulisten = pkgs.stdenv.mkDerivation (
            common
            // {
              pname = "ulisten";
              version = "0.1.0";

              installPhase = ''
                runHook preInstall
                make install PREFIX=$out
                runHook postInstall
              '';

              meta = {
                description = "Minimal M3U music player with a raw Wayland flat UI";
                mainProgram = "ulisten";
                platforms = pkgs.lib.platforms.linux;
              };
            }
          );
          portable = import ./packaging/portable.nix {
            inherit pkgs ulisten;
            version = ulisten.version;
          };
        in
        {
          packages = {
            inherit ulisten;
            default = ulisten;
            inherit (portable) appimage tarball portable;
          };

          apps.default = {
            type = "app";
            program = "${self'.packages.default}/bin/ulisten";
          };

          checks = {
            default = self'.packages.default;
            tests = pkgs.stdenv.mkDerivation (
              common
              // {
                pname = "ulisten-tests";
                version = self'.packages.default.version;
                buildPhase = "make test";
                installPhase = "mkdir -p $out";
              }
            );
          };

          devShells.default = pkgs.mkShell {
            packages = nativeBuildInputs ++ buildInputs ++ [
              pkgs.gcc
              pkgs.gnumake
            ];
          };
        };
    };
}
