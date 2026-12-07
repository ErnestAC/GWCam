/*
 * camd - control daemon for the YIIOT CB201 (Anyka AK3918EV200) running the camlab SD firmware.
 *
 * One small HTTP server (port 8080) that drives the hardware directly:
 *   pan/tilt   via the ak-motor driver directly (/dev/ak-motor0 = pan, /dev/ak-motor1 = tilt):
 *              continuous move + stop + speed, with a dead-man timer. The motors only run while
 *              the device is held open, so camd keeps both open.
 *   white LEDs via the wl_pwm kernel driver (/dev/wl_pwm ioctls: switch, duty, polarity)
 *   IR LEDs    via /sys/user-gpio/IR_LED
 *   IR filter  via /sys/user-gpio/ircut_a / ircut_b (two-wire pulse)
 *
 * API (GET, JSON replies):
 *   /api?cmd=status
 *   /api?cmd=move&dir=left|right|up|down     start/continue moving; stops by itself after
 *                                            DEADMAN_MS unless the same move is sent again
 *   /api?cmd=stop
 *   /api?cmd=step&dir=...&deg=1..90          one relative move
 *   /api?cmd=speed&v=1..200                  1..~90 is roughly degrees per second (saved)
 *   /api?cmd=light&v=on|off|0..100           white LEDs (number = brightness %)
 *   /api?cmd=irled&v=on|off                  infrared LEDs
 *   /api?cmd=filter&v=day|night              IR-cut filter
 *   /api?cmd=mode&v=day|night                filter + IR LEDs together
 *   /api?cmd=flip&v=0|1                      rotate the picture 180 degrees (saved on the SD card)
 * The video server follows /tmp/camlab.video: its image profile tracks the filter (night = black
 * and white, otherwise IR makes the picture pink) and it applies the flip at the sensor.
 * Compatibility with the earlier CGI (Home Assistant config):
 *   /cgi-bin/ctl?cmd=left|right|up|down|day|night|irled_on|irled_off|status
 *
 * Only these fixed commands and bounded integers are accepted; nothing reaches a shell.
 */
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

/* ---- ak-motor driver ioctls (from disassembly of the kernel's ak_motor ioctl handler) ---- */
#define MOTOR_SET_SPEED 0x40046d0b  /* int 1..200, see below */
#define MOTOR_GET_SPEED 0x80046d0c
#define MOTOR_TURN_CW   0x40046d0d  /* int steps */
#define MOTOR_TURN_CCW  0x40046d0e  /* int steps */
#define MOTOR_GET_HIT   0x40046d0f  /* limit/feedback pins */
#define MOTOR_STOP      0x40046d10  /* sets state 2 = stop */
#define STEPS_PER_DEG   12           /* ~4209 steps per pan revolution (vendor lib log) */
/* Speed: the driver steps at about v*4096/360 steps/s (period = 1000/that ms, floored at 1 ms),
 * so v is roughly degrees per second and everything above ~90 runs at the 1 ms floor.
 * Measured 2026-12-06 through camd: v=10 ~110 steps/s, v=1 ~11 steps/s (~0.9 deg/s); slow
 * moves stay accurate (3 x 10 deg out at v=3 and back at v=10 returned within 1 px of 640).
 * Don't test speeds with a second process holding /dev/ak-motor* open while camd runs: they
 * share the driver's state and the moves come out wrong. */
enum { DIR_LEFT = 1, DIR_RIGHT, DIR_UP, DIR_DOWN };

/* ---- wl_pwm driver ioctls (from disassembly of wl_pwm.ko) ------------------------------ */
#define WL_SET_DUTY   0x6d01  /* int percent 0..100 */
#define WL_GET_DUTY   0x6d02
#define WL_SET_EFFECT 0x6d05  /* int 1 = inverted output ("negative" LEDs) */
#define WL_GET_EFFECT 0x6d06
#define WL_SET_SWITCH 0x6d07  /* int 1 = on */
#define WL_GET_SWITCH 0x6d08

#define PORT 8080
#define DEADMAN_MS 1200
#define GPIO_DIR "/sys/user-gpio/"
#define CONTINUOUS_STEPS 20000           /* "until stopped" (the dead-man timer always stops it) */

