# Mycaf
A small command to keep your GNOME/Wayland session awake.

`Mycaf` is a tiny replacement for `Caffeine` and `Caffeine Indicator`, which can still be installed
on recent GNOME/Mutter/Wayland systems (e.g. Ubuntu 26) but apparently no longer have any effect.  
`Mycaf` prevents the screen from blanking and the system from auto-suspending while it is "on", and
also disables the auto-lock screen for the duration. When "off", everything returns to its previous
state.

`Mycaf` is non-blocking. Each invocation changes the state and exits immediately. The next
invocation changes the state again.

Under the hood, `mycaf` uses `gnome-session-inhibit` to register an idle/suspend inhibit with the
GNOME `SessionManager` over `D-Bus`. This is the same mechanism that media players and GNOME
itself honor, and it is the reliable way to keep a modern GNOME/Wayland session awake.
Additionally, `mycaf` toggles `org.gnome.desktop.screensaver lock-enabled` to suppress the lock
screen, restoring the previous value on "off".

After installation, call `mycaf [<command>]` to change or inspect the state. See below for further
information.

The project has following structure:
```
.
├── README.md       You are here now.
├── LICENSE         License file.
├── Makefile        Meson wrapper for building `mycaf`.
├── meson.build     Meson build definition.
├── mycaf.c         Source for the `mycaf` command.
├── setup.sh        Builds and installs the `mycaf` command.
└── uninstall.sh    Removes the `mycaf` command from your environment.
```


## Prerequisites
`mycaf` needs a GNOME session that ships `gnome-session-inhibit` (from the package
`gnome-session-bin`). `mycaf` targets GNOME on Wayland but works the same on Xorg.

Building `mycaf` requires `cc` (or `gcc`), `make`, `meson`, `pkg-config`, `wayland-scanner`, and
the development headers for `wayland-client`, `wayland-protocols`, and `cairo` (on Debian/Ubuntu:
`meson`, `libwayland-dev`, `wayland-protocols`, `libcairo2-dev`). The resulting binary links
against `libwayland-client` and `libcairo`.


## Installation
Execute the script `setup.sh`:
```bash
bash setup.sh
```
This builds `mycaf` via `make` and copies the resulting binary into the directory
`/usr/local/bin`.

To verify, run:
```bash
mycaf status
```


## Deinstallation
To uninstall, call:
```bash
bash uninstall.sh
```
This deletes the binary from the directory `/usr/local/bin`.

You may also delete the `git` repository.


## Usage
Calling the `mycaf` command has the general form: `mycaf [<command>]`.

The available commands are:
- `mycaf on` - keep the session awake; disable auto-lock; print `on`.
- `mycaf off` - release the inhibit; restore the previous lock setting; print `off`.
- `mycaf toggle` - flip between `on` and `off`; print the resulting state.
- `mycaf status` - print `on` or `off`.
- `mycaf [toggle] --flash|-F` - toggle and briefly show a small colored square on
  the screen: green for `on`, red for `off`.

Calling `mycaf` with no argument is equivalent to `mycaf toggle`.

Each command prints its resulting state on a single line. There is no other output on success;
errors are written to `stderr`.

`mycaf` is idempotent: calling `mycaf on` while already on, or `mycaf off` while already off, is
safe and simply prints the current state.

### Examples
```bash
mycaf status   # off
mycaf          # on
mycaf status   # on
mycaf off      # off
```

### Runtime State
`Mycaf` keeps two tiny state files under `${XDG_RUNTIME_DIR:-/tmp}`:
- `mycaf.pid` - the PID of the detached `gnome-session-inhibit` process that holds the inhibit.
- `mycaf.lock-enabled` - the previous value of `org.gnome.desktop.screensaver lock-enabled`,
  used to restore the setting on `mycaf off`.

Both files are removed on `mycaf off`. Since `XDG_RUNTIME_DIR` is wiped on logout, `mycaf` is
automatically "off" after a new login.


### Visual Feedback
With the `--flash` flag, `mycaf` shows a small colored square on the screen briefly after the
state change: green (`#2ecc71`) when the resulting state is `on`, red (`#e74c3c`) when it is
`off`. The square is drawn directly via Wayland and Cairo from the `mycaf` binary itself.
Placement is at the compositor's discretion.


## How It Works
`mycaf on`:
1. Saves the current value of `org.gnome.desktop.screensaver lock-enabled`.
2. Sets `lock-enabled` to `false`.
3. Spawns a detached `gnome-session-inhibit --app-id mycaf --reason "stay awake"
   --inhibit idle:suspend --inhibit-only sleep infinity`. The child is detached from the calling
   terminal via `setsid` and stdio redirection to `/dev/null`, so it survives the `mycaf`
   invocation that started it.
4. Records the child's PID and exits.

`mycaf off`:
1. Sends `SIGTERM` to the recorded PID, releasing the inhibit.
2. Restores the saved `lock-enabled` value.
3. Removes the state files and exits.

Because the inhibit is held by a real process registered with the GNOME `SessionManager`, GNOME
treats `mycaf` exactly like any other well-behaved application (such as a video player) that has
requested to stay awake.


## Similar Software
There are several established tools that solve the same problem. `mycaf` is a minimal personal
replacement that is small enough to read in one sitting.

### Caffeine / Caffeine Indicator
`Caffeine` (https://launchpad.net/caffeine) and the related `Caffeine Indicator` are the classic
GTK tools for inhibiting idle and lock on GNOME desktops. On Ubuntu 26 with GNOME on Wayland,
they install but no longer have any visible effect. `mycaf` exists to fill that gap with the
smallest possible replacement.

### caffeine-ng
`caffeine-ng` (https://codeberg.org/WhyNotHugo/caffeine-ng) is an actively maintained Python
re-implementation of `Caffeine` with a tray icon. It is more featureful than `mycaf` but also
considerably larger and depends on a working system tray (e.g. the AppIndicator GNOME Shell
extension on GNOME). `mycaf` has no tray and no GUI.

### gnome-session-inhibit
`gnome-session-inhibit` is the GNOME command-line tool that `mycaf` is built on top of. Running
it directly works fine, but it is blocking: the inhibit lasts only while the command runs.
`mycaf` adds non-blocking on/off/toggle semantics, idempotency, and auto-lock handling around it.

### systemd-inhibit
`systemd-inhibit` provides a similar inhibit mechanism at the `logind` level. It is appropriate
for inhibiting `suspend` and `shutdown` from system services, but does not interact with the
GNOME screensaver and idle logic the way `gnome-session-inhibit` does. For a desktop session
on GNOME, `gnome-session-inhibit` is the right tool.

## Contributing
Work on your stuff locally, branch, commit and modify to your heart's content.
If there is anything you can extend, fix or improve, please do so!
Happy coding!
