{
  description = "Local development environment for Cowriter (C++20 / BamboUI frontend)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs = { self, nixpkgs }:
    let
      supportedSystems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = nixpkgs.lib.genAttrs supportedSystems;
    in
    {
      devShells = forAllSystems (system:
        let
          pkgs = import nixpkgs { inherit system; };

          runtimeLibs = with pkgs; [
            vulkan-loader
            wayland
            libxkbcommon
            libx11
            libxcursor
            libxi
            libxinerama
            libxrandr
            libxcb
            openssl
            fontconfig
            freetype
            harfbuzz
            icu
            glfw
            curl
          ];
        in
        {
          default = pkgs.mkShell {
            name = "cowriter-bamboui";

            nativeBuildInputs = with pkgs; [
              cmake
              ninja
              pkg-config
              gcc
              clang
              llvm
              patchelf
              ripgrep
              fd
              git
              gh
            ];

            buildInputs = with pkgs; [
              glfw
              harfbuzz
              freetype
              icu
              fontconfig
              vulkan-loader
              vulkan-headers
              wayland
              libxkbcommon
              libx11
              libxcursor
              libxi
              libxinerama
              libxrandr
              libxcb
              openssl
              curl
              nlohmann_json
              catch2_3
            ];

            shellHook = ''
              export LD_LIBRARY_PATH="${pkgs.lib.makeLibraryPath runtimeLibs}''${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
            '';
          };
        });
    };
}
