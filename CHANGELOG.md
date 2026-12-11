# Changelog

## Unreleased

- Forward F1 through F12 and Insert to the shell, including modifier combinations.
- Give screen readers the visible terminal text bounds so Flat Review can
  follow the displayed lines when keyboard scrollback changes the viewport.
- Expose the rendered terminal viewport and caret to screen readers, including
  visible scrollback reached by keyboard or pointer.
- Restore keyboard focus to the terminal viewport when returning from another
  window so typing and clipboard paste work immediately.
