# Plainroot Terminal

Plainroot Terminal opens one window into the current user's account shell.
It starts the shell interactively in the account's home directory. Typing
`exit` closes the window. The view follows the desktop theme and adjusts the
PTY size when the window changes size. The slim header provides Close and
offers a floating-mode toggle when Hyprland window controls are available.
The text and image viewport fills the rest of the window. When you switch
back to Terminal, the viewport regains keyboard focus so typing and pasting
continue in the shell.

When desktop accessibility is enabled, screen readers can inspect the text in
the visible viewport. Shift+Page Up and Shift+Page Down also change the output
available to the reader. Text concealed by terminal styling or input with
echo disabled is excluded.

The first implementation uses libghostty-vt for the terminal state, Unicode
graphemes, scrollback, and direct Kitty graphics. Plainroot renders the
terminal cells and images. The pointer wheel scrolls back, Shift+Page Up and
Shift+Page Down move one page at a time, and typing returns to the live
viewport. Drag across text and press Ctrl+Shift+C to copy the selection as
plain text (up to 1 MiB), or press Ctrl+Shift+V to paste. Images use direct PNG, RGB,
or RGBA payloads with bounded storage. The terminal uses fixed cell
coordinates in every interface locale. Semantic theme colors supply the
default foreground and background. ANSI and explicit terminal colors retain
their own values, and the terminal honors the selected cursor shape.
The focused terminal forwards F1 through F12 and Insert to the PTY,
including modifier combinations allowed by the compositor.

Ctrl+Plus and Ctrl+Minus change the text size and update the PTY grid.
Ctrl+0 restores the launch size. Set a launch override with `--font-size`
(8–32 logical pixels) or `--font-family`. The default family comes from the
system monospace font match.

## Build from Plainroot Desktop Consumers

The native executable needs libghostty-vt 1.0.2 or newer. Meson prefers the
shared library through `libghostty-vt.pc` and also accepts a static-only
installation through `libghostty-vt-static.pc`. For a workspace-local build,
follow the [libghostty-vt source
instructions](https://lib.ghostty.org/vt/installing.html#build-from-source)
and install it into the Consumers workspace's `build/terminal-deps` directory,
or set `PLAINROOT_TERMINAL_BACKEND_PREFIX` to another development prefix.
Consumers discovers the package in `lib/pkgconfig` under that prefix.

Run these commands at the Consumers root:

```sh
just run-terminal
just --set locale ar run-terminal
just --set locale en run-terminal --font-size 18 --font-family 'DejaVu Sans Mono'
just test-project plainroot-terminal
```

The standalone Meson project accepts `-Dterminal=enabled` to require the
backend. With the default `auto` option, a build without the backend still
provides the PTY lifecycle test. With the backend, the build also tests
Unicode, image decoding and placement, and scrollback.
