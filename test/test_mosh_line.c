#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#include <unity.h>

#define MOSH_TEST

#define MOSH_CAPTURE_CAPACITY 4096

long mosh_test_syscall0(long number);
long mosh_test_syscall1(long number, long arg1);
long mosh_test_syscall3(long number, long arg1, long arg2, long arg3);
void mosh_test_set_env(char** envp);

static char   g_capture[MOSH_CAPTURE_CAPACITY];
static size_t g_capture_length;
static const char* g_listdir_response;
static size_t g_listdir_response_len;
static long g_listdir_error;
static const char* g_listdir_sequence[8];
static size_t g_listdir_sequence_lengths[8];
static size_t g_listdir_sequence_count;
static size_t g_listdir_sequence_index;

static void reset_capture(void) {
  g_capture_length = 0;
  memset(g_capture, 0, sizeof(g_capture));
}

static void set_listdir_response(const char* data) {
  g_listdir_response = data;
  g_listdir_response_len = data ? strlen(data) : 0;
  g_listdir_error = 0;
  g_listdir_sequence_count = 0;
  g_listdir_sequence_index = 0;
}

static void set_listdir_sequence(const char* const* entries, size_t count) {
  if(count > (sizeof(g_listdir_sequence) / sizeof(g_listdir_sequence[0]))) {
    count = sizeof(g_listdir_sequence) / sizeof(g_listdir_sequence[0]);
  }
  for(size_t i = 0; i < count; i++) {
    g_listdir_sequence[i] = entries[i];
    g_listdir_sequence_lengths[i] = entries[i] ? strlen(entries[i]) : 0;
  }
  g_listdir_sequence_count = count;
  g_listdir_sequence_index = 0;
  if(count > 0) {
    g_listdir_response = g_listdir_sequence[0];
    g_listdir_response_len = g_listdir_sequence_lengths[0];
  } else {
    g_listdir_response = NULL;
    g_listdir_response_len = 0;
  }
  g_listdir_error = 0;
}

static void set_listdir_error(long err) {
  g_listdir_response = NULL;
  g_listdir_response_len = 0;
  g_listdir_error = err;
  g_listdir_sequence_count = 0;
  g_listdir_sequence_index = 0;
}

void mosh_test_write_bytes(int fd, const char* data, size_t length) {
  (void)fd;
  if(data == NULL || length == 0) {
    return;
  }
  if(length > MOSH_CAPTURE_CAPACITY - g_capture_length) {
    length = MOSH_CAPTURE_CAPACITY - g_capture_length;
  }
  if(length == 0) {
    return;
  }
  memcpy(&g_capture[g_capture_length], data, length);
  g_capture_length += length;
}

static const char* path_directories[4];
static const char* path_listings[4];
static const char* executable_paths[8];
static size_t executable_offset;

static int completion_open(const char* path, int flags, ...) {
  (void)flags;
  for(size_t i = 0; i < 8; i++) {
    if(executable_paths[i] && strcmp(path, executable_paths[i]) == 0) {
      executable_offset = 0;
      return 1234;
    }
  }
  return -1;
}

static ssize_t completion_read(int fd, void* buffer, size_t length) {
  static const unsigned char elf[64] = {
    0x7f, 'E', 'L', 'F', 2, 1, [16] = 2, [18] = 62
  };
  if(fd != 1234 || executable_offset >= sizeof(elf)) {
    return 0;
  }
  size_t left = sizeof(elf) - executable_offset;
  if(length > left) { length = left; }
  memcpy(buffer, elf + executable_offset, length);
  executable_offset += length;
  return (ssize_t)length;
}

static int completion_close(int fd) { (void)fd; return 0; }
#define open completion_open
#define read completion_read
#define close completion_close
#include "../app/mosh/mosh.c"
#undef open
#undef read
#undef close

static void feed_input(const char* data, size_t length) {
  memcpy(pending_input, data, length);
  pending_length = length;
  pending_offset = 0;
}

#define RUN_CMD_BUFFER 512

static int run_shell_command(const char* line) {
  char buffer[RUN_CMD_BUFFER];
  memset(buffer, 0, sizeof(buffer));
  strncpy(buffer, line, sizeof(buffer) - 1);
  return launch_command(buffer);
}

