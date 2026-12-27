{ pkgs ? import <nixpkgs> {} }:

pkgs.mkShell {
  packages = with pkgs; [
    gcc
    gnumake
    pkg-config
    wayland
    wayland-scanner
    wayland-protocols
    libxkbcommon
    cairo
    pango
    libjpeg_turbo
    mpv
    libyaml
    dbus
    curl
    json_c
  ];
}
