{
  description = "wl-find: Ctrl+F for the whole screen on Wayland. Type what to find, then click it";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      forAllSystems =
        f:
        nixpkgs.lib.genAttrs [ "x86_64-linux" "aarch64-linux" ] (
          system: f nixpkgs.legacyPackages.${system}
        );
    in
    {
      packages = forAllSystems (pkgs: {
        default = pkgs.callPackage ./package.nix { };
      });

      # wl-find on PATH, and the find bar kept loaded as a user service.
      homeManagerModules.default = import ./module.nix self;

      checks = forAllSystems (pkgs: {
        package = self.packages.${pkgs.stdenv.hostPlatform.system}.default;
        # writeNu does not parse the script; a syntax error would only show
        # on the first Super+/. And what it copies and opens.
        script =
          pkgs.runCommand "wl-find-nu-check"
            {
              nativeBuildInputs = [
                pkgs.nushell
                pkgs.nodejs
                pkgs.util-linux # script, for a terminal
              ];
            }
            ''
              nu -n -c 'if not (nu-check ${./wl-find.nu}) { nu-check --debug ${./wl-find.nu} }'
              node ${./.}/test/actions.js
              touch $out
            '';
        # wl-find-ocr reads a small screen right, every word in its place.
        ocr =
          pkgs.runCommand "wl-find-ocr-check"
            {
              nativeBuildInputs = [
                pkgs.nodejs
                self.packages.${pkgs.stdenv.hostPlatform.system}.default.ocr
              ];
            }
            ''
              HOME=$TMPDIR node ${./.}/test/ocr.js
              touch $out
            '';
        # The bar's regular expressions, and wl-find's url and path presets,
        # against Neovim's own; what the bar finds with them; and whether Qt can
        # read it all, whose JavaScript is an older one than node's.
        regex =
          pkgs.runCommand "wl-find-regex-check"
            {
              nativeBuildInputs = [
                pkgs.nodejs
                pkgs.neovim-unwrapped
                pkgs.qt6.qtdeclarative
              ];
            }
            ''
              HOME=$TMPDIR node ${./.}/test/vim-regex.js
              HOME=$TMPDIR node ${./.}/test/presets.js
              node ${./.}/test/find.js
              qmllint ${./find.js} ${./vim-regex.js} ${./wl-find.qml}
              touch $out
            '';
      });

      formatter = forAllSystems (pkgs: pkgs.nixfmt);
    };
}
