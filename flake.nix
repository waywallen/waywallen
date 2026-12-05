{
  description = "Development environment for waywallen";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
    rust-overlay = {
      url = "github:oxalica/rust-overlay";
      inputs.nixpkgs.follows = "nixpkgs";
    };
    lito = {
      url = "github:litocpp/lito";
      inputs.nixpkgs.follows = "nixpkgs";
      inputs.flake-utils.follows = "flake-utils";
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      flake-utils,
      rust-overlay,
      lito,
    }:
    flake-utils.lib.eachDefaultSystem (
      system:
      let
        overlays = [ (import rust-overlay) ];
        pkgs = import nixpkgs { inherit system overlays; };

        rustToolchain = pkgs.rust-bin.stable.latest.default.override {
          extensions = [
            "rust-src"
            "rustfmt"
            "clippy"
          ];
        };

        litoPkg = lito.packages.${system}.default;

        litoWrapped = pkgs.writeShellScriptBin "lito" ''
          exec ${litoPkg}/bin/lito --use-env-flags "$@"
        '';

        rustLinker = pkgs.writeShellScript "rust-linker-wrapper" ''
          exec ${pkgs.llvmPackages.clang-unwrapped}/bin/clang \
            -L${pkgs.glibc}/lib \
            -L${pkgs.gcc-unwrapped.lib}/lib \
            -Wl,--dynamic-linker=${pkgs.glibc}/lib/ld-linux-x86-64.so.2 \
            -Wl,-rpath,${pkgs.glibc}/lib \
            -Wl,-rpath,${pkgs.gcc-unwrapped.lib}/lib \
            -fuse-ld=${pkgs.llvmPackages.lld}/bin/ld.lld \
            "$@"
        '';
      in
      {
        packages.lito = litoWrapped;

        devShells.default = pkgs.mkShell {
          nativeBuildInputs = with pkgs; [
            pkg-config
            cmake
            ninja
            protobuf
            rustToolchain
            glslang
            wayland
            litoWrapped
          ];

          buildInputs = with pkgs; [
            libpulseaudio
            wayland
            wayland-protocols
            ffmpeg
            libgbm
            libva
            libxml2
            fontconfig
            freetype
            harfbuzz
            expat
            icu
            openssl
            dav1d
            lz4
            vulkan-loader
            vulkan-headers
            libGL
            libxkbcommon
            libxcb
            libx11
            libxext
            libxrender
          ];

          CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER = "${rustLinker}";

          CC = "${pkgs.llvmPackages.clang-unwrapped}/bin/clang";

          LIBCLANG_PATH = "${pkgs.llvmPackages.libclang.lib}/lib";

          LITO_ALLOWED_ROOTS = "/nix/store";

          C_INCLUDE_PATH = "${pkgs.vulkan-headers}/include";
          CPLUS_INCLUDE_PATH = "${pkgs.vulkan-headers}/include";
          CFLAGS = "-I${pkgs.vulkan-headers}/include";
          CXXFLAGS = "-I${pkgs.vulkan-headers}/include";

          LD_LIBRARY_PATH = pkgs.lib.makeLibraryPath (
            with pkgs;
            [
              vulkan-loader
              libGL
              wayland
              libgbm
              ffmpeg
              libpulseaudio
              libva
              libxkbcommon
              libxcb
              libx11
              libxext
              libxrender
              harfbuzz
              gcc-unwrapped.lib
            ]
          );
        };
      }
    );
}
