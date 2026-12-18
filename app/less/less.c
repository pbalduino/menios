#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct pager {
  FILE* input;
  char* rows;
  size_t count, capacity, width;
  bool wrapped, eof;
  unsigned tab_spaces;
};

// Keep visited screen rows for backward navigation, filling from the pipe on demand.
static int fill(struct pager* p, size_t wanted) {
  while(p->count < wanted && !p->eof) {
    size_t stride = p->width + 1;
    if(p->count == p->capacity) {
      if(p->capacity > SIZE_MAX / stride / 2) { errno = ENOMEM; return -1; }
      size_t capacity = p->capacity ? p->capacity * 2 : 32;
      char* data = realloc(p->rows, capacity * stride);
      if(!data) { return -1; }
      p->rows = data;
      p->capacity = capacity;
    }
    char* row = p->rows + p->count * stride;
    size_t used = 0;
    while(used < p->width) {
      int c;
      if(p->tab_spaces) { c = ' '; --p->tab_spaces; }
      else {
        c = fgetc(p->input);
        if(c == EOF) {
          if(ferror(p->input)) { return -1; }
          p->eof = true;
          break;
        }
        if(c == '\r') { continue; }
        if(c == '\t') {
          p->tab_spaces = 7 - used % 8;
          c = ' ';
        }
      }
      if(c == '\n') {
        if(p->wrapped) { p->wrapped = false; continue; }
        break;
      }
      p->wrapped = false;
      row[used++] = c < 32 || c == 127 ? '?' : (char)c;
    }
    if(used || !p->eof) {
      row[used] = 0;
      p->count++;
    }
    p->wrapped = used == p->width;
  }
  return 0;
}

static int display(const struct pager* p, size_t top, size_t height) {
  if(fputs("\033[2J\033[H", stdout) == EOF) { return -1; }
  for(size_t i = top; i < p->count && i < top + height; i++) {
    if(puts(p->rows + i * (p->width + 1)) == EOF) { return -1; }
  }
  size_t end = p->count < top + height ? p->count : top + height;
  if(printf("less %lu-%lu%s  Space/Enter forward  b back  q quit",
            (unsigned long)(p->count ? top + 1 : 0), (unsigned long)end, p->eof && end == p->count ? " (END)" : "") < 0) { return -1; }
  return fflush(stdout);
}

static int page(FILE* input, int keyboard, struct winsize ws) {
  struct pager p = {.input = input, .width = ws.ws_col > 1 ? ws.ws_col - 1 : 1};
  size_t top = 0, height = ws.ws_row > 1 ? ws.ws_row - 1 : 1;
  int result = 0;
  for(;;) {
    if(fill(&p, top + height) || display(&p, top, height)) { result = -1; break; }
    char key;
    ssize_t n;
    do { n = read(keyboard, &key, 1); } while(n < 0 && errno == EINTR);
    if(n < 0) { result = -1; break; }
    if(!n || key == 'q' || key == 'Q' || key == 3) { break; }
    if(key == 'b') {
      top = top > height ? top - height : 0;
    } else if(key == ' ' || key == '\r' || key == '\n') {
      size_t next = top + (key == ' ' ? height : 1);
      if(fill(&p, next + 1)) { result = -1; break; }
      if(next < p.count) { top = next; }
    }
  }
  free(p.rows);
  return result;
}

int main(int argc, char** argv) {
  if(argc > 2) { fprintf(stderr, "usage: less [file]\n"); return 1; }
  struct winsize ws;
  if(ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) < 0) {
    // Redirected output must remain byte-for-byte identical to the input.
    char* args[] = {"cat", argc == 2 && strcmp(argv[1], "-") ? argv[1] : NULL, NULL};
    execv("/bin/cat", args);
    perror("less: /bin/cat");
    return 1;
  }
  FILE* input = stdin;
  if(argc == 2 && strcmp(argv[1], "-")) {
    input = fopen(argv[1], "r");
    if(!input) { perror("less"); return 1; }
  } else if(isatty(STDIN_FILENO)) {
    fprintf(stderr, "usage: less FILE or COMMAND | less\n");
    return 1;
  }
  int keyboard = open("/dev/tty0", O_RDONLY);
  if(keyboard < 0 || ioctl(keyboard, MENIOS_TTY_CLAIM, NULL) < 0) {
    perror("less: console");
    if(keyboard >= 0) { close(keyboard); }
    if(input != stdin) { fclose(input); }
    return 1;
  }
  int result = page(input, keyboard, ws);
  if(result < 0) { perror("less"); }
  fputs("\033[2J\033[H", stdout);
  fflush(stdout);
  ioctl(keyboard, MENIOS_TTY_RELEASE, NULL);
  close(keyboard);
  if(input != stdin) { fclose(input); }
  return result < 0;
}
