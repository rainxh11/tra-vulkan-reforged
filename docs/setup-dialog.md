# Clay setup dialog

Open `output/release/setup_launcher.exe`, or run `output/release/tra.exe -setup`. The launcher starts only the adjacent `tra.exe` with `-setup`, uses that folder as its working directory, and exits immediately. It includes an asInvoker manifest to avoid installer elevation prompts. The entire visible client area uses Clay layout and custom GDI+ rendering, including tabs, dropdown menus, sliders, switches, numeric editors, scrolling, and action buttons. The OS supplies the title bar. The embedded `logo.png` fills the left side at its original aspect ratio after its existing black padding is excluded at draw time.

Display Settings retains the game's adapter enumeration, dependent resolution/refresh lists, visual effects, defaults, and portable settings backend. Original dialog controls remain hidden as the display model; they do not draw or receive tab focus. Advanced exposes the supported settings in `user_data/tweaks.toml`, `geometry.toml`, and `dxvk.conf`.

Changes remain drafts until Save settings. Reset tab resets the current display page or selected Advanced file. Cancel and window close discard drafts. Numeric ranges are validated on Save; an inline error leaves Cancel available. Changed files are prepared before replacement. Unknown settings and comments are preserved. External changes to a file being saved cause a conflict instead of overwriting the editor's work. Advanced settings take effect after restarting the game.

Use Tab/Shift+Tab to move focus, Space/Enter to activate, arrow keys for sliders and dropdowns, and Escape to close a dropdown or cancel. Numeric editors support Ctrl+A/C/X/V. Scroll long Advanced pages with the wheel, scrollbar, or keyboard focus.

## Sources and build

- `tools/tra_setup.hpp`: Clay layout, widgets, GDI+ renderer, input, and original display backend bridge.
- `tools/tra_setup_config.hpp`: settings schema, draft values, validation, comment-preserving updates, and conflict checks.
- `tools/tra.manifest`: common controls v6, system DPI awareness, asInvoker, Windows compatibility, and long paths.
- `tools/modernize_setup.py`: embeds the manifest and PNG in a `.traUI` resource section, retaining original game sections byte for byte. Repeating it replaces only the existing final `.traUI` section.
- `tools/vendor/clay`: Clay header and zlib license, pinned at `e6cc36941ab2af5d81107617039d6f527a1c660b` from https://github.com/nicbarker/clay.

Build from the repository root with Visual Studio Build Tools and clang-cl available:

```powershell
cmd /c tools\build_setup_port.cmd
python tools/modernize_setup.py output/release/tra.exe analysis/.toolchain/setup-tra.exe
```

The DLL is `analysis/.toolchain/setup-tra_port.dll`. Install it as `tra_port.dll` alongside the resource-updated `tra.exe`; retain the other release assets and settings. Clay is compiled into the existing portable DLL and adds no runtime DLL dependency. The setup hook is installed only for the exact `-setup` argument. The executable remains the existing x86 game.

## Verification

```powershell
python tools/verify_setup.py --game output/release --evidence analysis/setup-dialog
```

The harness uses real mouse and keyboard window messages, reads the original display model for combo/slider acceptance, verifies all original controls are hidden, and tests all 22 Advanced controls, saved-value reload, Cancel, reset drafts and saved defaults, mouse dropdown selection, scrollbar dragging, invalid numbers, unknown keys/comments, external edits, manifest, and embedded artwork. It restores the four tested settings files byte for byte and stops its setup processes in `finally`. Screenshots and the result JSON are retained under `analysis/setup-dialog/`.

Build the standalone launcher with `cmd /c tools\build_setup_launcher.cmd` from the repository root. Its source is `tools/setup_launcher.cpp`; the output is `output/release/setup_launcher.exe`.
