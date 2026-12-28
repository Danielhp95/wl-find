# wl-find

Ctrl+F for the whole screen, on Wayland. Press a key and a find bar comes up.
As you type a [pattern](#patterns), each match on the focused output is
outlined. Press Enter to act on them:

- a single match is clicked;
- several get [wl-kbptr](https://github.com/moverest/wl-kbptr) hints, so you
  pick one by its letters.

Or pick one in the bar: Tab outlines the next match brighter than the rest,
Shift+Tab the one before, and Enter then clicks that one alone.

Ctrl+Enter does the same with a right click, Ctrl+Y copies the text of the
match to the clipboard instead of clicking it (with hints, the one you pick),
and Ctrl+O opens it with `xdg-open`: a URL in your browser, a file in the app
for its type.

Ctrl+T finds every URL on the screen, and Ctrl+T again every file path. What
you type then picks among them: see [URLs and paths](#urls-and-paths).

Ctrl+R reads the screen again, and keeps what you typed: for when it changed
after the bar came up, as a page that was still loading.

Esc, a click elsewhere, or Enter on an empty bar closes it. Ctrl+H shows or
hides a cheat sheet of these keys and of the patterns.

It works on Hyprland, sway, niri and COSMIC, and on other compositors with
the same Wayland protocols (see [Requirements](#requirements)).

## Patterns

What you type is a Neovim regular expression under `\v` (very magic, see
`:help /\v`), so `(foo|bar)+` needs no backslashes and a literal `(` is `\(`.
All of `:help pattern` that makes sense on one line of text works: lazy repeats
(`{-}`), `<` and `>`, lookaround (`@=`, `@!`, `@<=`, `@<!`, `@>`), `\zs` and `\ze`,
`%[]`, `&`, back references, and `\m`, `\M` and `\V` to change the magic level.
Start with `\V` to search for text literally. What needs a buffer or a cursor
(`%V`, `%#`, `%'m`, `%23l`, `%23c`, `%23v`) and `~` are refused.

Case works as with `'ignorecase'` and `'smartcase'`: `save` also finds `Save`,
but `Save` does not find `save`. `\c` and `\C` override that.

A match can span words on a line, which are searched joined by single spaces.
It cannot span lines. `bad pattern` in the bar means the text is not a pattern
yet, as `(foo` is on the way to `(foo)`, or that it backtracks too much to finish.

The bar has its own matcher, `vim-regex.js`, as QML's RegExp has no lookbehind.
`test/vim-regex.js` checks it against Neovim, pattern by pattern:

```sh
node test/vim-regex.js   # needs nvim on PATH
```

## Start with a pattern

`wl-find --query PATTERN` (`-q`) opens the bar with PATTERN already typed, as a
[pattern](#patterns) like any other, and presses Enter for you as soon as the
screen is read: one match is clicked, several get hints. If there is no match,
the bar stays open and says so. Typing in the bar before that takes the Enter
back, and the pattern is yours to edit.

Add `--copy` (`-y`) to have Ctrl+Y pressed instead of Enter: the match, or the
one you pick of several by its hint, is copied rather than clicked, as kitty's
hints do with `--program @`.

```sh
wl-find -q 'TODO|FIXME'   # your own, to click
wl-find -q 'TODO|FIXME' -y   # ...or to copy
```

## URLs and paths

Ctrl+T in the bar finds all the URLs on the screen, Ctrl+T again all the file
paths, and a third Ctrl+T any text again. What you type picks among them: `nix`
leaves the URLs with `nix` in them. `wl-find --type TYPE` (`-t`) starts with
either and, like `--query`, presses Enter for you, as kitty's
`kitten hints --type` does.

| Type   | Matches                                                                     |
| ------ | --------------------------------------------------------------------------- |
| `url`  | `http`, `https`, `ftp`, `ssh`, `git`, `file`... URLs, in any case; ones with no scheme, as browsers' address bars show them: `github.com/a/b`, `www.example.org`, `example.com`; and your own servers: `localhost:5173`, `192.168.1.20:8080` |
| `path` | anything with a `/` in it, or a name with an extension: `src/main.rs`, `~/.zshrc`, `Cargo.lock` |

Quotes and brackets around a match are not part of it, nor is the punctuation
that ends a sentence, nor the frame of a table: `(see src/main.rs).` is
`src/main.rs`. A `)` ends a URL only if it has no `(` to close, so
`en.wikipedia.org/wiki/Foo_(bar)` is whole. A URL with no scheme needs a `/`
after its host, a `www.`, or a common ending (`.com`, `.org`, `.net`, `.io`,
`.dev`, `.ai` and a few more), so `README.md` is not one. A path with a space in
it is two matches, and `path` also takes what only looks like one, such as
`and/or`.

Ctrl+O opens all of a URL or a path, though you typed only a part of it. A URL
with no scheme is opened as `https://`, or as `http://` if it is your own
server.

A path is looked up on the disk before it is copied or opened, as the disk
knows its letters better than any reading of them: `src/Maln.rs` is copied as
`src/main.rs`, if that is there and it can be no other. A relative path is
looked for where the programs in your terminals run, the terminal you last
typed in first. One that is not found is taken as it was read.

The types are plain patterns, at the top of `find.js`, if you want to adapt one.

```lua
-- Hyprland, hyprland.lua
hl.bind("SUPER + U", hl.dsp.exec_cmd("wl-find --type url"))
hl.bind("SUPER + P", hl.dsp.exec_cmd("wl-find --type path"))
-- ...to copy, not to click
hl.bind("SUPER + SHIFT + U", hl.dsp.exec_cmd("wl-find --type url --copy"))
```

`node test/presets.js` checks the patterns against Neovim, line by line (it
needs nvim too), `test/find.js` what the bar finds with them, and
`test/actions.js` what is copied and opened.

`test/ocr-bench.js` measures how well the screen is read: it renders three
made-up screens in headless Chromium, at scale 1 and 2, has `wl-find read`
read them, and counts the words and URLs read right:

```sh
nix shell .#default nixpkgs#chromium -c node test/ocr-bench.js
```

`test/ocr.js` is the test of that reading: a small screen, kept as
`test/ocr-fixture.ppm.gz`, whose every line must come out as written, each
word where the browser drew it. `nix flake check` runs it, and the tests of
the reader's own parts (`ocr/test.cc`) as it builds the reader.

```sh
nix shell .#default.ocr -c node test/ocr.js
```

## Every output

`wl-find --all-outputs` (`-a`) searches every output at once, with the bar on
the focused one. All are captured at once, and read one after another, the
focused one first, so its matches come as soon as with one output.

```lua
-- Hyprland, hyprland.lua
hl.bind("SUPER + SHIFT + slash", hl.dsp.exec_cmd("wl-find --all-outputs"))
```

Tab goes through the matches an output at a time. Hints show on one output
only, so when the matches are on several, Enter asks you to pick one with Tab,
or to type more until they are on one.

## How it works

The text comes from OCR. When you press the key, grim captures the output (each
of them, with [`--all-outputs`](#every-output)) and
`wl-find-ocr` reads it with two small neural models, run by ONNX Runtime: one
finds the lines of text on the screen, the other reads each line off the
screen's own pixels. Every core reads at once. A line is cut into pieces of a
few words, each read with a little of its neighbours and sewn back where the
two readings agree, so that a long line does not keep the rest waiting; on a
processor with fast and slow cores, the long pieces go to the fast ones. The
bar shows matches from the lines already read. A 3840x2400 screen full of
text is read in about 0.6 s on a 24-core laptop on mains power, and slower on
battery with the processor held back.

A recogniser sees every line at one height, so it is unsure of what only size
or a detail tells apart. wl-find settles those from the pixels of each
letter:

- a letter that is its own capital at another size (c, o, s, u, v, w, x, z):
  as tall as the capitals it is the capital, and as tall as the small letters
  the small one;
- in the monospaced fonts of terminals and editors, a capital O and a zero: a
  programming font puts a dot or a slash in its zero, so `Nix0S` is `NixOS`;
- an l, a 1 and a capital I: in most fonts the l has a foot to the right and none
  to the left. In others it is a little taller than the I, and may be told from
  the 1 by what the recogniser would have read next;
- a backtick, which is read as an apostrophe or not at all, a `|`, which is
  read as an I, a dot that was passed over, and underscores side by side, which
  are read as one: `__init__` is as many as its strokes are long;
- `->`, `!=` and others that a programming font draws as one sign;
- spaces that were passed over beside a mark, and in a monospaced font any space:
  there is one where a cell is empty, and none where none is;
- a dot or an underscore read where there is no ink, which is none.

To see what wl-find reads off a screen, take a picture of it and read that:

```sh
grim -t ppm shot.ppm
wl-find read shot.ppm --scale 2   # your output's scale
```

It prints the text a line of the screen to a line, as the bar searches it, or
with `--json` the words and their boxes, as the bar gets them.

The bar is a [Quickshell](https://quickshell.org) config that stays loaded
between finds, and is opened through a socket. It takes what you type at once,
and shows itself once the screen is captured, a little over 0.1 s after the key
press, so that it hides none of the text.

## Try it

```sh
nix run github:Danielhp95/wl-find
```

The first run starts the bar, which takes about half a second, and the bar
then stays loaded. `--output NAME` searches that output instead of the
focused one.

## Install

With Home Manager, the module installs wl-find and runs the bar as a user
service (`wl-find-bar.service`), so it is loaded before the first find:

```nix
# flake.nix
inputs.wl-find.url = "github:Danielhp95/wl-find";

# a Home Manager module
imports = [ inputs.wl-find.homeManagerModules.default ];
programs.wl-find.enable = true;
```

Otherwise, install the package (`packages.<system>.default`) any way you like.
Without the service, wl-find starts the bar on first use.

Then bind a key to `wl-find`:

```lua
-- Hyprland, hyprland.lua
hl.bind("SUPER + slash", hl.dsp.exec_cmd("wl-find"))
```

```ini
# Hyprland, hyprland.conf
bind = SUPER, slash, exec, wl-find

# sway
bindsym $mod+slash exec wl-find
```

```kdl
// niri
binds {
    Mod+Slash { spawn "wl-find"; }
}
```

On COSMIC, add a custom shortcut that runs `wl-find` in Settings → Keyboard →
Keyboard shortcuts.

## COSMIC

COSMIC has no wlroots virtual pointer, so wl-find clicks through the
RemoteDesktop portal instead. The first click asks you to allow remote
control. Choose "Always allow" and later clicks go through without asking.
The portal's restore token is kept in `~/.local/state/wl-find`.

wl-kbptr needs the virtual pointer too, so COSMIC gets no hints to click with.
If you press Enter while there are several matches, the bar stays open and asks
you to pick one with Tab, or to type more until one is left. Copying (Ctrl+Y, `--copy`) uses wl-kbptr's
`--only-print`, which moves no pointer, so it does get hints.

## Restyle

The bar's colours and font are package arguments:

```nix
programs.wl-find.package = inputs.wl-find.packages.${system}.default.override {
  font = "JetBrains Mono";
  colors = {
    accent = "#7aa2f7"; # the "/" and the outlines
    bg = "#1a1b26";
  };
};
```

The colour slots are `dim`, `bg`, `border`, `accent`, `accentDim` (the text
selection), `fg`, `fgDim` and `error`. Each takes `#RRGGBB`, or `#AARRGGBB`
with the alpha first, as QML reads it. `dim` defaults to wl-kbptr's own shade,
so the screen does not change shade when the hints take over. If you set
wl-kbptr's `unselectable_bg_color`, set `dim` to match it.

## Animations

The bar, the dim and the cheat sheet are layer surfaces, with namespaces
`wl-find-bar`, `wl-find` and `wl-find-cheatsheet`. If your compositor animates layers, they fade in and out. On
Hyprland, this rule shows and hides them at once:

```lua
hl.layer_rule({ name = "wl-find-no-anim", match = { namespace = "^wl-find" }, no_anim = true })
```

## Requirements

wl-find uses no compositor's IPC, only these Wayland protocols:

- layer-shell, for the bar and the dim;
- xdg-output, to find each output's place and size;
- wlr-screencopy or ext-image-copy-capture, for grim;
- viewporter, to hide the pointer while grim captures: a compositor that draws
  the pointer in software draws it into captures too;
- wlr-virtual-pointer, to click and for wl-kbptr's hints. Without it, the
  RemoteDesktop portal clicks instead, through libei;
- wlr-data-control or ext-data-control, for wl-copy, to copy with Ctrl+Y.

GNOME has no layer-shell, so wl-find cannot run there.

The package ships the two models (22 MiB), ONNX Runtime's library alone, and a
Quickshell built with just the features the bar uses, so its closure is about
950 MiB. Most of that is Qt.

Small text on a scale-1 output is read less reliably than on a HiDPI one.
Some characters look too much alike to be told apart everywhere: `l` and `I`
in some interface fonts, and `1` and `l` in some monospaced ones, so `l1_loss`
may come out `11_loss`.

Everything else comes with the package: Quickshell, grim, wl-kbptr,
wl-clipboard, `wl-find-ocr`, which reads the screen, and `wl-find-helper`, a
small C program that finds the outputs and clicks. Ctrl+O is the exception:
it runs the `xdg-open` of your session, which every desktop has. The one
xdg-utils ships would add some 200 MiB to the closure.

## Languages

The models are PaddleOCR's (Apache 2.0), as
[RapidOCR](https://github.com/RapidAI/RapidOCR) publishes them for ONNX
Runtime: PP-OCRv6's smallest detector, and the middle one of its three
recognisers, which reads the languages of Europe that are written in Latin
letters, and Chinese and Japanese. Other scripts need another recogniser, which
is a package argument. For Cyrillic:

```nix
programs.wl-find.package = inputs.wl-find.packages.${system}.default.override {
  recogniser = pkgs.fetchurl {
    url = "https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5/rec/cyrillic_PP-OCRv5_rec_mobile.onnx";
    hash = "sha256-kPdhtL/M4MjFYcDLXIh7CXHT7AHDIWS99zdKNbCYJxE=";
  };
};
```

Any recogniser RapidOCR publishes as ONNX will do: it carries the list of its
characters with it. `detector` is the other model, the same way.
