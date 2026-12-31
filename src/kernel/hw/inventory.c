#include <kernel/hw.h>
#include <kernel/console.h>
#include <kernel/heap.h>
#include <string.h>
#include <kernel/mutex.h>

// Hotplug writers and readers share this lock. Procfs snapshots own their bytes.
static kmutex_t inventory_lock;
struct record {
  struct record* next;
  hardware_binding_t binding;
  const char* source;
  char* address;
  char* line;
  size_t length;
};
static struct record* first;
static struct record** tail = &first;
static size_t total;
static bool incomplete;

void hardware_publish(const char* source, const char* address, hardware_binding_t binding,
                      const char* details, ...) {
  va_list args;
  va_start(args, details);
  int detail_size = vsnprintk(NULL, 0, details, args);
  va_end(args);
  const char* name = binding.name ? binding.name : "Unknown";
  const char* driver = binding.driver ? binding.driver : "none";
  size_t address_size = strlen(address) + 1;
  char status[40] = "";
  if(binding.probe_error) { vprintk(status, " probe_error=%d", binding.probe_error); }
  size_t capacity = strlen(source) + address_size + strlen(name) + strlen(driver) +
                    strlen(status) + sizeof("   \n  driver= \n");
  struct record* r = detail_size < 0 ? NULL : kmalloc(sizeof(*r) + address_size + capacity + (size_t)detail_size);
  if(!r) {
    kmutex_lock(&inventory_lock);
    incomplete = true;
    kmutex_unlock(&inventory_lock);
    return;
  }
  r->binding = binding;
  r->source = source;
  r->address = (char*)(r + 1);
  memcpy(r->address, address, address_size);
  r->line = r->address + address_size;
  size_t used = vprintk(r->line, "%s %s  %s", source, address, name);
  size_t header_end = used;
  used += vprintk(r->line + used, "\n  driver=%s%s", driver, status);
  if(detail_size) {
    r->line[used++] = ' ';
    va_start(args, details);
    used += vsnprintk(r->line + used, (size_t)detail_size + 1, details, args);
    va_end(args);
  }
  // Firmware identifiers may contain control characters. Preserve the row boundaries.
  for(size_t i = 0; i < used; i++) {
    unsigned char ch = r->line[i];
    if(i != header_end && (ch < 32 || ch == 127)) { r->line[i] = '?'; }
  }
  r->line[used++] = '\n';
  r->length = used;
  r->next = NULL;
  kmutex_lock(&inventory_lock);
  *tail = r;
  tail = &r->next;
  total += used;
  kmutex_unlock(&inventory_lock);
}

bool hardware_lookup(const char* source, const char* address, hardware_binding_t* binding) {
  kmutex_lock(&inventory_lock);
  for(const struct record* r = first; r; r = r->next) {
    if(!strcmp(r->source, source) && !strcmp(r->address, address)) {
      *binding = r->binding;
      kmutex_unlock(&inventory_lock);
      return true;
    }
  }
  kmutex_unlock(&inventory_lock);
  return false;
}

bool hardware_snapshot(char** out, size_t* size) {
  const char warning[] = "Inventory incomplete: allocation failed\n";
  kmutex_lock(&inventory_lock);
  *size = total + (incomplete ? sizeof(warning) - 1 : 0);
  *out = kmalloc(*size + 1);
  if(!*out) { kmutex_unlock(&inventory_lock); return false; }
  char* cursor = *out;
  for(const struct record* r = first; r; r = r->next) {
    memcpy(cursor, r->line, r->length);
    cursor += r->length;
  }
  if(incomplete) { memcpy(cursor, warning, sizeof(warning)); }
  (*out)[*size] = 0;
  kmutex_unlock(&inventory_lock);
  return true;
}

void hardware_remove(const char *source, const char *address) {
  kmutex_lock(&inventory_lock);
  for (struct record **link = &first; *link; link = &(*link)->next) {
    struct record *r = *link;
    if (strcmp(r->source,source) || strcmp(r->address,address)) continue;
    *link = r->next;
    if (!*link) tail = link;
    total -= r->length;
    kfree(r);
    break;
  }
  kmutex_unlock(&inventory_lock);
}
