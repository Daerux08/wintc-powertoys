# wintc-powertoys

Optional add-ons ("toys") for the [xfce-winxp-tc](https://github.com/rozniak/xfce-winxp-tc)
desktop, and a PowerToys window to add, turn off and remove them. It works with an unmodified
xfce-winxp-tc taskbar.

This is an unofficial, experimental project. Please report problems here, not to xfce-winxp-tc.

## Toys

- **Auto Dim**: dims the screen as it gets dark outside. It works out where the sun is for your
  time zone's city (no internet needed): full brightness in daylight, a smooth change through
  dusk and dawn, and the night brightness once it's dark. Click its icon in the notification
  area to set the daytime and night brightness. It sets the monitor's own brightness over
  DDC/CI when it can, which needs you in the `i2c` group (`sudo usermod -aG i2c $USER`, then
  log off and on); otherwise it dims the picture. If you change the brightness with the
  monitor's buttons, it's left alone until the next dusk or dawn. To use another place than
  your time zone's city, add `Latitude=` and `Longitude=` to `[AutoDim]` in
  `~/.config/wintc/autodim.ini`. It does nothing in remote (xrdp) sessions.
- **Calendar**: click the taskbar clock to open a month calendar.
- **Language Indicator**: shows the keyboard layout in use (EN, BG...) in the notification area;
  click it to switch layouts.
- **Mail Alert**: pings you when an email arrives in Gmail, with a sound and a balloon that stays
  until you click it. It pings again every 5 minutes until you read the mail or go to Gmail;
  "Remind me in 5 min" hides the balloon until then. It also tells you if it stops working, for
  example because Google signed you out. It can tell you about your main mail and LinkedIn
  messages, only LinkedIn messages, or everything. Open **Mail Alert** from All Programs, or
  click its icon in the notification area, to sign in to one or more Google accounts, which uses
  GNOME Online Accounts. It only reads: nothing in the mailbox is changed.
- **Search**: press Windows+S, or click Search in the Start menu, to find apps, settings and files.
- **Task Manager**: a simpler task manager. Processes are grouped into Apps, Background processes
  and System, and by program within those (a browser's tabs sit under the browser). It shows
  CPU, memory, GPU (NVIDIA) and network use, and can end tasks. It opens from Task Manager in
  the taskbar's right-click menu; with the toy off, that opens the taskbar's own again. To
  open the same one with Ctrl+Shift+Esc, set that shortcut to run
  `wintc-powertoys --taskmgr`.

To open Search with Windows+S, set that shortcut to run `wintc-powertoys --search`. With the
Search toy turned off, this opens Catfish or the Xfce app finder instead.

## Using it

Open **PowerToys** from All Programs. Changes apply straight away.

- **Add** installs the toy in your home folder and turns it on. No password is needed.
- **Disable** turns it off but keeps it installed. **Enable** turns it back on.
- **Remove** turns it off and deletes its files.

If a toy crashes the taskbar while it is being turned on, it is turned off the next time the
taskbar starts. Crashes later on are not detected.

## Building

Needs CMake, a C compiler, the GTK 3 development files, and xfce-winxp-tc installed.

```
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
ctest --test-dir build
cd build && cpack
```

Install the `.deb` that `cpack` makes with `sudo apt install ./wintc-powertoys_*.deb` (apt
removes the old Search toolbar from Service Pack 1, which it replaces), then restart the taskbar.

## Writing a toy

See [API.md](API.md).

## Licence

GPL 2.0, like xfce-winxp-tc.
