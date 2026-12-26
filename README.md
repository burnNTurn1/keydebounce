# keydebounce

A tiny, zero-latency Linux `evdev` → `uinput` hardware keyboard debouncer written in C, built to fix MacBook butterfly keyboard double-typing (key chatter) system-wide across Wayland/Hyprland, X11, terminals, browsers, and TTYs.

## How it works

1. Exclusively grabs your target physical keyboard (`EVIOCGRAB`) after waiting for any held keys to release so no key is ever left stuck.
2. Clones its capabilities to a virtual `uinput` keyboard (`keydebounce: <original name>`).
3. Forwards normal keypresses **immediately with zero added delay**.
4. Measures the release-to-press gap (`t_down - last_up`) per key using `CLOCK_MONOTONIC`. If the same key fires a second key-down faster than its debounce window (default **65 ms**), the phantom bounce — along with any bounce auto-repeat and matching release — is dropped before the compositor or any app sees it.
5. Modifiers (`Shift`, `Ctrl`, `Alt`, `Super`/`Meta`, `CapsLock`, `Fn`) default to `0 ms` so chords and capitalization are never dropped.
6. Installs a `libinput` quirk (`/etc/libinput/local-overrides.quirks`) and `udev` rule (`/etc/udev/rules.d/99-keydebounce.rules`) tagging `keydebounce:*` as an **internal** keyboard so laptop touchpad Disable-While-Typing (palm rejection) keeps working seamlessly.

## Build & test

Requires `cmake`, a C compiler, and `libevdev` (already installed on Arch / Omarchy):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

## Install as a systemd service

```bash
sudo cmake --install build --prefix /usr/local
sudo systemctl daemon-reload
sudo systemctl enable --now keydebounce.service
```

## Tune & calibrate for your keyboard

Watch live suppressed bounces and their exact millisecond gaps:

```bash
journalctl -u keydebounce -f
```

Example log output:
```text
keydebounce: debouncing 'Apple SPI Keyboard' (/dev/input/event4) -> 'keydebounce: Apple SPI Keyboard' (default=55ms)
keydebounce: dropped bounce KEY_S (gap=18.4ms < 55ms, total=1)
keydebounce: dropped bounce KEY_D (gap=31.2ms < 55ms, total=2)
```

Edit `/etc/keydebounce/keydebounce.conf` to adjust the global `debounce_ms` or add per-key overrides for especially chatty switches:

```ini
match_name = Apple SPI Keyboard
debounce_ms = 55
log_bounces = true

# Per-key overrides (ms; 0 disables debouncing for that key)
KEY_S = 75
KEY_D = 75
KEY_BACKSPACE = 35
```

Then restart the service:

```bash
sudo systemctl restart keydebounce
```

## CLI usage

```bash
keydebounce --list                                      # List detected evdev keyboards
keydebounce --match-name "Apple SPI Keyboard" -t 60     # Run in foreground
keydebounce --config /etc/keydebounce/keydebounce.conf  # Run with config file
```
