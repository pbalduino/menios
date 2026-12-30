// SPDX-License-Identifier: MIT
#include "kernel/rbtree.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { N = 2048 };
struct item {
  uintptr_t major, minor;
  rb_node_t link;
  unsigned payload;
};
static struct item items[N];
static bool present[N], seen[N];
static unsigned comparisons, rotations, insert_max, erase_max, height_max, lookup_max;
static unsigned repairs[4][2];
void rb_count_erase_case(unsigned kind, unsigned side) { ++repairs[kind][side]; }
void rb_count_rotation(void) { ++rotations; }

static int compare(const rb_node_t* a, const rb_node_t* b, void* context) {
  assert(context == items);
  ++comparisons;
  const struct item* x = RB_ENTRY(a, struct item, link);
  const struct item* y = RB_ENTRY(b, struct item, link);
  if(x->major != y->major) { return x->major < y->major ? -1 : 1; }
  return (x->minor > y->minor) - (x->minor < y->minor);
}

static unsigned walk(rb_node_t* n, rb_node_t* parent, int low, int high,
                     unsigned depth, unsigned* height, unsigned* count) {
  if(!n) { return 1; }
  struct item* entry = RB_ENTRY(n, struct item, link);
  int i = entry - items;
  assert(i > low && i < high && present[i] && !seen[i]);
  assert(entry->payload == 42u + (unsigned)i && n->parent == parent);
  seen[i] = true;
  ++*count;
  if(depth > *height) { *height = depth; }
  assert(n->color == RB_RED || n->color == RB_BLACK);
  if(n->color == RB_RED) { assert(parent && parent->color == RB_BLACK); }
  unsigned left = walk(n->child[0], n, low, i, depth+1, height, count);
  unsigned right = walk(n->child[1], n, i, high, depth+1, height, count);
  assert(left == right);
  return left + (n->color == RB_BLACK);
}

static void check(rb_tree_t* t, int query) {
  memset(seen, 0, sizeof(seen));
  unsigned count = 0, height = 0, log = 0;
  if(t->root) { assert(t->root->color == RB_BLACK); }
  walk(t->root, NULL, -1, N, 1, &height, &count);
  for(size_t n = t->count + 1; n > 1; n >>= 1) { ++log; }
  assert(count == t->count && height <= 2 * log && !memcmp(seen, present, sizeof(seen)));
  if(height > height_max) { height_max = height; }
  rb_node_t* forward = rb_first(t);
  rb_node_t* reverse = rb_last(t);
  for(int i = 0; i < N; ++i) {
    if(present[i]) { assert(forward == &items[i].link); forward = rb_next(forward); }
    if(present[N-1-i]) { assert(reverse == &items[N-1-i].link); reverse = rb_prev(reverse); }
  }
  assert(!forward && !reverse);
  comparisons = 0;
  rb_node_t* exact = rb_find(t, &items[query].link, compare, items);
  assert(exact == (present[query] ? &items[query].link : NULL) && comparisons <= height);
  if(comparisons > lookup_max) { lookup_max = comparisons; }
  int lower = query;
  while(lower < N && !present[lower]) { ++lower; }
  assert(rb_lower_bound(t, &items[query].link, compare, items) == (lower == N ? NULL : &items[lower].link));
}

static uint32_t random_word(uint32_t* state) {
  *state ^= *state << 13; *state ^= *state >> 17; *state ^= *state << 5;
  return *state;
}

static void mutate(rb_tree_t* t, int i, int query) {
  rotations = 0;
  if(present[i]) {
    assert(rb_remove(t, &items[i].link) && rotations <= 3);
    if(rotations > erase_max) { erase_max = rotations; }
    assert(!rb_remove(t, &items[i].link) && !items[i].link.parent && !items[i].link.child[0] && !items[i].link.child[1]);
  } else {
    assert(rb_insert(t, &items[i].link, compare, items) && rotations <= 2);
    if(rotations > insert_max) { insert_max = rotations; }
    struct item duplicate = {.major=items[i].major, .minor=items[i].minor};
    assert(!rb_insert(t, &duplicate.link, compare, items) && !rb_insert(t, &items[i].link, compare, items));
  }
  present[i] = !present[i];
  check(t, query);
}

static void exercise(unsigned pattern, uint32_t seed) {
  rb_tree_t t = {0}, moved = {0}, independent = {0};
  struct item other = {0}, second = {.major=UINTPTR_MAX};
  assert(rb_insert(&independent, &other.link, compare, items));
  for(int i = 0; i < N; ++i) {
    int j = pattern == 0 ? i : pattern == 1 ? N-1-i : (i%2 ? N-1-i/2 : i/2);
    mutate(&t, j, random_word(&seed) % N);
  }
  assert(!rb_remove(&independent, t.root) && !rb_remove(&t, independent.root));
  assert(!rb_move(&independent, &t) && rb_move(&moved, &t) && !t.root && !t.count);
  for(int i = 0; i < N * 3; ++i) {
    int j = random_word(&seed) % N;
    mutate(&moved, j, random_word(&seed) % N);
    if(i % 2 == 0) {
      assert(rb_insert(&independent, &second.link, compare, items));
      assert(rb_next(&other.link) == &second.link);
    } else {
      assert(rb_remove(&independent, &second.link));
      assert(rb_first(&independent) == &other.link && rb_last(&independent) == &other.link);
    }
  }
  for(rb_node_t* n = rb_first(&moved); n;) {
    rb_node_t* next = rb_next(n);
    mutate(&moved, RB_ENTRY(n, struct item, link) - items, N-1);
    n = next;
  }
  assert(rb_move(&t, &moved) && rb_remove(&independent, &other.link));
}

// Disjoint intervals [10,13), [20,23), [30,33).
static void intervals(void) {
  rb_tree_t t = {0};
  struct item ranges[3] = {{.major=10}, {.major=20}, {.major=30}};
  for(unsigned i=0; i<3; ++i) { assert(rb_insert(&t, &ranges[i].link, compare, items)); }
  for(uintptr_t i = 0; i <= 35; ++i) {
    struct item probe = {.major=i};
    rb_node_t* n = rb_lower_bound(&t, &probe.link, compare, items);
    if(!n) { n = rb_last(&t); }
    else if(RB_ENTRY(n, struct item, link)->major != i) { n = rb_prev(n); }
    bool contained = n && i - RB_ENTRY(n, struct item, link)->major < 3;
    assert(contained == (i >= 10 && i % 10 < 3));
  }
  while(t.root) { assert(rb_remove(&t,t.root)); }
}

int main(void) {
  for(unsigned i = 0; i < N; ++i) {
    items[i] = (struct item){.major=i / 8, .minor=i % 8, .payload=42+i};
  }
  items[N-1].major = UINTPTR_MAX;
  for(unsigned i=0; i<3; ++i) { exercise(i, 0x13579u + 37 * i); }
  intervals();
  for(unsigned kind=0; kind<4; ++kind) {
    assert(repairs[kind][0] && repairs[kind][1]);
  }
  printf("rb nodes=%u max-height=%u max-search-comparisons=%u max-rotations insert=%u erase=%u\n",
         N, height_max, lookup_max, insert_max, erase_max);
}