long mosh_test_syscall0(long number) {
  (void)number;
  return 0;
}

long mosh_test_syscall1(long number, long arg1) {
  (void)number;
  (void)arg1;
  return 0;
}

long mosh_test_syscall2(long number, long arg1, long arg2) {
  (void)number;
  (void)arg1;
  (void)arg2;
  return 0;
}

long mosh_test_syscall3(long number, long arg1, long arg2, long arg3) {
  if(number == SYS_LISTDIR) {
    for(size_t i = 0; i < 4; i++) {
      if(path_directories[i] && strcmp((const char*)arg1, path_directories[i]) == 0) {
        size_t length = strlen(path_listings[i]);
        if(length > (size_t)arg3) { length = (size_t)arg3; }
        memcpy((void*)arg2, path_listings[i], length);
        return (long)length;
      }
    }
    if(strcmp((const char*)arg1, "/bin") == 0) {
      return 0;
    }
    if(g_listdir_error != 0) {
      return g_listdir_error;
    }
    const char* response = g_listdir_response;
    size_t response_len = g_listdir_response_len;
    if(g_listdir_sequence_count > 0) {
      size_t idx = g_listdir_sequence_index;
      if(idx >= g_listdir_sequence_count) {
        idx = g_listdir_sequence_count - 1;
      }
      response = g_listdir_sequence[idx];
      response_len = g_listdir_sequence_lengths[idx];
      if(g_listdir_sequence_index + 1 < g_listdir_sequence_count) {
        g_listdir_sequence_index++;
      }
    }
    if(response && arg2 != 0 && arg3 > 0) {
      size_t copy_len = response_len;
      if(copy_len > (size_t)arg3) {
        copy_len = (size_t)arg3;
      }
      memcpy((void*)arg2, response, copy_len);
    }
    return (long)response_len;
  }

  (void)arg1;
  (void)arg2;
  (void)arg3;
  return 0;
}

static int capture_contains(const char* text) {
  size_t needle_len = strlen(text);
  if(needle_len == 0 || g_capture_length < needle_len) {
    return 0;
  }
  for(size_t i = 0; i <= g_capture_length - needle_len; i++) {
    if(memcmp(&g_capture[i], text, needle_len) == 0) {
      return 1;
    }
  }
  return 0;
}

void setUp(void) {
  reset_capture();
  memset(path_directories, 0, sizeof(path_directories));
  memset(path_listings, 0, sizeof(path_listings));
  memset(executable_paths, 0, sizeof(executable_paths));
  mosh_test_set_env(NULL);
  set_listdir_response(NULL);
  str_copy(current_directory, sizeof(current_directory), "/");
  mosh_test_reset_sigint();
  shell_install_signal_handlers();
}

void tearDown(void) {}

void test_default_environment_provides_path(void);
void test_pwd_builtin_prints_path(void);
void test_echo_builtin_emits_arguments(void);
void test_env_set_expands_allocation(void);
void test_ctrl_a_moves_cursor_to_start(void);
void test_ctrl_e_moves_cursor_to_end(void);
void test_delete_key_removes_character_at_cursor(void);
void test_ctrl_l_clears_screen(void);
void test_history_arrow_recalls_last_entry(void);
void test_history_cursor_resets_between_reads(void);
void test_tab_completion_single_match(void);
void test_tab_completion_directory_appends_slash(void);
void test_tab_completion_partial_extension(void);
void test_tab_completion_no_match_beeps(void);
void test_tab_completion_cycles_directories(void);
void test_tab_completion_resets_after_edit(void);
void test_tab_completion_handles_no_match_after_edit(void);
void test_tab_completion_cd_ignores_files(void);
void test_tab_completion_cd_cycling_skips_files(void);
void test_tab_completion_non_cd_includes_files(void);
void test_reverse_search_returns_latest_match(void);
void test_reverse_search_repeat_advances(void);
void test_reverse_search_no_match_beeps(void);
void test_reverse_search_cancel_restores_line(void);
void test_ctrl_c_clears_line(void);

