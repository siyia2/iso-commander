# Native line editor

`lineEditor.cpp` implements `isocmd.frontend.util.editor.lineEditor`, declared in
`modules/isocmd/frontend/util/editor/lineEditor.cppm`. It requires only the C++ standard library and Linux /
POSIX terminal APIs, exposed by `isocmd.backend.platform.posix`. Production and standalone
editor builds both use `import std;` and require GCC 15 or newer.

```cpp
std::optional<std::string> editLine(std::string_view prompt, void (*afterInitialDraw)() = nullptr);
```

If supplied, `afterInitialDraw` runs once after the first redraw and before the editor reads input.
An empty submitted line has a value; EOF returns `std::nullopt`. Application prompt controllers retain their current
bindings and guards; the editor owns the editable string, cursor and
history position for each prompt session. Global
hooks and keybindings remain UI-thread-only so existing restoration
contracts and pointer-identity tests remain applicable.

## Where to make changes

- `bindings/hotkeys.cpp` registers screen shortcuts, submits hotkey commands
  and restores pending text and the cursor across completion redraws. Its interface owns the retained input state.
- `bindings/completion.cpp` builds and displays candidates, tracks pages and
  installs completion-specific bindings. It imports `hotkeys` for
  Escape handling and startup text restoration.
- `bindings/confirmation.cpp` switches between normal and confirmation bindings.
- `../prompts/` handles pause prompts and resize callbacks.
- `../terminal/control.cpp` handles signals and terminal modes.
- `src/frontend/tui/input/editorGuards.cpp` restores editor state when a prompt scope ends.
  The folder-search guard lives with its callers in `src/frontend/tui/search/prompts.cpp`.

## Behavior

- POSIX terminal setup/restoration via RAII; the application retains its
  cancellation policy. Ordinary prompts temporarily install a SIGWINCH self-pipe
  handler only when the signal has its default disposition and is unblocked.
  Existing handlers, ignored signals and signal masks are preserved; an installed
  handler is restored on prompt exit.
- ASCII and UTF-8 code-point insertion, Backspace/Delete, Left/Right, Home/End,
  history navigation, Ctrl+g (move to the midpoint of the full input, before
  the central UTF-8 code point for odd lengths), Ctrl+u (delete from the start to the cursor), and
  Ctrl+k (delete from the cursor to the end).
  Ctrl+d returns EOF on empty input and deletes forward otherwise.
  Editing or clearing a recalled history entry and navigating away retains the
  change in memory when the prompt is submitted; the history writer omits cleared
  entries when a caller saves history. Folder history edits are persisted only by
  ImportISO and Convert2ISO searches; copy/move prompts recall paths without
  saving edits. Submitting a recalled entry directly preserves its original value.
- Fixed 256-entry single-byte dispatch and a fixed nine-entry escape-sequence
  table; ordinary UTF-8 characters are inserted directly. CSI/SS3 aliases,
  context-specific hotkeys, bracketed paste (including literal line breaks),
  and a fixed 10 ms inter-byte timeout. Unsupported terminal sequences cannot
  be registered.
- Existing history persistence, prompt renderer (ANSI styling, horizontal
  scrolling and overflow markers), live filter, completion listing pagination,
  prefill and resize callbacks are reused. Standalone editor fallback rendering
  is intentionally simpler than the application's fixed-row renderer.
  A prompt label clipped by a narrow terminal keeps its remaining style
  sequences, so the input style does not depend on the terminal width.
  Fixed-row prompt updates join the current synchronized terminal frame.
  Known state-only commands skip redisplay when both the text revision and
  cursor are unchanged; completion, custom callbacks, forced updates and
  resize repaints retain their normal redraw behavior.
- Filesystem completion uses the semicolon-separated word convention, with
  directory slash insertion and common-prefix matching. The first Tab in
  `completePrompt` can extend a common prefix and show
  the candidate list in the same attempt. Repeated Tab requests the list
  without inserting more text. Custom completion callbacks return owned
  vectors. For multiple matches, the editor derives a UTF-8-safe common
  prefix from the first and last sorted candidates and prepends it to the list.
  The display hook takes ownership of the list for resize repaints.
  Cursor-position reports defer ordinary input bytes.
- Idle hooks and terminal-size detection use `poll`. Ordinary prompts use a
  100 ms resize safety check, including when the wake pipe is unavailable, to
  recover from missed SIGWINCH notifications. Specialized resize watchers retain
  a 16 ms fallback without a wake pipe and remain event-driven with one unless
  they opt into the 100 ms safety check. USB confirmations and the verbose
  progress prompt use `editWithResizePipe()` to borrow their existing resize
  descriptor. The editor polls it alongside stdin and restores the previous
  hooks on exit. Only the verbose prompt opts into the safety check of
  these two callers.
- The USB mapping prompt uses a separate 100 ms event hook to check device
  and mount notifications on the editor thread. It restores the previous
  hook before entering confirmation or showing validation errors.

## Scope and limitations

This targets ISO Commander's prompt behavior rather than general-purpose shell editing.
Emacs-style movement/history aliases, word movement/deletion, text selection,
undo, yank, character transposition, Vi editing mode, keyboard macros,
custom user keymaps and complete terminal-emulator compatibility are not provided.
Completion uses the application’s fixed semicolon separator; output goes to
stdout. UTF-8 movement is code-point-based rather than a full Unicode grapheme-cluster editor. The
existing process signal policy is unchanged; forced termination that bypasses
C++ unwinding is not covered by the terminal RAII guarantee. Application-specific
completion, filtering and resize behavior must be validated with the full
existing integration suite on the supported GCC toolchain.

## Build policy

The editor implementation, including the instrumented PTY variant, uses the
same optimization and LTO flags as the rest of the application in each build
configuration. Directory completion uses `std::filesystem::directory_iterator` with nonthrowing error-code handling. Explicit `..` completion is retained, since standard directory iterators omit dot entries. The native `stat` check still handles directory/symlink completion through the platform module.

## Validation

Run `sh tests/nativeEditor/run.sh` for independent PTY tests, then
`make test-unit` and `make test-integration` on GCC 15 or newer. The standalone
suite also runs as part of the integration target. For sanitizers, use the
existing `SANITIZE` Makefile setting or pass compiler flags via `CXXFLAGS` to
the standalone script.
