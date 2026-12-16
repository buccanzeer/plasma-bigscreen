<!--
- SPDX-FileCopyrightText: None
- SPDX-License-Identifier: CC0-1.0
-->

# Plasma Bigscreen

This repository contains shell components for Plasma Bigscreen.

* Project page: [plasma-bigscreen.org](https://plasma-bigscreen.org)
* Repository: [invent.kde.org/plasma/plasma-bigscreen](https://invent.kde.org/plasma/plasma-bigscreen)
* Documentation: [plasma-bigscreen.org/docs](https://plasma-bigscreen.org/docs/)
* Wiki: [userbase.kde.org/Plasma_Bigscreen](https://userbase.kde.org/Plasma_Bigscreen)
* Development channel: [matrix.to/#/#plasma-bigscreen:kde.org](https://matrix.to/#/#plasma-bigscreen:kde.org)

Plasma Bigscreen is a user-friendly, open-source, Wayland desktop environment designed for devices like HTPCs and SBCs connected to TVs and projectors. It provides an intuitive experience that allows for easy navigation from a distance using remote controls. Discover an engaging environment that adapts to your preferences, offering the safety and privacy protection that come with free and open source software!

<img src="lookandfeel/contents/splash/images/logo-big.svg" width=100px/>

### Locations

* [components](components) - Shell components & controls libraries
* [containments](containments) - Shell components (homescreen)
* [envmanager](envmanager) - Utility that sets Plasma configuration
* [inputhandler](inputhandler) - Daemon that interprets controllers and TV remotes as keyboard input
* [kcms](kcms) - Settings modules
* [lookandfeel](lookandfeel/contents) - Plasma look-and-feel package
* [settingsapp](settingsapp) - The standalone settings application
* [shell](shell) - Plasma shell package, provides implementations for applet and containment configuration dialogs
* [uvcviewer](uvcviewer) - Standalone application to view camera input, paired with a UVC adapter it can view input from other devices (ex. consoles)
* [webapp-viewer](webapp-viewer) - Application to view webapps added from the settings

<img src="/screenshots/homescreen.png" width=500px/>

### CEC and controller support

The `plasma-bigscreen-inputhandler` utility daemon handles CEC and game controller support. You can manually run it with:

```bash
PLASMA_PLATFORM=mediacenter plasma-bigscreen-inputhandler
```

For CEC support, ensure that your user has permission to access the device:

```bash
usermod -aG input $USER
```

If that doesn't work, the [udev rule](https://invent.kde.org/plasma/plasma-bigscreen/-/blob/master/inputhandler/40-uinput.rules) might not be working. Try this broader permission:

```bash
ls -l /dev/ttyACM* # Find the group the cec device belongs to

usermod -aG dialout $USER # Replace dialout with the group that the cec device belongs to
```

If CEC address detection fails, you can force the HDMI input used on the TV in
`~/.config/plasma-bigscreen-inputhandlerrc`. For example:

```ini
[CEC]
HDMIPort=2 # Default: 0 for automatic detection
```

#### Background controller applications

Some apps keep the controller open after you switch away. In **Settings → Input → Input suppression**, leave automatic suppression on, choose an application and enable **Ignore this application in the background**. Turn the switch off to remove the exception. An app that still acts on background input may respond at the same time as the desktop.

On Plasma Wayland, navigation resumes only when every detected reader qualifies for an exception. A focused app, a focused game launched by the reader, or uncertain window identity keeps navigation suppressed. If no application is active, navigation also resumes when every reported window is minimized. Manual suppression and the Home overlay retain their existing precedence. When a helper owns the window, Bigscreen first checks the reader against the desktop entry's resolved executable and launch arguments as expanded without files or URLs. This command check requires every expanded argument to be an absolute path, because the current directory cannot establish where a relative command started. If the entry declares a working directory, the reader's current directory must agree with it. Bare commands resolve through the handler's PATH. Conflicting desktop IDs leave attribution unresolved.

For a launcher that starts a different executable, Bigscreen can also check the launch recorded by the systemd user manager. The controller reader and its helper must belong to the same active transient application service or scope, and the unit's source must match the installed desktop file. Launching an application from Bigscreen can provide this information when the session uses systemd application units.

A service's main process can qualify directly. For a child of a bootstrap process or a scope member, Bigscreen also checks the application's PID file and open named pipe. It recognizes the layout `~/.<desktop-id>/<desktop-id>.pid` and `~/.<desktop-id>/<desktop-id>.pipe`, as used by packaged Steam. An application launched another way, or a game sharing the launcher's service, may lack this evidence. Bigscreen keeps navigation suppressed when it cannot verify every reader.

The picker lists apps seen using a controller and apps with saved exceptions. **Show all apps** expands the list. The handler saves observed desktop IDs in `ObservedControllerApplications` and exceptions in `FocusAwareApplications` under `[General]` in `plasma-bigscreen-inputhandlerrc`. Observing an app never enables an exception.

Choose **Clear application history** to remove saved observations and keep your exceptions, including exceptions for uninstalled apps. Focus changes and temporary gaps in window information do not re-add an app while the same reader keeps the device open. It can reappear when it is identified using a controller again, for example after reopening the device, reconnecting a controller, or restarting the input handler. A confirmed change of application identity can also produce a new observation.

### Test on a development machine

It is recommended to use `kde-builder` to build this from source.
See [this wiki page](https://invent.kde.org/plasma/plasma-bigscreen/-/wikis/Building-and-Testing-Locally) in order to set it up.

<details>
<summary><b>Click here to see dependencies</b></summary>

### KDE Plasma Dependencies

- [Plasma Nano](https://invent.kde.org/plasma/plasma-nano)
- [Plasma NM](https://invent.kde.org/plasma/plasma-nm)
- [Plasma PA](https://invent.kde.org/plasma/plasma-pa)
- [Milou](https://invent.kde.org/plasma/milou)
- [KScreen](https://invent.kde.org/plasma/libkscreen)
- [KWin](https://invent.kde.org/plasma/kwin)

### KDE Frameworks Dependencies

- Activities
- ActivitiesStats
- Plasma
- I18n
- [Kirigami](https://invent.kde.org/frameworks/kirigami)
- KCMUtils
- GlobalAccel
- Notifications
- PlasmaQuick
- KIO
- KService
- Wayland
- WindowSystem
- [KDE Connect](https://invent.kde.org/network/kdeconnect-kde)
- SVG

### Other dependencies

- Plasma Wayland Protocols, wayland-scanner and Qt Wayland Scanner Tools
- QCoro
- SDL (for game controller support)
- libcec (optional: for TV Controller support)

</details>

To start the Bigscreen homescreen in a window, you can use the following script:

```bash
#/bin/bash

# Environment variables
export QT_ENABLE_GLYPH_CACHE_WORKAROUND=1
export PLASMA_INTEGRATION_USE_PORTAL=1
export PLASMA_PLATFORM=mediacenter
export QT_FILE_SELECTORS=mediacenter
export PLASMA_DEFAULT_SHELL=org.kde.plasma.bigscreen

# Set ~/.config/plasma-bigscreen/... as location for default bigscreen configs (i.e. envmanager generated)
export XDG_CONFIG_DIRS="$HOME/.config/plasma-bigscreen:/etc/xdg:$XDG_CONFIG_DIRS"

# ensure that we have our environment settings set properly prior to the shell being loaded (otherwise there is a race condition with autostart)
QT_QPA_PLATFORM=offscreen plasma-bigscreen-envmanager --apply-settings

export PLASMA_DEFAULT_SHELL=org.kde.plasma.bigscreen
dbus-run-session kwin_wayland "plasmashell -p org.kde.plasma.bigscreen"
```

<br/>

<img src="https://invent.kde.org/plasma/plasma-bigscreen/-/wikis/uploads/92914bdc119ad89fb0436c1ad59e1375/image.png" width=300px>