void test_backspace_redraws_with_carriage_return(void) {
  line_state_t state;
  char buffer[32];

  line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));
  reset_capture();

  line_insert_char(&state, 'h');
  line_insert_char(&state, 'i');
  reset_capture();

  line_backspace(&state);

  TEST_ASSERT_TRUE_MESSAGE(capture_contains("\r" MOSH_PROMPT),
                           "Backspace should redraw prompt starting with carriage return");
}

void test_delete_at_cursor_updates_buffer(void) {
  line_state_t state;
  char buffer[32];

  line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));
  line_insert_char(&state, 'a');
  line_insert_char(&state, 'b');
  line_insert_char(&state, 'c');
  line_cursor_left(&state);

  line_delete_at_cursor(&state);

  TEST_ASSERT_EQUAL_STRING("ab", state.buffer);
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(2, state.length, "Delete should shrink line length");
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(2, state.cursor, "Delete keeps cursor at deletion point");
}

void test_history_navigation_restores_last_entry(void) {
  history_reset();
  history_add("first");
  history_add("second");

  line_state_t state;
  char buffer[32];

  line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));

  history_load_into(&state, history_length - 1);

  TEST_ASSERT_EQUAL_STRING("second", state.buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("second"), state.length);
  TEST_ASSERT_EQUAL_UINT64(state.length, state.cursor);
}

void test_hide_caret_restores_character(void) {
  line_state_t state;
  char buffer[32];

  line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));
  line_insert_char(&state, 'x');
  line_cursor_left(&state);
  state.caret_visible = true;
  reset_capture();

  line_hide_caret(&state);

  TEST_ASSERT_FALSE(state.caret_visible);
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("x"),
                           "Hiding caret should rewrite underlying character");
}

void test_default_environment_provides_path(void) {
  mosh_test_set_env(NULL);
  TEST_ASSERT_EQUAL_STRING("/", env_get("PWD"));
  TEST_ASSERT_EQUAL_STRING("/", env_get("HOME"));
  TEST_ASSERT_EQUAL_STRING("/bin:/usr/bin:/usr/local/bin:/sbin:/usr/sbin:/usr/local/sbin", env_get("PATH"));
}

static void test_variable_expansion_long_braced_literal(void) {
  const char* input = "echo ${ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789} tail";
  char output[128];
  bool ok = shell_expand_variables(input, output, sizeof(output));
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL_STRING(input, output);
}

static void test_variable_expansion_long_unbraced_literal(void) {
  const char* input = "echo $ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 tail";
  char output[128];
  bool ok = shell_expand_variables(input, output, sizeof(output));
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL_STRING(input, output);
}

void test_bounded_append_accepts_exact_fit(void) {
  char buffer[5] = "ab";
  TEST_ASSERT_TRUE(str_append_checked(buffer, sizeof(buffer), "cd"));
  TEST_ASSERT_EQUAL_STRING("abcd", buffer);
  TEST_ASSERT_TRUE(str_append_checked(buffer, sizeof(buffer), ""));
}

void test_bounded_append_rejects_overflow_without_mutation(void) {
  char buffer[5] = "ab";
  TEST_ASSERT_FALSE(str_append_checked(buffer, sizeof(buffer), "cde"));
  TEST_ASSERT_EQUAL_STRING("ab", buffer);
  TEST_ASSERT_FALSE(str_append_checked(buffer, 0, "c"));
  char unterminated[2] = {'a', 'b'};
  TEST_ASSERT_FALSE(str_append_checked(unterminated, sizeof(unterminated), "c"));
  TEST_ASSERT_EQUAL_MEMORY("ab", unterminated, sizeof(unterminated));
}


static void path_fixture(void) {
  static char* env[] = { "PATH=/missing:/bin:/tools:/bin", NULL };
  mosh_test_set_env(env);
  path_directories[0] = "/bin";
  path_listings[0] = "malloc_stress\nmanual.txt\nmap/\nECHO\n";
  path_directories[1] = "/tools";
  path_listings[1] = "malloc_stats\nmalloc_stress\n";
  path_directories[2] = "/missing";
  path_listings[2] = "";
  executable_paths[0] = "/bin/malloc_stress";
  executable_paths[1] = "/tools/malloc_stats";
  executable_paths[2] = "/tools/malloc_stress";
  executable_paths[3] = "/bin/ECHO";
}

