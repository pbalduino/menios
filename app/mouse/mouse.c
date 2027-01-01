#include <errno.h>
#include <fcntl.h>
#include <menios/pointer.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static volatile int stopping;

static void stop(int signal_number) { stopping = signal_number; }

static int coordinate(int previous, int32_t value, int absolute, int32_t minimum,
                      int32_t maximum, int first, int last) {
  int64_t next = (int64_t)previous + value;
  if (absolute && maximum > minimum)
    next = first + ((int64_t)value - minimum) * (last - first) / ((int64_t)maximum - minimum);
  return next < first ? first : next > last ? last : (int)next;
}

static int find_device(int fd, uint32_t id, menios_pointer_device_t* device) {
  // NEXT uses an exclusive lower bound. Zero selects the first live mouse.
  device->id = id ? id - 1 : 0;
  if (ioctl(fd, MENIOS_POINTER_NEXT, device) < 0)
    return -1;
  if (id && device->id != id) {
    errno = ENOENT;
    return -1;
  }
  return 0;
}

static void identify(const menios_pointer_device_t* device, int columns) {
  char label[180];
  snprintf(label, sizeof(label), "%s #%u  %s  [q quit]",
           device->transport == MENIOS_POINTER_PS2 ? "PS/2" : "USB", device->id, device->name);
  for (size_t i = 0; label[i]; ++i)
    if ((unsigned char)label[i] < 32 || label[i] == 127) label[i] = '?';
  if ((size_t)columns < sizeof(label)) label[columns - 1] = 0;
  printf("\033[H\033[2K%s", label);
}

static int display(int fd, menios_pointer_device_t device, struct winsize ws) {
  struct pollfd watch[] = {{.fd = STDIN_FILENO, .events = POLLIN}, {.fd = fd, .events = POLLIN}};
  int x = ws.ws_col / 2, y = 2 + (ws.ws_row - 2) / 2;
  fputs("\033[2J", stdout);
  identify(&device, ws.ws_col);
  printf("\033[%d;%dH+", y, x);
  while (!stopping) {
    if (fflush(stdout) < 0) return -1;
    if (poll(watch, 2, 250) < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if ((watch[0].revents | watch[1].revents) & (POLLERR | POLLHUP | POLLNVAL)) {
      errno = EIO;
      return -1;
    }
    if (watch[0].revents & POLLIN) {
      char key;
      ssize_t count = read(STDIN_FILENO, &key, 1);
      if (count < 0) return -1;
      if (!count || key == 'q' || key == 'Q' || key == 27 || key == 3) break;
    }
    if (!(watch[1].revents & POLLIN)) continue;
    menios_pointer_record_t record;
    ssize_t n = read(fd, &record, sizeof(record));
    if (n != sizeof(record)) {
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
      if (n >= 0) errno = EIO;
      return -1;
    }
    if (record.kind != MENIOS_POINTER_MOTION) {
      if (record.kind == MENIOS_POINTER_RESYNC ||
          (record.kind == MENIOS_POINTER_REMOVED && device.id == record.id)) {
        if (find_device(fd, 0, &device) < 0) return -1;
        identify(&device, ws.ws_col);
      }
      continue;
    }
    if (device.id != record.id) {
      menios_pointer_device_t next;
      if (find_device(fd, record.id, &next) < 0) {
        if (errno == ENOENT) continue; // Queued input from a disconnected device.
        return -1;
      }
      device = next;
      identify(&device, ws.ws_col);
    }
    printf("\033[%d;%dH ", y, x);
    x = coordinate(x, record.event.x, record.event.flags & MENIOS_POINTER_ABSOLUTE_X,
                   device.min_x, device.max_x, 1, ws.ws_col - 1);
    y = coordinate(y, record.event.y, record.event.flags & MENIOS_POINTER_ABSOLUTE_Y,
                   device.min_y, device.max_y, 2, ws.ws_row);
    printf("\033[%d;%dH+", y, x);
  }
  return 0;
}

int main(void) {
  int fd = open("/dev/mouse0", O_RDONLY);
  if (fd < 0 || ioctl(fd, MENIOS_POINTER_SUBSCRIBE, NULL) < 0) {
    perror("mouse: pointer interface");
    return 1;
  }
  menios_pointer_device_t device;
  if (find_device(fd, 0, &device) < 0) {
    if (errno == ENOENT) fprintf(stderr, "mouse: no mouse detected\n");
    else perror("mouse: enumerate");
    close(fd);
    return 1;
  }
  struct winsize ws;
  if (!isatty(STDOUT_FILENO) || ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) < 0 ||
      ws.ws_row < 2 || ws.ws_col < 2) {
    fprintf(stderr, "mouse: requires an interactive console\n");
    close(fd);
    return 1;
  }
  signal(SIGINT, stop);
  signal(SIGTERM, stop);
  signal(SIGTSTP, stop);
  if (ioctl(STDIN_FILENO, MENIOS_TTY_CLAIM, NULL) < 0) {
    perror("mouse: claim console");
    close(fd);
    return 1;
  }
  int result = display(fd, device, ws);
  int error = errno;
  fputs("\033[0m\033[2J\033[H", stdout);
  fflush(stdout);
  ioctl(STDIN_FILENO, MENIOS_TTY_RELEASE, NULL);
  close(fd);
  if (result < 0) {
    if (error == ENOENT) fprintf(stderr, "mouse: no mouse detected\n");
    else { errno = error; perror("mouse"); }
    return 1;
  }
  return stopping ? 128 + stopping : 0;
}