static int mfd[2] = {-1, -1};            /* 0 = pan (/dev/ak-motor0), 1 = tilt (/dev/ak-motor1) */
static int ptz_ready = 0;
static int moving = 0;                   /* DIR_* or 0 */
static long long move_deadline = 0;      /* ms timestamp */
static int speed = 80;
static int light_on = 0, light_level = 100, wl_fd = -1, wl_effect = 0;
static int irled = 0;
static const char *filter = "day";
static int flip = 0;
#define VIDEO_CTL "/tmp/camlab.video"
#define CONF_FILE "/mnt/Factory/camlab.conf"   /* persistent settings on the SD card */

/* The toolchain's libc headers use 64-bit time_t, but the camera's uClibc 0.9.33 uses 32-bit.
 * So never pass libc time structs (timeval/timespec) across: read the clock with the raw
 * syscall into a 32-bit struct, wait with poll() (plain milliseconds). */
struct ts32 { long tv_sec; long tv_nsec; };
struct tv32 { long tv_sec; long tv_usec; };
#define CLOCK_MONO 1

static long long now_ms(void) {
  struct ts32 t = {0, 0};
  syscall(__NR_clock_gettime, CLOCK_MONO, &t);
  return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void logf_(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
  buf[n++] = '\n';
  int fd = open("/tmp/camd.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd >= 0) { write(fd, buf, n); close(fd); }
}

static int write_file(const char *path, const char *val) {
  int fd = open(path, O_WRONLY);
  if (fd < 0) return -1;
  int r = write(fd, val, strlen(val));
  close(fd);
  return r < 0 ? -1 : 0;
}

/* ---- lights -------------------------------------------------------------------------- */
static void irled_set(int on) {
  write_file(GPIO_DIR "IR_LED", on ? "1" : "0");
  irled = on;
}

/* This board's IR-cut filter only stays in while its drive pin is held: tested 2026-12-06,
 * ircut_a=1/ircut_b=0 held -> filter in (normal colour); a=0/b=1 -> filter out; a short pulse
 * then release lets it fall back out (pink picture). So set the levels and leave them. */
/* Tell the video server which image profile and orientation to use. */
static void video_ctl_write(void) {
  char b[40];
  int n = snprintf(b, sizeof b, "mode=%s flip=%d\n", filter, flip);
  int fd = open(VIDEO_CTL ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return;
  write(fd, b, n);
  close(fd);
  rename(VIDEO_CTL ".tmp", VIDEO_CTL);
}

/* Saved settings: flip and pan/tilt speed, as "key=value" lines. Written to a temporary file
 * and renamed over the old one, so a power cut can't leave a half-written file. */
static void conf_save(void) {
  char b[48];
  int n = snprintf(b, sizeof b, "flip=%d\nspeed=%d\n", flip, speed);
  int fd = open(CONF_FILE ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return;
  int ok = write(fd, b, n) == n && fsync(fd) == 0;
  close(fd);
  if (ok) rename(CONF_FILE ".tmp", CONF_FILE);
  else unlink(CONF_FILE ".tmp");
}

static void conf_load(void) {
  char b[128] = {0};
  int fd = open(CONF_FILE, O_RDONLY);
  if (fd < 0) return;
  read(fd, b, sizeof b - 1);
  close(fd);
  flip = strstr(b, "flip=1") != NULL;
  const char *p = strstr(b, "speed=");
  if (p) {
    long v = strtol(p + 6, NULL, 10);
    if (v >= 1 && v <= 200) speed = (int)v;   /* otherwise keep the default */
  }
}

static void filter_set(int day) {
  write_file(GPIO_DIR "ircut_a", day ? "1" : "0");
  write_file(GPIO_DIR "ircut_b", day ? "0" : "1");
  filter = day ? "day" : "night";
  video_ctl_write();
}

static void light_apply(void) {
  if (wl_fd < 0) return;
  int v = light_level;
  ioctl(wl_fd, WL_SET_DUTY, &v);
  v = light_on;
  ioctl(wl_fd, WL_SET_SWITCH, &v);
}

static void light_init(void) {
  wl_fd = open("/dev/wl_pwm", O_RDWR);
  if (wl_fd < 0) { logf_("wl_pwm: open failed (%d)", errno); return; }
  /* hw.conf character 24 is the stock firmware's whiteLightNegativeFlag */
  char hw[80] = {0};
  int fd = open("/etc/jffs2/hw.conf", O_RDONLY);
  if (fd >= 0) { read(fd, hw, sizeof hw - 1); close(fd); }
  const char *p = strstr(hw, "HW=");
  wl_effect = (p && strlen(p + 3) >= 24 && p[3 + 23] == '1') ? 1 : 0;
  int v = wl_effect;
  ioctl(wl_fd, WL_SET_EFFECT, &v);
  light_on = 0;
  light_apply();
  logf_("wl_pwm ready, effect=%d", wl_effect);
}

/* ---- pan/tilt ------------------------------------------------------------------------ */
static int motor_of(int dir) { return (dir == DIR_LEFT || dir == DIR_RIGHT) ? 0 : 1; }
static unsigned long turn_cmd(int dir) { return (dir == DIR_RIGHT || dir == DIR_UP) ? MOTOR_TURN_CW : MOTOR_TURN_CCW; }

static void motor_speed(int v) {
  for (int i = 0; i < 2; i++)
    if (mfd[i] >= 0) ioctl(mfd[i], MOTOR_SET_SPEED, &v);
}

static void ptz_init(void) {
  mfd[0] = open("/dev/ak-motor0", O_RDWR);
  mfd[1] = open("/dev/ak-motor1", O_RDWR);
  if (mfd[0] < 0 || mfd[1] < 0) { logf_("ak-motor open failed (%d)", errno); return; }
  motor_speed(speed);
  ptz_ready = 1;
  logf_("ptz ready");
}

static int dir_from(const char *s) {
  if (!s) return 0;
  if (!strcmp(s, "left")) return DIR_LEFT;
  if (!strcmp(s, "right")) return DIR_RIGHT;
  if (!strcmp(s, "up")) return DIR_UP;
  if (!strcmp(s, "down")) return DIR_DOWN;
  return 0;
}

static void ptz_stop(void) {
  if (moving) {
    int z = 0;
    ioctl(mfd[motor_of(moving)], MOTOR_STOP, &z);
    moving = 0;
  }
}

static void ptz_turn(int dir, int steps) {
  ioctl(mfd[motor_of(dir)], turn_cmd(dir), &steps);
}

static void ptz_move(int dir) {
  if (moving && moving != dir) ptz_stop();
  if (!moving) {
    ptz_turn(dir, CONTINUOUS_STEPS);
    moving = dir;
  }
  move_deadline = now_ms() + DEADMAN_MS;
}

/* ---- status helpers ------------------------------------------------------------------ */
static int has_default_route(void) {
  char b[2048];
  int fd = open("/proc/net/route", O_RDONLY);
  if (fd < 0) return 0;
  int n = read(fd, b, sizeof b - 1);
  close(fd);
  if (n <= 0) return 0;
  b[n] = 0;
  for (char *l = strchr(b, '\n'); l && l[1]; l = strchr(l + 1, '\n')) {
    char *t = strchr(l + 1, '\t');
    if (t && !strncmp(t + 1, "00000000", 8)) return 1;
  }
  return 0;
}

static int rtsp_listening(void) {
  char b[4096];
  int fd = open("/proc/net/tcp", O_RDONLY);
  if (fd < 0) return 0;
  int n = read(fd, b, sizeof b - 1);
  close(fd);
  if (n <= 0) return 0;
  b[n] = 0;
  return strstr(b, ":022A 00000000:0000 0A") != NULL;  /* port 554, state LISTEN */
}

/* ---- HTTP ---------------------------------------------------------------------------- */
static const char *qparam(char *q, const char *key, char *out, size_t outlen) {
  size_t kl = strlen(key);
  for (char *p = q; p && *p; ) {
    char *amp = strchr(p, '&');
    if (!strncmp(p, key, kl) && p[kl] == '=') {
      size_t vl = amp ? (size_t)(amp - p - kl - 1) : strlen(p + kl + 1);
      if (vl >= outlen) vl = outlen - 1;
      memcpy(out, p + kl + 1, vl);
      out[vl] = 0;
      return out;
    }
    p = amp ? amp + 1 : NULL;
  }
  return NULL;
}

static int bounded(const char *s, int lo, int hi, int *out) {
  if (!s || !*s) return 0;
  char *end;
  long v = strtol(s, &end, 10);
  if (*end || v < lo || v > hi) return 0;
  *out = (int)v;
  return 1;
}

static void reply(int c, int code, const char *ctype, const char *body) {
  char h[256];
  int n = snprintf(h, sizeof h,
                   "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
                   "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                   code, code == 200 ? "OK" : code == 400 ? "Bad Request" : "Not Found", ctype, (int)strlen(body));
  write(c, h, n);
  write(c, body, strlen(body));
}

static void status_json(char *out, size_t len) {
  snprintf(out, len,
           "{\"ok\":true,\"uptime_s\":%ld,\"ptz\":{\"ready\":%s,\"moving\":\"%s\",\"speed\":%d},"
           "\"light\":{\"on\":%s,\"level\":%d,\"driver\":%s},\"ir_led\":%s,\"filter\":\"%s\",\"flip\":%s,"
           "\"rtsp\":%s,\"internet_route\":%s}",
           (long)(now_ms() / 1000), ptz_ready ? "true" : "false",
           moving == DIR_LEFT ? "left" : moving == DIR_RIGHT ? "right" : moving == DIR_UP ? "up" : moving == DIR_DOWN ? "down" : "",
           speed,
           light_on ? "true" : "false", light_level, wl_fd >= 0 ? "true" : "false",
           irled ? "true" : "false", filter, flip ? "true" : "false", rtsp_listening() ? "true" : "false",
           has_default_route() ? "true" : "false");
}

/* Returns NULL on success (and fills *body), or an error string. */
static const char *run_cmd(char *q, char *body, size_t blen) {
  char cmd[16], v[16], dirs[8], a[8];
  int n;
  if (!qparam(q, "cmd", cmd, sizeof cmd)) return "missing cmd";

  if (!strcmp(cmd, "status")) { status_json(body, blen); return NULL; }

  if (!strcmp(cmd, "light")) {
    if (!qparam(q, "v", v, sizeof v)) return "missing v";
    if (!strcmp(v, "on")) light_on = 1;
    else if (!strcmp(v, "off")) light_on = 0;
    else if (bounded(v, 0, 100, &n)) { light_level = n; light_on = n > 0; }
    else return "v must be on, off or 0..100";
    if (wl_fd < 0) return "white light driver not loaded";
    light_apply();
  } else if (!strcmp(cmd, "irled")) {
    if (!qparam(q, "v", v, sizeof v) || (strcmp(v, "on") && strcmp(v, "off"))) return "v must be on or off";
    irled_set(!strcmp(v, "on"));
  } else if (!strcmp(cmd, "filter")) {
    if (!qparam(q, "v", v, sizeof v) || (strcmp(v, "day") && strcmp(v, "night"))) return "v must be day or night";
    filter_set(!strcmp(v, "day"));
  } else if (!strcmp(cmd, "flip")) {
    if (!qparam(q, "v", v, sizeof v) || (strcmp(v, "0") && strcmp(v, "1"))) return "v must be 0 or 1";
    flip = v[0] == '1';
    conf_save();
    video_ctl_write();
  } else if (!strcmp(cmd, "mode")) {
    if (!qparam(q, "v", v, sizeof v) || (strcmp(v, "day") && strcmp(v, "night"))) return "v must be day or night";
    int day = !strcmp(v, "day");
    if (day) { irled_set(0); filter_set(1); } else { filter_set(0); irled_set(1); }
  } else {
    /* everything below moves the motors */
    if (!ptz_ready) return "pan/tilt motors not available";
    if (!strcmp(cmd, "move")) {
      int d = dir_from(qparam(q, "dir", dirs, sizeof dirs));
      if (!d) return "dir must be left, right, up or down";
      ptz_move(d);
    } else if (!strcmp(cmd, "stop")) {
      ptz_stop();
    } else if (!strcmp(cmd, "step")) {
      int d = dir_from(qparam(q, "dir", dirs, sizeof dirs));
      if (!d) return "dir must be left, right, up or down";
      if (!qparam(q, "deg", a, sizeof a)) n = 10;
      else if (!bounded(a, 1, 90, &n)) return "deg must be 1..90";
      ptz_stop();
      ptz_turn(d, n * STEPS_PER_DEG);
    } else if (!strcmp(cmd, "speed")) {
      if (!bounded(qparam(q, "v", v, sizeof v), 1, 200, &n)) return "v must be 1..200";
      speed = n;
      motor_speed(speed);
      conf_save();
    } else {
      return "unknown command";
    }
  }
  status_json(body, blen);
  return NULL;
}

/* The earlier shell CGI's interface, kept so the Home Assistant config keeps working. */
static void legacy(int c, char *q) {
  char cmd[16], body[64];
  if (!qparam(q, "cmd", cmd, sizeof cmd)) { reply(c, 400, "text/plain", "unknown command\n"); return; }
  int d = dir_from(cmd);
  if (d && ptz_ready) { ptz_stop(); ptz_turn(d, 10 * STEPS_PER_DEG); }
  else if (!strcmp(cmd, "day")) { irled_set(0); filter_set(1); }
  else if (!strcmp(cmd, "night")) { filter_set(0); irled_set(1); }
  else if (!strcmp(cmd, "irled_on")) irled_set(1);
  else if (!strcmp(cmd, "irled_off")) irled_set(0);
  else if (!strcmp(cmd, "status")) {
    char s[160];
    snprintf(s, sizeof s, "uptime: %ld 0\nir_led: %d\nrtsp: %s\nptz: %s\ndefault_route: %s\nok status\n",
             (long)(now_ms() / 1000), irled, rtsp_listening() ? "running" : "stopped", ptz_ready ? "running" : "starting",
             has_default_route() ? "present" : "none");
    reply(c, 200, "text/plain", s);
    return;
  } else if (!d) { reply(c, 200, "text/plain", "unknown command\n"); return; }
  snprintf(body, sizeof body, "ok %s\n", cmd);
  reply(c, 200, "text/plain", body);
}

static void handle(int c) {
  char req[1024];
  int n = 0, r;
  while (n < (int)sizeof req - 1 && (r = read(c, req + n, sizeof req - 1 - n)) > 0) {
    n += r;
    req[n] = 0;
    if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n")) break;
  }
  if (n <= 0) return;
  req[n] = 0;
  if (strncmp(req, "GET ", 4)) { reply(c, 400, "text/plain", "GET only\n"); return; }
  char *path = req + 4, *sp = strchr(path, ' ');
  if (!sp) return;
  *sp = 0;
  char *q = strchr(path, '?');
  if (q) *q++ = 0;
  else q = "";

  char body[512];
  if (!strcmp(path, "/api")) {
    const char *err = run_cmd(q, body, sizeof body);
    if (err) {
      snprintf(body, sizeof body, "{\"ok\":false,\"error\":\"%s\"}", err);
      reply(c, 400, "application/json", body);
    } else {
      reply(c, 200, "application/json", body);
    }
  } else if (!strcmp(path, "/cgi-bin/ctl") || !strcmp(path, "/cgi-bin/webui")) {
    legacy(c, q);
  } else if (!strcmp(path, "/")) {
    reply(c, 200, "text/plain", "camd: see /api?cmd=status\n");
  } else {
    reply(c, 404, "text/plain", "not found\n");
  }
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  int s = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons(PORT);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) {
    logf_("bind/listen failed (%d)", errno);
    return 1;
  }

  /* Saved settings, then day defaults; lights off. */
  conf_load();
  irled_set(0);
  filter_set(1);
  light_init();

  ptz_init();
  logf_("camd listening on %d", PORT);

  for (;;) {
    struct pollfd pf = {s, POLLIN, 0};
    int r = poll(&pf, 1, 100);
    if (moving && now_ms() > move_deadline) ptz_stop();  /* dead-man: release was lost */
    if (r <= 0) continue;
    int c = accept(s, NULL, NULL);
    if (c < 0) continue;
    struct tv32 to = {2, 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof to);
    handle(c);
    close(c);
  }
}