void test_command_completion_searches_all_path_entries_and_deduplicates(void) {
  path_fixture();
  char buffer[128];
  line_state_t state;
  line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));
  line_replace_range(&state, 0, 0, "ma");
  TEST_ASSERT_TRUE(line_attempt_completion(&state));
  TEST_ASSERT_EQUAL_STRING("malloc_st", buffer);
  TEST_ASSERT_EQUAL_UINT(2, completion_ctx.match_count);
  TEST_ASSERT_TRUE(line_attempt_completion(&state));
  TEST_ASSERT_EQUAL_STRING("malloc_stats", buffer);
  TEST_ASSERT_TRUE(line_attempt_completion(&state));
  TEST_ASSERT_EQUAL_STRING("malloc_stress", buffer);
}

void test_command_completion_after_operators_preserves_prefix(void) {
  path_fixture();
  const char* prefixes[] = { "", "  ", "echo x | ", "false || ", "true && ", "pwd; " };
  for(size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
    char buffer[128], expected[128];
    line_state_t state;
    line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));
    str_copy(expected, sizeof(expected), prefixes[i]);
    str_append_checked(expected, sizeof(expected), "ec");
    line_replace_range(&state, 0, 0, expected);
    TEST_ASSERT_TRUE(line_attempt_completion(&state));
    str_copy(expected, sizeof(expected), prefixes[i]);
    str_append_checked(expected, sizeof(expected), "ECHO");
    TEST_ASSERT_EQUAL_STRING(expected, buffer);
  }
}

void test_path_completion_keeps_arguments_and_explicit_paths_local(void) {
  path_fixture();
  set_listdir_response("malloc_local\n");
  const char* inputs[] = { "cat mal", "./mal", "echo x > mal" };
  const char* expected[] = { "cat /malloc_local", "./malloc_local", "echo x > /malloc_local" };
  for(size_t i = 0; i < 3; i++) {
    char buffer[128];
    line_state_t state;
    line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));
    line_replace_range(&state, 0, 0, inputs[i]);
    TEST_ASSERT_TRUE(line_attempt_completion(&state));
    TEST_ASSERT_EQUAL_STRING(expected[i], buffer);
  }
}

void test_path_completion_handles_relative_empty_and_long_components(void) {
  static char path[512];
  static char* env[] = { path, NULL };
  memset(path, 'x', sizeof(path));
  memcpy(path, "PATH=", 5);
  strcpy(path + 350, ":tools:");
  mosh_test_set_env(env);
  str_copy(current_directory, sizeof(current_directory), "/home");
  path_directories[0] = "/home/tools";
  path_listings[0] = "run_one\n";
  path_directories[1] = "/home";
  path_listings[1] = "run_two\n";
  executable_paths[0] = "/home/tools/run_one";
  executable_paths[1] = "/home/run_two";
  char buffer[128];
  line_state_t state;
  line_state_init(&state, MOSH_PROMPT, buffer, sizeof(buffer));
  line_replace_range(&state, 0, 0, "run");
  TEST_ASSERT_TRUE(line_attempt_completion(&state));
  TEST_ASSERT_EQUAL_STRING("run_", buffer);
  TEST_ASSERT_EQUAL_UINT(2, completion_ctx.match_count);
}

