TouchBlock - source
===================
touchblock.c   the tray program (plain Win32 C, no C runtime)
build.cmd      builds TouchBlock.exe next to the source (needs MSVC C++ Build Tools)
driver\        the touch driver (UMDF 2, needs the Windows Driver Kit)
  heatfilter.h   finds the heat map in a touch report and blanks the area; heat_test.c tests it on a recording
  touchfilter.c  the driver around it

Driver block
- Erases the area in the touch sensor's heat map before Windows looks for fingers, so the pointer cannot jump.
- Works in whole sensor cells of about 42 x 42 pixels, on the touch screen only, at most a quarter of it.
- Settings: HKLM\SOFTWARE\TouchBlock\Driver (Enabled, X0, Y0, X1, Y1). Counters: its Stats subkey.
- Keeps blocking when the tray program is closed.

Efficiency mode (Experimental), driver block only
- Holds back reports that tell Windows nothing new. The rules and their limits are above HoldBack() in heatfilter.h, and
  hold_test.c checks them with a made-up ghost touch over recorded fingers.
- Setting: Efficiency (0 or 1) next to the area. Reinstalling the driver sets it back to normal. If the driver dies in
  this mode it switches itself back too. Stats: Held, and Rest, Step, Other for the last report.

Software block
- A nearly invisible always-on-top window covers the area and swallows touch. Used when chosen, or by itself while the
  driver is missing or not running.
- Known limits: a touch within ~0.4 s of mouse movement inside the area gets through; a touch that slides in from
  outside is not blocked; the pointer can still jump.

Both
- The tray icon is yellow when on and grey when off. It turns red when more than 30 touch signals are blocked within
  3 seconds, until 5 seconds after that stops. A finger held down sends about 100 signals a second.
- Ctrl+Alt+B turns blocking on and goes back to Normal mode, closing Set area or the Efficiency trial if open. It never
  turns anything off. Works while the tray program runs, and not if another program already uses the key.
- The area is stored as fractions of the physical panel, so it follows rotation and resolution changes.
- The menu runs its administrator scripts only from Program Files\TouchBlock\driver.
- Settings: HKCU\Software\TouchBlock. Startup entry: "TouchBlock" in the current user's Run key.

Surface touch driver versions
- The menu compares the Surface packages the driver was made for (DESIGNED_DRIVER and DESIGNED_FIRMWARE near the top of
  touchblock.c) with the installed ones: Surface Touch Pen Processor, and the Surface touch firmware package.
- DIFFERENT does not mean broken. Turn blocking on and touch the area: if it still reacts, the touch data format has
  changed and driver\heatfilter.h needs an update. If it is dead, just update the two numbers and rebuild.

Set area
- Works with the mouse, a pen or a finger. Fingers that start inside the current area are ignored, so a ghost touch
  cannot interfere.

Test-only code is behind #ifdef TBTEST and is not in the normal build.
