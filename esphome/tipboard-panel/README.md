# Tipboard desk panel

A touch panel on an ESP32-2432S028R ("CYD") with a button for each Tipboard status plus Auto.
It runs ESPHome and works through Home Assistant, so later pages can control anything Home
Assistant can.

| File | What it holds |
|---|---|
| `../tipboard-panel.yaml` | The device: name, WiFi, display variant, list of packages |
| `board-cyd.yaml` | Display, touch, backlight and sleep |
| `shell.yaml` | Fonts, theme and clock shared by all pages |
| `page-status.yaml` | The status page |
| `status-ha.yaml` | What the status page reads from and sends to Home Assistant |
| `../tipboard-panel-preview.yaml` | Draws the page to image files without hardware |

## What it needs in Home Assistant

- `sensor.tipboard_mode`: available, focused, meeting, away, pomodoro, custom or in_game
- `sensor.tipboard_control`: manual or automatic
- `input_datetime.tipboard_manual_until`: when a manual choice ends
- `script.tipboard_set_manual` (field `mode`) and `script.tipboard_auto`
- The ESPHome device option "Allow the device to perform Home Assistant actions"

## Install

1. Copy `tipboard-panel.yaml` and this folder to the ESPHome config folder.
2. Copy `tools/fonts/Prototype.ttf` into this folder there.
3. Put `wifi_ssid` and `wifi_password` in `secrets.yaml` there.
4. Set `display_model` for your board, then flash it over USB once. Later updates go over WiFi.
5. Add the discovered device in Home Assistant, then turn on the option above.

## Add a page

Write a package with its own `lvgl: pages:` entry, include it in `tipboard-panel.yaml`, and add a
button that runs `lvgl.page.show`.
