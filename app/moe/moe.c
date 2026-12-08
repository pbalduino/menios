#include "buffer.h"
#include "input.h"
#include "storage.h"
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>

static volatile int terminating, suspended, resumed;
static int terminal = STDIN_FILENO;
static char frame[40000];
static size_t frame_length;
static size_t top, left, rows, cols;

static void handle_signal(int signo) {
  if(signo == SIGCONT) { resumed = 1; }
  else if(signo == SIGTSTP) { suspended = 1; }
  else { terminating = signo; }
}

static int output(const char* data, size_t length) {
  while(length) {
    ssize_t n = write(STDOUT_FILENO, data, length);
    if(n < 0 && errno == EINTR) { continue; }
    if(n <= 0) { return -1; }
    data += n; length -= (size_t)n;
  }
  return 0;
}

static void append(const char* text) {
  size_t n = strlen(text);
  if(n <= sizeof(frame) - frame_length) {
    memcpy(frame + frame_length, text, n); frame_length += n;
  }
}

static void position(size_t row, size_t col) {
  char sequence[32];
  snprintf(sequence, sizeof(sequence), "\033[%u;%uH", (unsigned)row + 1, (unsigned)col + 1);
  append(sequence);
}

static void clipped(const char* text) {
  for(size_t i = 0; text[i] && i < cols - 1; i++) {
    unsigned char c = text[i];
    if(frame_length < sizeof(frame)) { frame[frame_length++] = c >= 32 && c <= 126 ? c : '?'; }
  }
}

static int render(const moe_buffer_t* b, const char* path, const char* message) {
  size_t height = rows - 2, row = moe_row(b), col = moe_column(b);
  if(row < top) { top = row; }
  if(row >= top + height) { top = row - height + 1; }
  if(col < left) { left = col; }
  if(col >= left + cols - 1) { left = col - (cols - 2); }
  frame_length = 0;
  size_t offset = 0;
  for(size_t r = 0; r < top && offset < b->length; offset++) { r += b->text[offset] == '\n'; }
  for(size_t y = 0; y < height; y++) {
    position(y, 0); append("\033[0m\033[2K");
    size_t x = 0;
    while(offset < b->length && b->text[offset] != '\n') {
      char c = b->text[offset++];
      size_t width = c == '\t' ? MOE_TAB_WIDTH - x % MOE_TAB_WIDTH : 1;
      for(size_t i = 0; i < width; i++, x++) {
        if(x >= left && x < left + cols - 1 && frame_length < sizeof(frame)) {
          frame[frame_length++] = c == '\t' ? ' ' : c;
        }
      }
    }
    if(offset < b->length) { offset++; }
  }
  char status[512];
  snprintf(status, sizeof(status), "moe %s %s  Ln %u Col %u", moe_dirty(b) ? "*" : "-", path,
           (unsigned)row + 1, (unsigned)col + 1);
  position(height, 0); append("\033[7m\033[2K"); clipped(status); append("\033[0m");
  position(height + 1, 0); append("\033[2K");
  clipped(message[0] ? message : "^S Save  ^Q Quit  ^Z Undo  ^D Delete line  Tab Indent  Shift+Tab Unindent");
  /* The framebuffer console moves its logical cursor but has no visible caret.
   * Paint one display cell without inserting a byte into the file buffer. */
  position(row - top, col - left);
  append("\033[7m");
  char caret[2] = {' ', 0};
  if(b->cursor < b->length && b->text[b->cursor] != '\n' && b->text[b->cursor] != '\t') {
    caret[0] = b->text[b->cursor];
  }
  append(caret);
  append("\033[0m");
  position(row - top, col - left);
  return output(frame, frame_length);
}

static void leave_terminal(void) {
  const char restore[] = "\033[0m\033[2J\033[H";
  output(restore, sizeof(restore) - 1);
  ioctl(terminal, MENIOS_TTY_RELEASE, NULL);
}

int main(int argc, char** argv) {
  if(argc != 2 || strlen(argv[1]) + 12 >= MOE_PATH_MAX) {
    fprintf(stderr, "usage: moe FILE (path must leave room for .moeNN.bak)\n"); return 1;
  }
  struct winsize ws;
  if(ioctl(terminal, TIOCGWINSZ, &ws) < 0 || !isatty(STDOUT_FILENO)) {
    fprintf(stderr, "moe: requires the interactive console\n"); return 1;
  }
  rows = ws.ws_row; cols = ws.ws_col;
  if(rows < 5 || cols < 20 || rows > 100 || cols > 300) {
    fprintf(stderr, "moe: unsupported console size\n"); return 1;
  }
  moe_buffer_t* b = calloc(1, sizeof(*b));
  if(!b) { perror("moe"); return 1; }
  if(moe_load(b, argv[1]) < 0) {
    fprintf(stderr, "moe: cannot open file: %s (ASCII/LF, 64 KiB file, 4 KiB line limits)\n", strerror(errno));
    free(b); return 1;
  }
  signal(SIGINT, handle_signal); signal(SIGTERM, handle_signal);
  signal(SIGTSTP, handle_signal); signal(SIGCONT, handle_signal);
  if(ioctl(terminal, MENIOS_TTY_CLAIM, NULL) < 0) { perror("moe: console busy"); free(b); return 1; }
  const char clear[] = "\033[2J\033[H";
  output(clear, sizeof(clear) - 1);
  char message[512] = {0}, backup[MOE_PATH_MAX] = {0};
  bool confirm = false, redraw = true;
  unsigned decoder = 0, idle = 0;
  int result = 0;
  while(!terminating) {
    if(suspended) {
      suspended = 0;
      leave_terminal();
      kill(getpid(), SIGSTOP);
      resumed = 1;
    }
    if(resumed) {
      resumed = 0;
      if(ioctl(terminal, MENIOS_TTY_CLAIM, NULL) < 0) { result = 1; break; }
      output(clear, sizeof(clear) - 1);
      redraw = true;
    }
    if(redraw && render(b, argv[1], message) < 0) { result = 1; break; }
    redraw = false;
    long byte = __menios_syscall0(SYS_STDIN_POLL);
    if(byte == -EAGAIN) {
      if(++idle >= 200) { decoder = 0; idle = 0; }
      __menios_syscall2(SYS_SLEEP, 1000, 0);
      continue;
    }
    if(byte < 0) { result = 1; break; }
    idle = 0;
    int key = moe_decode((unsigned char)byte, &decoder);
    if(key < 0) { continue; }
    redraw = true;
    if(confirm) {
      confirm = false;
      if(key == 'y' || key == 'Y') { break; }
      message[0] = 0;
      continue;
    }
    message[0] = 0;
    if(key == 17) {
      if(!moe_dirty(b)) { break; }
      confirm = true;
      strcpy(message, "Discard unsaved changes? Y = discard; any other key = keep editing");
    } else if(key == 19) {
      if(moe_save(b, argv[1], backup) < 0) {
        snprintf(message, sizeof(message), "Save FAILED: %s%s%s", strerror(errno),
                 backup[0] ? "; backup: " : "", backup);
      } else {
        snprintf(message, sizeof(message), "Saved%s%s", backup[0] ? "; previous contents: " : "", backup);
      }
    } else if(!moe_key(b, key, rows - 2)) {
      strcpy(message, "Edit refused: 64 KiB file / 4 KiB line limit; content and undo preserved");
    }
  }
  leave_terminal();
  free(b);
  return terminating ? 128 + terminating : result;
}
