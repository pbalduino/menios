# Intrusive ordered indexes

The kernel's red-black tree embeds an `rb_node_t` in each caller-owned record.
Initialize the tree and detached nodes with `{0}`. An empty tree has a null
root and count zero. Supply the same strict ordering and context to every
operation on an index. `RB_ENTRY` recovers the enclosing record. Compare
ordered fields directly, including secondary keys for composite indexes.

`rb_insert` returns false for a linked node or duplicate key. Change keys by
removing and reinserting. `rb_remove` checks membership by following parents,
removes the specified object by identity and leaves a reusable detached node.
Other objects retain their addresses. `rb_move` transfers a root into an
empty, distinct destination in constant time and empties the source.

Exact search, lower bound, insert and erase take O(log n) worst-case time.
First, last, successor and predecessor take O(log n) individually and ordered
traversal takes O(n) overall. For disjoint half-open address ranges, lower
bound gives the next start at or above a probe. An exact start or the preceding
range may contain the address. Test the exclusive end before accepting it.
Visit successors to enumerate the gaps.

Callers allocate and free records and serialize all access and reclamation.
During deletion in a traversal, save the successor before unlinking the current
node. Borrowed pointers must stay inside their owner's lifetime and locking
contract. Operations use parent links and constant stack space. The container
has no allocator, VM, scheduler or locking dependencies. Ordered timers and
resource indexes can use their own record types and comparison functions.

Run `make test-rbtree`. With 2,048 preallocated entries, ordered, alternating
and mixed randomized mutations reached height 20 and a measured maximum of 19
comparisons for exact lookup. The largest insert and erase used two and three
primitive rotations respectively. The host test checks ordering, identity,
parent links, black height, traversal and counts after mutations. It observes
all four deletion repair cases in both orientations. The host target inspects
the freestanding object for direct allocator references.
