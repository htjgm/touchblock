# touchblock

Made this to fix ghost touch problem on my Surface Pro.

touchblock.c   the whole program (plain Win32 C, no C runtime, about 12 KB when built)
build.cmd      builds TouchBlock.exe next to the source (needs MSVC C++ Build Tools)

How it works (short version)
- A nearly invisible always-on-top window covers the chosen rectangle and swallows touch.
- When the mouse moves over it, it becomes click-through (WS_EX_TRANSPARENT) so the mouse works; it goes back to blocking touch once the mouse is idle for ~0.4 s or leaves the area.
- The area is stored as fractions of the physical panel (native orientation), so it follows rotation and resolution changes.
- Settings: HKCU\Software\TouchBlock. Startup entry: HKCU\...\Run\TouchBlock.

Known limits: a touch within ~0.4 s of mouse movement inside the area gets through; a touch that starts outside the area and slides in, or is already down when the overlay appears, is not blocked;
pen input is not blocked.

Test-only code is behind #ifdef TBTEST and is not in the normal build.
