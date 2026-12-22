{
  description = "nitro - init system with Rust nitroctl";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs = { self, nixpkgs }:
    let
      supportedSystems = [ "x86_64-freebsd" ];
      forAllSystems = nixpkgs.lib.genAttrs supportedSystems;
    in {
      packages = forAllSystems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in {
          default = pkgs.stdenv.mkDerivation rec {
            pname = "nitro";
            version = "0.1.0";

            src = ./.;

            cargoDeps = pkgs.rustPlatform.importCargoLock {
              lockFile = ./rs/Cargo.lock;
            };
            cargoRoot = "rs";

            nativeBuildInputs = with pkgs; [
              meson
              ninja
              pkg-config
              cargo
              rustc
              rustPlatform.cargoSetupHook
            ];

            buildInputs = with pkgs; [
              linux-pam
            ];

            mesonBuildType = "minsize";

            meta = with pkgs.lib; {
              description = "nitro init system";
              platforms = platforms.linux;
            };
          };
        });

      devShells = forAllSystems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in {
          default = pkgs.mkShell {
            inputsFrom = [ self.packages.${system}.default ];
            packages = with pkgs; [
              cmake
              bazel
              clippy
              rustfmt
              clang-tools
            ];
          };
        });
    };
}
