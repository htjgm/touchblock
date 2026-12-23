# touchblock

Made this to fix the ghost touch problem on my Surface Pro 8. It ignores touch in one area of the screen that you choose.

**Warning:** untested on devices other than the Surface Pro 8.

Made for and tested with:

- Surface Touch Pen Processor driver **15.30.139.0**
- Surface touch firmware package **1.949.137.0**

The right-click menu shows these next to the versions you have installed. If they differ, check that the area is still blocked.

## How it works

- **Driver mode** (Surface Pro 8 only): a small user-mode driver erases the area from the touch sensor's data before Windows looks for fingers, so the pointer can't jump. It keeps blocking when the app is closed.
  - **Normal mode** (default) passes every sensor picture on to Windows.
  - **Efficiency mode (Experimental)** holds back pictures that tell Windows nothing new, but only while a ghost touch is being blocked. It starts with a 30-second trial and goes back to normal unless you confirm that touch works.
- **Software mode:** a nearly invisible always-on-top window covers the area and swallows touch. It lets the mouse through. Used when the driver isn't installed or running.

The tray icon is yellow when on, grey when off, and red when more than 30 touch signals are blocked within 3 seconds.

**Ctrl+Alt+B** turns blocking on from the keyboard, for when a ghost touch makes the screen and trackpad unusable. It never turns blocking off, and it switches back to normal mode. It works while the app is running.

## Known limits

- **Driver mode:** blocks in steps of about 42 pixels, and at most a quarter of the screen. The driver isn't signed by Microsoft, so installing it adds a certificate made on your PC to the trusted ones. It starts with the area set to my own ghost touch spot, at the top left.
- **Software mode:** a touch gets through if it comes within about 0.4 s of mouse movement in the area, slides in from outside, or was already down when blocking started. The pointer can still jump.

## Files

- `touchblock.c`: the tray app (plain Win32 C, about 23 KB when built)
- `driver\`: the driver, its source and its scripts
