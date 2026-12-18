# The PowerToys API

Version 1. The functions are documented in [`lib/powertoys.h`](lib/powertoys.h).

## A toy

A toy is a directory in `toys/`, added with `add_toy()` in `CMakeLists.txt`. Its name is the toy's
ID: lowercase letters, digits and dashes. Once built it holds:

- `toy.so`, which exports `wintc_powertoy_get()`
- `toy.ini`, see below
- any other files the toy uses, without subdirectories

```ini
[PowerToy]
Name=Calendar
Description=Click the taskbar clock to open a month calendar.
Version=0.1.0
Icon=calendar
Program=taskband
ApiVersion=1
```

Resources (CSS, `.ui` files) can be built into the toy with `RESOURCES`, listed in the toy's
`res/resources.xml`.

`Program` is the program the toy runs in. Only `taskband` (the taskbar) exists so far.

`wintc_powertoy_get()` returns a `WinTCPtToy` with two functions:

- `enable(ctx, error)` starts the toy. Return `FALSE` and set `error` if it can't work here.
- `disable(ctx)` must undo everything `enable()` did. Hooks made through `ctx` are undone for you.

A toy can be enabled and disabled many times while the taskbar runs. Its library is never
unloaded, so a new version needs a taskbar restart.

## Where things are

- Toys that come with PowerToys: `<libdir>/wintc/powertoys/<id>/`
- Installed toys: `~/.local/share/wintc/powertoys/<id>/`
- What is turned on: `~/.config/wintc/powertoys.ini`
- Which toy is being loaded, to detect crashes: `~/.cache/wintc/powertoys-loading-<program>`

Installed toys are updated to the version that comes with PowerToys when the taskbar starts.

## What we use from xfce-winxp-tc

A change to any of these can break PowerToys:

- **Toolbar loading**: the taskbar loads `host/powertoys.desktop` from `share/wintc/toolbar` and
  calls `wintc_shext_init()` in `<libdir>/wintc/toolbar/libwintc-toolbar-powertoys.so`, passing
  its window. We don't add a toolbar, so it logs a harmless warning.
- **Taskbar contents**: they must exist once the taskbar window's `map-event` has been handled.
- **Style classes**: the clock is the widget with the class `clock` inside `wintc-systray`.
- **The notification area**: the `GtkBox` with the class `wintc-systray`. Tray widgets are added
  at its start.
- **D-Bus**: `wintc-powertoys --search` activates the `toggle-search` action through
  `org.gtk.Actions` on `uk.co.oddmatics.wintc.taskband`, object
  `/uk/co/oddmatics/wintc/taskband/window/1`.
- **Taskbar actions**: the right-click menu's Task Manager item activates the window action
  `taskmgr`. A toy that adds an action with the same name replaces it, and the taskbar's own is
  put back when the toy is turned off.
- **wintc-shelldpa**: `wintc_dpa_create_popup()`, `wintc_dpa_show_popup()` and
  `wintc_get_display_protocol_in_use()`.
- **Search** also uses wintc-comgtk, wintc-exec, wintc-registry and wintc-shlang, the
  `quick-launch` profile folder, and the `PinnedItems` value in
  `HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\StartPage` (Start menu pins, which
  only Service Pack 1 has; elsewhere "Pin to Start menu" saves a pin nothing shows).
