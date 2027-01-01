#include <errno.h>
#include <fcntl.h>
#include "events.h"
#include <stdlib.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static volatile int stopping;

static void stop(int signal_number) { stopping = signal_number; }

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

struct source {
  mouse_state_t state;
  struct source* next;
};

static struct source** lookup(struct source** devices, uint32_t id) {
  while (*devices && (*devices)->state.info.id != id) devices = &(*devices)->next;
  return devices;
}

static void forget(struct source** devices) {
  while (*devices) {
    struct source* next = (*devices)->next;
    free(*devices);
    *devices = next;
  }
}

static int remember(struct source** devices, menios_pointer_device_t info, bool baseline) {
  struct source** slot = lookup(devices, info.id);
  if (*slot) return 0;
  *slot = calloc(1, sizeof(**slot));
  if (!*slot) return -1;
  (*slot)->state.info = info;
  (*slot)->state.baseline = baseline;
  return 0;
}

static int enumerate(int fd, struct source** devices, bool baseline) {
  menios_pointer_device_t info = {0};
  forget(devices);
  while (ioctl(fd, MENIOS_POINTER_NEXT, &info) == 0)
    if (remember(devices, info, baseline) < 0) return -1;
  return errno == ENOENT && *devices ? 0 : -1;
}

static void row(int index, const char* text, unsigned columns) {
  char clipped[200];
  unsigned i = 0;
  while (text[i] && i + 1 < columns && i + 1 < sizeof(clipped)) {
    clipped[i] = (unsigned char)text[i] < 32 || text[i] == 127 ? '?' : text[i];
    ++i;
  }
  clipped[i] = 0;
  printf("\033[%d;1H\033[2K%s", index, clipped);
}

static void render(const mouse_state_t* d, const mouse_history_t* history,
                   int x, int y, struct winsize ws, int log_rows) {
  char line[200];
  snprintf(line, sizeof(line), "%s #%u  %s  [q quit]",
           d->info.transport == MENIOS_POINTER_PS2 ? "PS/2" : "USB", d->info.id, d->info.name);
  row(1, line, ws.ws_col);
  snprintf(line, sizeof(line), "X=%d Y=%d  %s=%d %s=%d  held=0x%x%s%s%s", x, y,
           d->sample.flags & MENIOS_POINTER_ABSOLUTE_X ? "absX" : "dx", d->sample.x,
           d->sample.flags & MENIOS_POINTER_ABSOLUTE_Y ? "absY" : "dy", d->sample.y,
           d->held, d->held & 1 ? " left" : "", d->held & 2 ? " right" : "",
           d->held & 4 ? " middle" : "");
  row(2, line, ws.ws_col);
  int first = (int)history->count - log_rows;
  for (int i = 0; i < log_rows; ++i)
    row(3 + i, first + i < 0 ? "" : history->lines[first + i], ws.ws_col);
  printf("\033[%d;%dH+", y, x);
}

static int display(int fd, struct source** devices, struct winsize ws) {
  struct pollfd watch[] = {{.fd = STDIN_FILENO, .events = POLLIN}, {.fd = fd, .events = POLLIN}};
  mouse_history_t history = {0};
  int log_rows = ws.ws_row / 3;
  if (log_rows > MOUSE_HISTORY) log_rows = MOUSE_HISTORY;
  int first_row = 3 + log_rows;
  int x = ws.ws_col / 2, y = first_row + (ws.ws_row - first_row) / 2;
  struct source* active = *devices;
  fputs("\033[2J", stdout);
  render(&active->state, &history, x, y, ws, log_rows);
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
    printf("\033[%d;%dH ", y, x);
    struct source** slot = lookup(devices, record.id);
    if (record.kind == MENIOS_POINTER_RESYNC) {
      mouse_note(&history, &active->state.info, record.event.time_ns, false, "stream resync");
      if (ioctl(fd, MENIOS_POINTER_SUBSCRIBE, NULL) < 0 || enumerate(fd, devices, true) < 0) return -1;
      active = *devices;
    } else if (record.kind == MENIOS_POINTER_REMOVED) {
      if (*slot) {
        struct source* removed = *slot;
        mouse_note(&history, &removed->state.info, record.event.time_ns, false, "disconnected");
        *slot = removed->next;
        if (active == removed) active = *devices;
        free(removed);
      }
      if (!active && enumerate(fd, devices, false) < 0) return -1;
      if (!active) active = *devices;
    } else {
      if (!*slot) {
        menios_pointer_device_t info;
        if (find_device(fd, record.id, &info) < 0) {
          if (errno != ENOENT) return -1;
        } else if (remember(devices, info, false) < 0) return -1;
      }
      if (*slot && record.kind == MENIOS_POINTER_ADDED)
        mouse_note(&history, &(*slot)->state.info, record.event.time_ns, false, "connected");
      if (*slot && record.kind == MENIOS_POINTER_MOTION) {
        active = *slot;
        mouse_sample(&history, &active->state, &record.event, &x, &y, ws.ws_col, first_row, ws.ws_row);
      }
    }
    render(&active->state, &history, x, y, ws, log_rows);
  }
  return 0;
}

int main(void) {
  int fd = open("/dev/mouse0", O_RDONLY);
  if (fd < 0 || ioctl(fd, MENIOS_POINTER_SUBSCRIBE, NULL) < 0) {
    perror("mouse: pointer interface");
    return 1;
  }
  struct source* devices = NULL;
  if (enumerate(fd, &devices, false) < 0) {
    if (errno == ENOENT) fprintf(stderr, "mouse: no mouse detected\n");
    else perror("mouse: enumerate");
    close(fd);
    return 1;
  }
  struct winsize ws;
  if (!isatty(STDOUT_FILENO) || ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) < 0 ||
      ws.ws_row < 5 || ws.ws_col < 2) {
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
  int result = display(fd, &devices, ws);
  int error = errno;
  forget(&devices);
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
