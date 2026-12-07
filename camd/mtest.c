/* mtest: probe the ak-motor driver.  mtest DEV CMD [ARG] [READ_MS]
 *   CMD: speed N | cw N | ccw N | sleep MS
 * Several commands can be chained:  mtest /dev/ak-motor0 speed 60 cw 400 sleep 500 cw 0 read 300
 * "read MS" dumps whatever the driver returns from read() within MS ms (as 32-bit words). */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>

#define M_SPEED 0x40046d0b
#define M_CW    0x40046d0d
#define M_CCW   0x40046d0e
#define M_STOP  0x40046d10

static long ms(void) { struct timeval t; gettimeofday(&t, NULL); return t.tv_sec * 1000L + t.tv_usec / 1000; }

int main(int argc, char **argv) {
  if (argc < 3) { fprintf(stderr, "usage\n"); return 2; }
  int fd = open(argv[1], O_RDWR | O_NONBLOCK);
  if (fd < 0) { perror("open"); return 1; }
  long t0 = ms();
  for (int i = 2; i < argc; i += 2) {
    const char *c = argv[i];
    int v = i + 1 < argc ? atoi(argv[i + 1]) : 0;
    int r = 0;
    if (!strcmp(c, "speed")) r = ioctl(fd, M_SPEED, &v);
    else if (!strcmp(c, "cw")) r = ioctl(fd, M_CW, &v);
    else if (!strcmp(c, "ccw")) r = ioctl(fd, M_CCW, &v);
    else if (!strcmp(c, "stop")) r = ioctl(fd, M_STOP, &v);
    else if (!strcmp(c, "sleep")) usleep(v * 1000);
    else if (!strcmp(c, "read")) {
      long end = ms() + v;
      while (ms() < end) {
        fd_set f; FD_ZERO(&f); FD_SET(fd, &f);
        struct timeval tv = {0, 20000};
        if (select(fd + 1, &f, NULL, NULL, &tv) > 0) {
          int buf[16]; int n = read(fd, buf, sizeof buf);
          printf("[%ld ms] read %d bytes:", ms() - t0, n);
          for (int k = 0; k < n / 4; k++) printf(" %d", buf[k]);
          printf("\n");
        }
      }
      continue;
    } else { fprintf(stderr, "bad cmd %s\n", c); return 2; }
    printf("[%ld ms] %s %d -> %d\n", ms() - t0, c, v, r);
  }
  close(fd);
  return 0;
}
