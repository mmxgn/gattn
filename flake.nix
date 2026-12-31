{
  description = "gattn - attention hub for OpenCode and Pi sessions";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
      # ponytail: rebuild vte from source — nixpkgs ships it with gtk4=false
      vte-gtk4 = pkgs.vte.overrideAttrs (old: {
        buildInputs = old.buildInputs ++ [ pkgs.gtk4 ];
        mesonFlags = map (f: if f == "-Dgtk4=false" then "-Dgtk4=true" else f) old.mesonFlags;
      });
    in
    {
      packages.${system}.default = pkgs.stdenv.mkDerivation {
        pname = "gattn";
        version = "0.3.0-alpha.1";
        src = pkgs.lib.cleanSourceWith {
          src = ./.;
          filter =
            path: type:
            let
              base = baseNameOf (toString path);
            in
            !(builtins.elem base [
              "build"
              ".cache"
              "result"
            ]);
        };
        nativeBuildInputs = with pkgs; [
          meson
          ninja
          pkg-config
          wrapGAppsHook4
        ];
        buildInputs = [
          pkgs.gtk4
          pkgs.libadwaita
          vte-gtk4
          pkgs.gtksourceview5
        ];
        # gattn spawns agent TUIs from PATH; make OpenCode and Node (needed by
        # a user-installed Pi launcher) available in the packaged runtime.
        preFixup = ''
          gappsWrapperArgs+=(--prefix PATH : ${
            pkgs.lib.makeBinPath [
              pkgs.opencode
              pkgs.nodejs
            ]
          })
        '';
      };

      devShells.${system}.default = pkgs.mkShell {
        packages = with pkgs; [
          gcc
          pkg-config
          gtk4
          libadwaita
          vte-gtk4
          gtksourceview5
          meson
          ninja
          meld
          opencode
          nodejs
        ];
      };
    };
}
