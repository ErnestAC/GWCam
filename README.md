# GWCam

Local-only firmware and tools for a YIIOT CB201 pan/tilt camera. The camera runs without its cloud
app and has no internet access. It is controlled from a desktop app, a web page and Home Assistant.

Nothing is written to the camera's flash. Everything runs from the microSD card, so removing the
card restores the stock behavior.

## The camera

| | |
|---|---|
| Model | YIIOT "Smart Camera" CB201, FCC ID 2BLDP-CB22X (Shenzhen DZinno Technology) |
| SoC | Anyka AK3918EN080 V200 (ARMv5, uClibc 0.9.33), board D054AP_MB_V8 |
| Sensor | GC1084, 1280×720 |
| Flash | 8 MB SPI (25QH64). Full backup with md5 sums in `backup-original/` |
| Wi-Fi | AltoBeam 603x, 2.4 GHz only. MAC 60:56:ee:38:b4:05 |
| Address | 10.0.0.140 on the home LAN (10.0.0.0/24, router 10.0.0.1) |
| Other | Pan and tilt stepper motors, IR LEDs, IR-cut filter, white LEDs, microSD slot, unlabeled 3-pin header (probably UART) |

## How it works

The stock `/usr/sbin/service.sh` runs `/mnt/Factory/config.sh` from the SD card, as root, in place of
the cloud app. This is the "Factory" hook used by
[Anyka-Camera-Firmware](https://github.com/MuhammedKalkan/Anyka-Camera-Firmware), cloned in
`anyka-fw/`. Our version is in `Factory-final/Factory/` and is the copy on the card. `config.sh`:

1. Copies `/etc/jffs2` to RAM, unpacks the sensor settings and mounts the copy over `/etc/jffs2`.
   Settings changes stay in RAM. DNS is set to the local router only.
2. Joins the Wi-Fi network in `Factory/wifi.txt` if that file exists. If it can't connect within
   about 2 minutes, it falls back to the network saved in the camera.
3. Stops the stock FTP server (read/write to `/`, no password) and telnet.
4. Starts **camd**, the control daemon on port 8080, and restarts it if it exits.
5. Starts a root shell on port 2323 if `Factory/devmode` exists. This is for development only:
   delete `devmode` when setup is done.
6. Removes the default route, so the camera can reach only the local network. A loop removes it
   again whenever DHCP adds it back.
7. Starts the video server (`custom/rtsp`) and restarts it if it exits.

Startup log: `/tmp/camlab.log`. camd log: `/tmp/camd.log`. Video server log: `/tmp/rtsp.log`.

## Video

| Stream | URL | Notes |
|---|---|---|
| HD | `rtsp://10.0.0.140:554/vs0` | 1280×720 H.264 + G.711 audio. 15 fps day and night |
| SD | `rtsp://10.0.0.140:554/vs1` | 640×480, the full 16:9 view squeezed to 4:3. Stretch it back to 16:9 for display |

- The sensor runs at a flat 15 fps. 25 fps overloads the encoder and breaks the 720p stream; 20 fps
  was clean with the app plus one more viewer, and degraded at 4 simultaneous RTSP clients.
  Measure with `tools/fpstest.sh`.
- 640×360 or 640×352 on the SD stream crops the picture and corrupts the colours on this scaler,
  so SD stays at 640×480.
- The video server (`rtsp/`, a modified vendor `ak_rtsp_demo`) reads `/tmp/camlab.video`, which
  camd writes. Night mode switches the sensor to black and white: with the IR-cut filter out and
  no night profile, the picture is pink. Flip is applied at the sensor.

## Control API (camd, port 8080)

All commands are `GET` requests and return JSON. camd accepts only fixed words and bounded
numbers, and nothing reaches a shell.

| Request | Effect |
|---|---|
| `/api?cmd=status` | State: pan/tilt (moving, speed), lights, filter, flip, RTSP up, internet route present |
| `/api?cmd=move&dir=left\|right\|up\|down` | Start or keep moving. Stops by itself 1.2 s after the last `move` (dead-man timer) |
| `/api?cmd=stop` | Stop moving |
| `/api?cmd=step&dir=…&deg=1..90` | Move a set angle (default 10°) |
| `/api?cmd=speed&v=1..200` | Pan/tilt speed, see below. Saved in `Factory/camlab.conf` |
| `/api?cmd=light&v=on\|off\|0..100` | White LEDs; a number sets brightness in % |
| `/api?cmd=irled&v=on\|off` | Infrared LEDs |
| `/api?cmd=filter&v=day\|night` | IR-cut filter |
| `/api?cmd=mode&v=day\|night` | Filter and IR LEDs together |
| `/api?cmd=flip&v=0\|1` | Rotate the picture 180°. Saved in `Factory/camlab.conf`; this camera needs `flip=1` |
| `/cgi-bin/ctl?cmd=left\|right\|up\|down\|day\|night\|irled_on\|irled_off\|status` | Older interface, kept for compatibility |

### Pan/tilt speed

From 1 up to about 90, the speed is roughly **degrees per second**. Above about 90 the driver is
at its fastest step rate, so 90 and 200 move at the same speed. The setting is shared: the app,
the web page and Home Assistant all change the same value, and steps and held moves use it.
The speed is saved on the SD card (`Factory/camlab.conf`), so it survives camd restarts and
reboots. Without a saved value, camd starts at 80.

| Preset (app and Home Assistant) | Value | About |
|---|---|---|
| Fine | 2 | 2°/s, for lining up a shot |
| Slow | 5 | 5°/s |
| Normal | 20 | 20°/s |
| Fast | 80 | full speed |

The app's slider covers every value from 1 to 200. Measured on 2026-12-06: speed 10 is about 110
steps/s, and speed 1 about 11 steps/s (0.9°/s). Slow moves stay accurate: three 10° steps out at
speed 3 and three back at speed 10 returned to within 1 pixel of the starting view.

## Desktop app and web page (`webui/`)

- **Desktop app** (`webui/app.py`): a GTK/WebKit window named "Camera", started from the
  desktop launcher `~/.local/share/applications/lab.cam.Camera.desktop`. It runs the web server
  inside the app on a free local port, and closing the window stops the server and the video.
  Snapshots go to `~/Pictures/Camera`. It needs `python3-gi` (Gtk 3, WebKit2 4.1) and `ffmpeg`.
- **Web server** (`webui/server.py`): the same interface for other devices.
  `python3 webui/server.py [--camera 10.0.0.140] [--port 8090] [--bind 0.0.0.0]`.
  Browsers can't play RTSP, so the server re-encodes the stream to MJPEG with one ffmpeg per
  quality, shared by all viewers and stopped 20 s after the last viewer leaves. It forwards
  control requests to camd only after checking them against its own whitelist.

In the interface:

- **View:** SD or HD; flip 180° (done in the camera, so Home Assistant sees it too); swap
  left/right or up/down (in this app only); pan/tilt speed presets (Fine, Slow, Normal, Fast)
  plus a 1–200 slider.
- **Lights:** white light on/off and brightness; IR LEDs; IR-cut filter; Day and Night modes.
- **Moving:** hold an arrow, or a key, to keep moving. Keys: arrow keys move, `S` takes a
  snapshot, `F` toggles fullscreen.

## Home Assistant (`homeassistant/`)

- `camlab_camera.yaml`: paste into `configuration.yaml` (instructions at the top of the file). It
  adds a `rest_command` for camd, a status poll every 10 s, the white light, a night-mode switch,
  a pan/tilt speed selector (Fine, Slow, Normal, Fast), pan/tilt scripts that move 15° per
  press, and sensors for the internet route, the video server and uptime.
- `dashboard_card.yaml`: a dashboard card with live video, arrows, lights, speed and night mode.
- The video is added separately: Generic Camera integration, `rtsp://10.0.0.140:554/vs0`, TCP.

A 15° step at Fine (2°/s) takes about 8 seconds.

## Tools (`tools/`)

All of these use the dev shell on port 2323, except `fpstest.sh`, which uses only RTSP.

| Tool | Use |
|---|---|
| `camsh.py 'command'` | Run a shell command on the camera and print the output |
| `push.py LOCAL REMOTE [--mode 755]` | Copy a file onto the camera, checking md5 on both ends |
| `set_wifi.sh [ip]` | Move the camera to another Wi-Fi network (writes `Factory/wifi.txt`, optional reboot) |
| `fpstest.sh FPS\|- [SECONDS] [STREAMS]` | Measure the frame rate and decode errors of the streams |

## Building and updating

Cross-compiler: Bootlin armv5-eabi uClibc toolchain in `toolchain/`. Both programs link against
the camera's own libraries, unpacked from the flash backup:
`unsquashfs -d re/rootfs backup-original/mtd4.bin` (and `re/usrfs` for the vendor media libraries).

```sh
camd/build.sh        # -> camd/out/camd
rtsp/build.sh        # -> rtsp/out/rtsp
```

To install camd on the running camera without removing the card:

```sh
python3 tools/push.py camd/out/camd /mnt/Factory/custom/camd.new --mode 755
python3 tools/camsh.py 'cd /mnt/Factory/custom && mv camd camd.prev && mv camd.new camd && sync && kill $(pidof camd)'
cp camd/out/camd Factory-final/Factory/custom/camd     # keep the local copy of the card in step
```

`config.sh` restarts camd within 2 seconds. On the card, `custom/camd.prev` and `custom/rtsp.orig`
are the previous camd and the original video server.

## Hardware notes (from disassembly, `re/`)

- **Motors:** `/dev/ak-motor0` (pan), `/dev/ak-motor1` (tilt). ioctls: `0x40046d0b` set speed
  (1..200), `0x40046d0c` get speed, `0x40046d0d`/`0x40046d0e` turn N steps clockwise or
  counter-clockwise, `0x40046d0f` limit pins, `0x40046d10` stop. The motors run only while the
  device is held open. Speed v steps at about v×4096/360 steps/s with a 1 ms minimum period.
  About 12 steps per degree.
  Only one process should hold the motor devices open: a second one shares the driver state and
  its moves come out wrong.
- **White LEDs:** `insmod /usr/modules/wl_pwm.ko`, then `/dev/wl_pwm` ioctls `0x6d01` duty %,
  `0x6d05` polarity (`hw.conf` character 24, which is 1 on this camera), `0x6d07` on/off.
- **IR LEDs:** `/sys/user-gpio/IR_LED`.
- **IR-cut filter:** hold `ircut_a=1, ircut_b=0` for day and `a=0, b=1` for night. A short pulse
  lets the filter fall back out, which gives a pink picture.
- **64-bit time gotcha:** the toolchain's headers use 64-bit `time_t`, but the camera's uClibc uses
  32-bit. Never pass `timeval`/`timespec` to libc. camd uses `poll()` and the raw
  `clock_gettime` syscall instead. (`camd/mtest.c` ignores this, so its printed times are wrong.)

## Repository layout

| Path | Contents |
|---|---|
| `Factory-final/Factory/` | What is on the SD card as `/mnt/Factory` |
| `Factory-diag/` | Earlier diagnostic `config.sh` (on the card as `/mnt/Factory.diag`) |
| `camd/` | Control daemon (`camd.c`), motor and sensor probe tools (`mtest.c`, `stest.c`) |
| `rtsp/` | Video server source; `ak_rtsp_demo.orig.c` is the unmodified vendor demo |
| `webui/` | Desktop app, web server and the shared page (`static/index.html`) |
| `homeassistant/` | Home Assistant configuration and dashboard card |
| `tools/` | Camera shell, file push, Wi-Fi change, frame-rate test |
| `re/` | Unpacked firmware and disassembly |
| `backup-original/` | Full flash dump of the stock camera, with md5 sums |
| `anyka-fw/` | Upstream Anyka-Camera-Firmware (its own README and license) |
| `snapshots/` | Test pictures |

## Open items

- Delete `Factory/devmode` from the card once setup is finished (passwordless root shell on 2323).
- Confirm the Home Assistant address: 10.0.0.192 was given, but port 8123 answers on 10.0.0.241.
- Router: DHCP reservation for the camera, and an internet block as a second layer.
