// SPDX-License-Identifier: MIT
#include "kernel/rbtree.h"

#ifdef MENIOS_RBTREE_PROFILE
extern void rb_count_erase_case(unsigned kind, unsigned side);
#define RECORD_CASE(kind, side) rb_count_erase_case(kind, side)
#else
#define RECORD_CASE(kind, side) ((void)0)
#endif

static bool red(const rb_node_t* n) { return n && n->color == RB_RED; }

static rb_node_t* extreme(rb_node_t* n, int side) {
  while(n && n->child[side]) { n = n->child[side]; }
  return n;
}

rb_node_t* rb_first(const rb_tree_t* t) { return extreme(t->root, 0); }
rb_node_t* rb_last(const rb_tree_t* t) { return extreme(t->root, 1); }

static rb_node_t* neighbor(const rb_node_t* n, int side) {
  if(!n) { return NULL; }
  if(n->child[side]) { return extreme(n->child[side], !side); }
  while(n->parent && n == n->parent->child[side]) { n = n->parent; }
  return n->parent;
}

rb_node_t* rb_next(const rb_node_t* n) { return neighbor(n, 1); }
rb_node_t* rb_prev(const rb_node_t* n) { return neighbor(n, 0); }

static rb_node_t* search(const rb_tree_t* t, const rb_node_t* key, rb_compare_t* compare,
                         void* context, bool bound) {
  rb_node_t* candidate = NULL;
  for(rb_node_t* n = t->root; n;) {
    int order = compare(key, n, context);
    if(!order) { return n; }
    if(order < 0) { candidate = n; }
    n = n->child[order > 0];
  }
  return bound ? candidate : NULL;
}

rb_node_t* rb_find(const rb_tree_t* t, const rb_node_t* key, rb_compare_t* cmp, void* ctx) {
  return search(t, key, cmp, ctx, false);
}

rb_node_t* rb_lower_bound(const rb_tree_t* t, const rb_node_t* key, rb_compare_t* cmp, void* ctx) {
  return search(t, key, cmp, ctx, true);
}

static void replace(rb_tree_t* t, rb_node_t* old, rb_node_t* next) {
  if(!old->parent) { t->root = next; }
  else { old->parent->child[old == old->parent->child[1]] = next; }
  if(next) { next->parent = old->parent; }
}

// Promote the specified child, transferring its inner subtree to the pivot.
static void rotate(rb_tree_t* t, rb_node_t* pivot, int side) {
#ifdef MENIOS_RBTREE_PROFILE
  extern void rb_count_rotation(void);
  rb_count_rotation();
#endif
  rb_node_t* up = pivot->child[side];
  pivot->child[side] = up->child[!side];
  if(pivot->child[side]) { pivot->child[side]->parent = pivot; }
  replace(t, pivot, up);
  up->child[!side] = pivot;
  pivot->parent = up;
}

bool rb_insert(rb_tree_t* t, rb_node_t* node, rb_compare_t* cmp, void* ctx) {
  if(!node || node->color != RB_DETACHED) { return false; }
  rb_node_t* parent = NULL;
  rb_node_t** slot = &t->root;
  while(*slot) {
    parent = *slot;
    int order = cmp(node, parent, ctx);
    if(!order) { return false; }
    slot = &parent->child[order > 0];
  }
  *slot = node;
  node->parent = parent;
  node->color = RB_RED;
  ++t->count;
  while(red(node->parent)) {
    parent = node->parent;
    rb_node_t* grand = parent->parent;
    int side = parent == grand->child[1];
    rb_node_t* uncle = grand->child[!side];
    if(red(uncle)) {
      parent->color = uncle->color = RB_BLACK;
      grand->color = RB_RED;
      node = grand;
    } else {
      if(node == parent->child[!side]) {
        rotate(t, parent, !side);
        parent = node;
      }
      parent->color = RB_BLACK;
      grand->color = RB_RED;
      rotate(t, grand, side);
      break;
    }
  }
  t->root->color = RB_BLACK;
  return true;
}

// Restore the missing black level on the path through child (possibly NULL).
static void repair_erase(rb_tree_t* t, rb_node_t* child, rb_node_t* parent) {
  while(child != t->root && !red(child)) {
    int side = child == parent->child[1];
    rb_node_t* sibling = parent->child[!side];
    if(red(sibling)) {
      RECORD_CASE(0, side);
      sibling->color = RB_BLACK;
      parent->color = RB_RED;
      rotate(t, parent, !side);
      sibling = parent->child[!side];
    }
    if(!red(sibling->child[side]) && !red(sibling->child[!side])) {
      RECORD_CASE(1, side);
      sibling->color = RB_RED;
      child = parent;
      parent = child->parent;
      continue;
    }
    if(!red(sibling->child[!side])) {
      RECORD_CASE(2, side);
      sibling->child[side]->color = RB_BLACK;
      sibling->color = RB_RED;
      rotate(t, sibling, side);
      sibling = parent->child[!side];
    }
    RECORD_CASE(3, side);
    sibling->color = parent->color;
    parent->color = RB_BLACK;
    sibling->child[!side]->color = RB_BLACK;
    rotate(t, parent, !side);
    return;
  }
  if(child) { child->color = RB_BLACK; }
}

bool rb_remove(rb_tree_t* t, rb_node_t* node) {
  if(!node || node->color == RB_DETACHED) { return false; }
  rb_node_t* root = node;
  while(root->parent) { root = root->parent; }
  if(t->root != root) { return false; }
  rb_node_t* parent = node->parent;
  rb_node_t* removed = node;
  rb_node_t* child;
  bool was_black = !red(node);
  if(!node->child[0] || !node->child[1]) {
    child = node->child[node->child[0] == NULL];
    replace(t, node, child);
  } else {
    removed = extreme(node->child[1], 0);
    was_black = !red(removed);
    child = removed->child[1];
    parent = removed;
    if(removed->parent != node) {
      parent = removed->parent;
      replace(t, removed, child);
      removed->child[1] = node->child[1];
      removed->child[1]->parent = removed;
    }
    replace(t, node, removed);
    removed->child[0] = node->child[0];
    removed->child[0]->parent = removed;
    removed->color = node->color;
  }
  if(was_black) { repair_erase(t, child, parent); }
  *node = (rb_node_t){0};
  --t->count;
  return true;
}

bool rb_move(rb_tree_t* dst, rb_tree_t* src) {
  if(dst == src || dst->root) { return false; }
  *dst = *src;
  *src = (rb_tree_t){0};
  return true;
}