static void test_alias_lifecycle(void) {
  char line[256]="short -c 4 | short -n";
  TEST_ASSERT_EQUAL_INT(0,alias_command("short='netctl ping'",false));
  TEST_ASSERT_TRUE(expand_aliases(line,sizeof(line)));
  TEST_ASSERT_EQUAL_STRING("netctl ping -c 4 | netctl ping -n",line);
  TEST_ASSERT_EQUAL_INT(0,alias_command("short=other",false));
  TEST_ASSERT_EQUAL_INT(0,alias_command("other=short",false));
  strcpy(line,"short");
  TEST_ASSERT_FALSE(expand_aliases(line,sizeof(line)));
  TEST_ASSERT_EQUAL_INT(1,alias_command("short='broken",false));
  TEST_ASSERT_EQUAL_INT(0,alias_command("short",true));
  TEST_ASSERT_EQUAL_INT(0,alias_command("other",true));
}
static void test_unicode_line_editing(void) {
  char buffer[32];
  line_state_t state;
  line_state_init(&state, "", buffer, sizeof(buffer));
  TEST_ASSERT_TRUE(line_replace_range(&state, 0, 0, "A猫é"));
  TEST_ASSERT_EQUAL_UINT(4, state.rendered_length);
  line_cursor_left(&state);
  TEST_ASSERT_EQUAL_UINT(4, state.cursor);
  line_backspace(&state);
  TEST_ASSERT_EQUAL_STRING("Aé", buffer);
  line_cursor_right(&state);
  TEST_ASSERT_EQUAL_UINT(3, state.cursor);
  line_cursor_left(&state);
  line_delete_at_cursor(&state);
  TEST_ASSERT_EQUAL_STRING("A", buffer);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_unicode_line_editing);
  RUN_TEST(test_alias_lifecycle);
  RUN_TEST(test_command_completion_searches_all_path_entries_and_deduplicates);
  RUN_TEST(test_command_completion_after_operators_preserves_prefix);
  RUN_TEST(test_path_completion_keeps_arguments_and_explicit_paths_local);
  RUN_TEST(test_path_completion_handles_relative_empty_and_long_components);
  RUN_TEST(test_bounded_append_accepts_exact_fit);
  RUN_TEST(test_bounded_append_rejects_overflow_without_mutation);

  RUN_TEST(test_backspace_redraws_with_carriage_return);
  RUN_TEST(test_delete_at_cursor_updates_buffer);
  RUN_TEST(test_history_navigation_restores_last_entry);
  RUN_TEST(test_hide_caret_restores_character);
  RUN_TEST(test_default_environment_provides_path);
  RUN_TEST(test_pwd_builtin_prints_path);
  RUN_TEST(test_echo_builtin_emits_arguments);
  RUN_TEST(test_env_set_expands_allocation);
  RUN_TEST(test_ctrl_a_moves_cursor_to_start);
  RUN_TEST(test_ctrl_e_moves_cursor_to_end);
  RUN_TEST(test_delete_key_removes_character_at_cursor);
  RUN_TEST(test_ctrl_l_clears_screen);
  RUN_TEST(test_history_arrow_recalls_last_entry);
  RUN_TEST(test_history_cursor_resets_between_reads);
  RUN_TEST(test_tab_completion_single_match);
  RUN_TEST(test_tab_completion_directory_appends_slash);
  RUN_TEST(test_tab_completion_partial_extension);
  RUN_TEST(test_tab_completion_no_match_beeps);
  RUN_TEST(test_tab_completion_cycles_directories);
  RUN_TEST(test_tab_completion_resets_after_edit);
  RUN_TEST(test_tab_completion_handles_no_match_after_edit);
  RUN_TEST(test_tab_completion_cd_ignores_files);
  RUN_TEST(test_tab_completion_cd_cycling_skips_files);
  RUN_TEST(test_tab_completion_non_cd_includes_files);
  RUN_TEST(test_reverse_search_returns_latest_match);
  RUN_TEST(test_reverse_search_repeat_advances);
  RUN_TEST(test_reverse_search_no_match_beeps);
  RUN_TEST(test_reverse_search_cancel_restores_line);
  RUN_TEST(test_ctrl_c_clears_line);
  RUN_TEST(test_variable_expansion_long_braced_literal);
  RUN_TEST(test_variable_expansion_long_unbraced_literal);

  return UNITY_END();
}

void test_pwd_builtin_prints_path(void) {
  static char pwd_entry[64] = "PWD=/";
  static char* envp[] = { pwd_entry, NULL };
  mosh_test_set_env(envp);
  TEST_ASSERT_EQUAL_INT(0, run_shell_command("cd /system"));
  reset_capture();
  TEST_ASSERT_EQUAL_INT(0, run_shell_command("pwd"));
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("/system\n"),
                           "pwd builtin should print PWD env value");
}

