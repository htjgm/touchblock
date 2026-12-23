# TouchBlock

Made this to fix the ghost touch problem on my Surface Pro 8. It ignores touch in ONE area of the screen that you choose.


**Warning:** untested on devices other than the Surface Pro 8 with below firmware/driver version:

- Surface Touch Pen Processor driver **15.30.139.0**

- Surface touch firmware package **1.949.137.0**

The right-click menu shows these next to the versions you have installed. If they differ, check that the area is still blocked.

## How it works

- **Driver mode** (Surface Pro 8 only): a small user-mode driver erases the area from the touch sensor's data before Windows looks for fingers, so the pointer can't jump. It keeps blocking when the app is closed since the driver and the GUI are not attached to each other.
- **Software mode:** a nearly invisible always-on-top window covers the area and swallows touch. It lets the mouse through. Used when the driver isn't installed or running.

The tray icon is yellow when on, grey when off, and red when more than 30 touch signals are blocked within 3 seconds.

## Known limits

- **Driver mode:** blocks in steps of about 42 pixels, and at most a quarter of the screen. The driver isn't signed by Microsoft, so installing it adds a certificate made on your PC to the trusted ones. It starts with the area set to my own ghost touch spot, at the top left.
- **Software mode:** a touch gets through if it comes within about 0.4 s of mouse movement in the area, slides in from outside, or was already down when blocking started. The pointer can still jump.
