extern int exported, leaf_value(void);
extern int optional __attribute__((weak));
int* data_pointer = &exported;
int (*function_pointer)(void) = leaf_value;
static int local = 11;
int* local_pointer = &local;
int check_imports(void) {
  return *data_pointer == 38 && function_pointer() == 45 && leaf_value() == 45 &&
         local_pointer == &local && *local_pointer == 11 && !&optional;
}
