#ifndef MENIOS_KERNEL_RBTREE_H
#define MENIOS_KERNEL_RBTREE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct rb_node {
  struct rb_node* parent;
  struct rb_node* child[2]; // Left, right.
  enum { RB_DETACHED, RB_BLACK, RB_RED } color;
} rb_node_t;

typedef struct {
  rb_node_t* root;
  size_t count;
} rb_tree_t;

// Both root and node are initialized with {0}. Caller owns storage and
// synchronization. Comparator keys must remain immutable while linked.
typedef int rb_compare_t(const rb_node_t* key, const rb_node_t* member, void* context);
#define RB_ENTRY(node, type, field) ((type*)((char*)(node) - offsetof(type, field)))

rb_node_t* rb_find(const rb_tree_t*, const rb_node_t* key, rb_compare_t*, void*);
rb_node_t* rb_lower_bound(const rb_tree_t*, const rb_node_t* key, rb_compare_t*, void*);
bool rb_insert(rb_tree_t*, rb_node_t*, rb_compare_t*, void*);
bool rb_remove(rb_tree_t*, rb_node_t*);
bool rb_move(rb_tree_t* empty_destination, rb_tree_t* source);
rb_node_t* rb_first(const rb_tree_t*);
rb_node_t* rb_last(const rb_tree_t*);
rb_node_t* rb_next(const rb_node_t*);
rb_node_t* rb_prev(const rb_node_t*);

#endif
