# wintc-powertoys

Optional add-ons ("toys") for the [xfce-winxp-tc](https://github.com/rozniak/xfce-winxp-tc)
desktop, and a PowerToys window to add, turn off and remove them. It works with an unmodified
xfce-winxp-tc taskbar.

This is an unofficial, experimental project. Please report problems here, not to xfce-winxp-tc.

## Toys

- **Calendar**: click the taskbar clock to open a month calendar.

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

Install the `.deb` that `cpack` makes, then restart the taskbar.

## Writing a toy

See [API.md](API.md).

## Licence

GPL 2.0, like xfce-winxp-tc.