void test_echo_builtin_emits_arguments(void) {
  reset_capture();
  TEST_ASSERT_EQUAL_INT(0, run_shell_command("echo hello world"));
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("hello world\n"),
                           "echo builtin should print arguments");
}

void test_env_set_expands_allocation(void) {
  static char pwd_entry[] = "PWD=/";
  static char* envp[] = { pwd_entry, NULL };
  mosh_test_set_env(envp);

  const char* before = env_get("PWD");
  TEST_ASSERT_NOT_NULL(before);

  TEST_ASSERT_EQUAL_INT(0, run_shell_command("cd /system/path"));

  const char* after = env_get("PWD");
  TEST_ASSERT_NOT_NULL(after);
  TEST_ASSERT_EQUAL_STRING("/system/path", after);
  TEST_ASSERT_NOT_EQUAL(before, after);
}

void test_ctrl_a_moves_cursor_to_start(void) {
  reset_capture();
  history_reset();
  const char sequence[] = { 'a', 'b', 0x01, 'z', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_UINT64(3, len);
  TEST_ASSERT_EQUAL_STRING("zab", buffer);
}

void test_ctrl_e_moves_cursor_to_end(void) {
  reset_capture();
  history_reset();
  const char sequence[] = { 'a', 'b', 0x01, 0x05, 'x', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_UINT64(3, len);
  TEST_ASSERT_EQUAL_STRING("abx", buffer);
}

void test_delete_key_removes_character_at_cursor(void) {
  reset_capture();
  history_reset();
  const char sequence[] = {
    'a', 'b', 'c',
    '\x1b', '[', 'D',
    '\x1b', '[', '3', '~',
    '\n'
  };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_UINT64(strlen("ab"), len);
  TEST_ASSERT_EQUAL_STRING("ab", buffer);
}

void test_ctrl_l_clears_screen(void) {
  reset_capture();
  history_reset();
  const char sequence[] = { 'a', 'b', 0x0c, '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_UINT64(2, len);
  TEST_ASSERT_EQUAL_STRING("ab", buffer);
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("\x1b[2J\x1b[H"),
                           "Ctrl+L should emit clear-screen sequence");
}

void test_history_arrow_recalls_last_entry(void) {
  reset_capture();
  history_reset();
  history_add("ls");
  history_add("echo hi");
  const char sequence[] = { '\x1b', '[', 'A', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_UINT64(strlen("echo hi"), len);
  TEST_ASSERT_EQUAL_STRING("echo hi", buffer);
}

void test_history_cursor_resets_between_reads(void) {
  reset_capture();
  history_reset();
  history_add("first");
  history_add("second");

  const char seq1[] = { '\x1b', '[', 'A', '\n' };
  feed_input(seq1, sizeof(seq1));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("second", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("second"), len);

  const char seq2[] = { '\x1b', '[', 'A', '\n' };
  feed_input(seq2, sizeof(seq2));
  len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("second", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("second"), len);
}

void test_tab_completion_single_match(void) {
  reset_capture();
  history_reset();
  set_listdir_response("foo\nbar\n");
  const char sequence[] = { 'f', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("/foo", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("/foo"), len);
}

void test_tab_completion_directory_appends_slash(void) {
  reset_capture();
  history_reset();
  set_listdir_response("kernel/\n");
  const char sequence[] = { 's', 'r', 'c', '/', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[64];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("src/kernel", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("src/kernel"), len);
}

void test_tab_completion_partial_extension(void) {
  reset_capture();
  history_reset();
  set_listdir_response("foo\nfoobar\n");
  const char sequence[] = { 'f', 'o', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("/foo", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("/foo"), len);
}

void test_tab_completion_no_match_beeps(void) {
  reset_capture();
  history_reset();
  set_listdir_response("bar\nbaz\n");
  const char sequence[] = { 'x', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("x", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("x"), len);
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("\a"),
                           "No completion should emit a bell");
}

void test_tab_completion_cycles_directories(void) {
  reset_capture();
  history_reset();
  str_copy(current_directory, sizeof(current_directory), "/");
  set_listdir_response("bin/\ntmp/\n");
  const char sequence[] = { 'c', 'd', ' ', '\t', '\t', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("cd /bin", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("cd /bin"), len);
}

void test_tab_completion_resets_after_edit(void) {
  reset_capture();
  history_reset();
  str_copy(current_directory, sizeof(current_directory), "/");
  const char* responses[] = { "bin/\ntmp/\n", "alpha/\nbeta/\n" };
  set_listdir_sequence(responses, 2);
  const char sequence[] = { 'c', 'd', ' ', '\t', '\t', '/', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[64];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("cd /tmp/alpha", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("cd /tmp/alpha"), len);
}

void test_tab_completion_handles_no_match_after_edit(void) {
  reset_capture();
  history_reset();
  str_copy(current_directory, sizeof(current_directory), "/");
  const char* responses[] = { "bin/\ntmp/\n", "" };
  set_listdir_sequence(responses, 2);
  const char sequence[] = { 'c', 'd', ' ', '\t', '\t', 'z', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[64];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("cd /tmpz", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("cd /tmpz"), len);
}

void test_tab_completion_cd_ignores_files(void) {
  reset_capture();
  history_reset();
  str_copy(current_directory, sizeof(current_directory), "/");
  set_listdir_response("bin/\nREADME\n");
  const char sequence[] = { 'c', 'd', ' ', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("cd /bin", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("cd /bin"), len);
}

void test_tab_completion_cd_cycling_skips_files(void) {
  reset_capture();
  history_reset();
  str_copy(current_directory, sizeof(current_directory), "/");
  set_listdir_response("bin/\nmotd\ntmp/\n");
  const char sequence[] = { 'c', 'd', ' ', '\t', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("cd /tmp", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("cd /tmp"), len);
}

void test_tab_completion_non_cd_includes_files(void) {
  reset_capture();
  history_reset();
  str_copy(current_directory, sizeof(current_directory), "/");
  set_listdir_response("bin/\nmotd\n");
  const char sequence[] = { 'c', 'a', 't', ' ', 'm', '\t', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("cat /motd", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("cat /motd"), len);
}

void test_reverse_search_returns_latest_match(void) {
  reset_capture();
  history_reset();
  history_add("ls /bin");
  history_add("echo hi");
  history_add("ls /tmp");

  const char sequence[] = { 0x12, 'l', 's', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[64];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("ls /tmp", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("ls /tmp"), len);
}

void test_reverse_search_repeat_advances(void) {
  reset_capture();
  history_reset();
  history_add("ls /bin");
  history_add("echo hi");
  history_add("ls /tmp");

  const char sequence[] = { 0x12, 'l', 's', 0x12, '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[64];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("ls /bin", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("ls /bin"), len);
}

void test_reverse_search_no_match_beeps(void) {
  reset_capture();
  history_reset();
  history_add("echo hi");
  history_add("ls /tmp");

  const char sequence[] = { 0x12, 'z', '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[64];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_UINT64(0, len);
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("\a"),
                           "Failed reverse search should beep");
}

void test_reverse_search_cancel_restores_line(void) {
  reset_capture();
  history_reset();
  history_add("ls /bin");
  history_add("ls /tmp");

  const char sequence[] = { 'e', 'c', 'h', 'o', ' ', 'h', 'i', 0x12, 'l', 0x07, '\n' };
  feed_input(sequence, sizeof(sequence));
  char buffer[64];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_STRING("echo hi", buffer);
  TEST_ASSERT_EQUAL_UINT64(strlen("echo hi"), len);
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("\a"),
                           "Cancel should emit a bell");
}

void test_ctrl_c_clears_line(void) {
  reset_capture();
  history_reset();
  const char sequence[] = { 'l', 's', 0x03 };
  feed_input(sequence, sizeof(sequence));
  char buffer[32];
  size_t len = read_line(MOSH_PROMPT, buffer, sizeof(buffer));
  TEST_ASSERT_EQUAL_UINT64(0, len);
  TEST_ASSERT_EQUAL_CHAR('\0', buffer[0]);
  TEST_ASSERT_TRUE_MESSAGE(capture_contains("^C\n"),
                           "Ctrl+C should print caret notation");
}
