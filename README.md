# kiosk3270

A plug-in-and-go 3270 screen: a small computer behind a monitor
connects to a TN3270 host, logs on by itself, and shows the host's
screen full size at the monitor's own resolution. It was made to show
[snahost](https://github.com/thenetworkinglab/snahost)'s NEWS
application on an old DVI monitor, but works with any TN3270 host.

- **Sharp at any resolution.** The cells are as big as the screen
  allows and the [3270 font](https://github.com/rbanffy/3270font) is
  rasterized to fit them, so nothing is stretched. A 1920x1080 monitor
  gets 41x132, a 1280x1024 one 34x80 or 60x132.
- **Any screen size.** As `IBM-DYNAMIC`, the client tells the host
  exactly how many rows and columns it has (in its Query Reply). The
  3270 models (`IBM-3278-2-E` to `-5-E`) work too.
- **Colour and line drawing.** The seven 3279 colours, reverse video and
  underscore, and the APL box-drawing characters (Graphic Escape), drawn
  so the lines join across cells.
- **Logs on by itself** with a line of text such as
  `LOGON APPLID(NEWS)`, and reconnects when the host goes away. While
  the host is away, its message moves to a new place every minute so it
  doesn't burn into the monitor.
- **A setup page** for the host, the resolution and the Wi-Fi, from a
  phone. With no Wi-Fi it offers a Wi-Fi network of its own for it.
- **Small and portable.** The 3270 code and the renderer are plain C
  with no operating system calls and no `malloc`, so the same code can
  run bare metal on a microcontroller. Only the front ends know about
  sockets and screens.

## Try it on any computer

`kiosk3270-dump` connects for a few seconds, then saves the screen as it
would look on the monitor (a PPM image) and prints it as text:

```bash
make
./kiosk3270-dump -l "LOGON APPLID(NEWS)" -w 8 -o screen.ppm 127.0.0.1 2323
```

`-s 1280x1024` picks another resolution, `-c 80` another number of
columns, `-g 43x80` an exact size. On a Mac, `sips -s format png
screen.ppm --out screen.png` turns the image into a PNG.

`make setupdemo` builds the setup page with a pretend kiosk:
`./kiosk3270-setupdemo 8080` serves it on http://127.0.0.1:8080/ and
prints what the monitor would show (such as the code), and `-o` makes it
work as on the kiosk's own Wi-Fi network, with no code.

## On a Raspberry Pi Zero 2 W

The Pi runs Raspberry Pi OS Lite with no desktop. kiosk3270 draws
straight to the screen through the Pi's display driver, at the monitor's
own resolution or one picked on the setup page. A mini-HDMI to DVI (or HDMI) cable goes to the monitor, and
the monitor's USB port can power the Pi.

1. With Raspberry Pi Imager, write **Raspberry Pi OS Lite (64-bit)** to
   a microSD card. In its settings, set a host name, a user, your Wi-Fi
   and SSH.
2. Copy this folder to the Pi and build it there (Lite may need the
   compiler first):

   ```bash
   sudo apt install build-essential
   cd kiosk3270 && make kiosk3270 && sudo make install
   ```

3. Set the host in `/boot/firmware/kiosk3270.conf` (it is on the card's
   boot partition, so any computer can edit it too), then start it:

   ```bash
   sudo systemctl enable --now kiosk3270
   ```

kiosk3270 takes the place of the login prompt on the monitor; log in
over SSH. To have the prompt back, `sudo systemctl disable --now
kiosk3270 && sudo systemctl start getty@tty1`.

For snahost on another machine, let it accept connections from the LAN
with `--tn3270-bind` (see snahost's README).

## The setup page

Open `http://<host name>.local/` (`http://kiosk3270.local/` for a Pi
named kiosk3270), or the address the monitor shows while it isn't
connected. To change anything, enter the four-digit code the monitor
shows when the page opens, so only someone who can see the screen can
change it. The page has:

- **Screen:** the resolutions the monitor offers. "Try it" switches at
  once, and the monitor goes back by itself after 15 seconds unless you
  press "Keep it". Also the number of columns.
- **Host:** the TN3270 host and port, the logon text, the terminal type.
- **Wi-Fi:** the networks nearby, and joining one. If the kiosk can't
  join it, it goes back to the network it was on.

If the kiosk has no network a minute after it starts, it starts a Wi-Fi
network of its own, `kiosk3270-` and four letters or digits, and the
monitor shows its password. Join it from a phone, then open
http://10.42.0.1/ (no code needed there) and pick your Wi-Fi network.

The settings go in `/boot/firmware/kiosk3270.conf`; Wi-Fi networks are
kept by NetworkManager, as Raspberry Pi Imager's are.

## Settings

`/boot/firmware/kiosk3270.conf`; see [pi/kiosk3270.conf](pi/kiosk3270.conf):

| Setting | Default | |
|---|---|---|
| `host`, `port` | none, 23 | the TN3270 host |
| `logon` | none | typed into the first input field, then ENTER, once the first screen is up |
| `columns` | 132 on a wide screen, 80 on 4:3 | the rows are as many as fit without stretching |
| `rows` | as many as fit | an exact size instead |
| `terminal` | `IBM-DYNAMIC` | or a model such as `IBM-3278-2-E` |
| `retry` | 10 | seconds between tries when the host can't be reached |
| `mode` | the monitor's choice | a resolution such as `1280x720@60` or `1024x768` |
| `setup_port` | 80 | the setup page's port; 0 for no setup page |

## How it works

| File | |
|---|---|
| `src/tn3270.c` | Telnet (terminal type, binary, end of record), the 3270 write commands and orders, the Query Reply, logging on |
| `src/render.c` | cells to pixels: layout, glyph cache, box drawing and blocks, redrawing only what changed |
| `src/font.c` | an outline rasterizer (non-zero winding, smooth edges) |
| `src/font_data.c`, `src/charset.c` | generated by `tools/mkdata.py` from the font's WOFF file: glyph outlines, EBCDIC 037 and the APL set |
| `src/setup.c`, `src/setup.html` | the setup page: a small HTTP server, the code, the page (built in as `src/setup_page.c` by `tools/mkpage.py`) |
| `src/conf.c` | reading and writing the settings file, keeping its comments |
| `src/main_linux.c` | the Linux front end: settings, reconnecting, the setup page's sockets, the hotspot |
| `src/linux_display.c` | the screen: DRM (the monitor's modes, changing them), or `/dev/fb0` |
| `src/linux_wifi.c` | Wi-Fi with NetworkManager's `nmcli` |
| `src/main_dump.c`, `src/main_setupdemo.c` | the test front ends |
| `tests/test_setup.c` | `make test` |

## Next

- A Raspberry Pi Pico 2 W front end (DVI from its HSTX pins), using the
  same setup page, and its button to step through the resolutions.

## Licence

GPL-3.0-or-later; see [LICENSE](LICENSE). The 3270 font, and the outlines
generated from it in `src/font_data.c`, are under the BSD-3-Clause
licence in [fonts/LICENSE-3270.txt](fonts/LICENSE-3270.txt).
