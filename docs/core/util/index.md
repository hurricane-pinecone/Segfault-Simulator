# Containers and scratch

Small building blocks in `engine/core/util/` for code that runs often and must
not allocate each time: searches, rasters and per-frame queries. None of them
is ordered or thread-safe on its own; each is used by one thread at a time.

## FlatHashMap and FlatHashSet

`FlatHashMap<Key, Value>` (`flatHashMap.h`) is a hash map of small, trivially
copyable keys and values in one flat array: open addressing, linear probing
and robin-hood placement, so every key lies close to its home slot and a
missing key is told quickly. Integer and enum keys are hashed with `mix64()`
by default; give it a hash of your own for other keys.

```cpp
sfs::FlatHashMap<uint64_t, float> best;
best.reserve(4096);

if (const float* cost = best.find(key); !cost || g < *cost)
  best[key] = g;

best.clear(); // constant time; keeps its room for the next search
```

`clear()` is constant time: each slot carries the stamp of the fill it belongs
to, and clearing moves the map's stamp on. So a map cleared and filled again
for every search allocates nothing once it has grown. There's no erase and no
iteration: it's for lookups, and nothing should depend on where an entry lies.
`FlatHashSet<Key>` is the same table with no values; `insert()` says whether
the key was new. `bytes()` is the memory its slots take.

## FunctionRef

`FunctionRef<R(Args...)>` (`functionRef.h`) is a callable borrowed for the
length of a call, like C++26's `std::function_ref`: two pointers, never a copy
or an allocation, where `std::function` may allocate. Take one by value as a
parameter for a callback that's called during the call and not kept.

```cpp
void forEachNeighbour(int cell, sfs::FunctionRef<void(int)> each);

forEachNeighbour(cell, [&](int n) { open.push_back(n); });
```

It must not outlive the callable it was made from, so never store one.

## MinHeap

`MinHeap<T>` (`minHeap.h`) is a binary min-heap over a `std::vector` the caller
keeps, so the storage outlives each use and keeps its room: a search keeps the
vector in its scratch and wraps it each time. It pops in exactly the order
`std::priority_queue<T, std::vector<T>, std::greater<>>` does, ties included.
Constructing one leaves the vector as it is; call `clear()` to start empty.

```cpp
thread_local std::vector<std::pair<float, int>> storage;
sfs::MinHeap<std::pair<float, int>> open(storage);
open.clear();
open.push({0.0f, start});

while (!open.empty())
{
  const auto [f, cell] = open.pop();
  // ...
}
```

## ThreadSpares

`ThreadSpares<T, Most>` (`threadSpares.h`) keeps up to `Most` spare `T`s for
each thread. `take()` hands back one this thread gave earlier, or a new one;
`give()` keeps it for the next `take()` on the same thread, or frees it when
`Most` are kept already. A job that needs big scratch borrows it this way, so
it keeps the room its buffers grew to between jobs without a lock or a global
pool. A thread's spares are freed when it ends; a `give()` while it's ending
frees the spare at once.

```cpp
std::unique_ptr<Scratch> scratch = sfs::ThreadSpares<Scratch, 2>::take();
// ... use it ...
scratch->clear();
sfs::ThreadSpares<Scratch, 2>::give(std::move(scratch));
```

Scratch a thread keeps has one cap, `MAX_KEPT_SCRATCH_BYTES` (16 MB, in the
same header): a run that grew its scratch past it frees it when it's done, so
one huge run doesn't hold its memory for good. A spare's owner checks its
size before `give()`; a plain `thread_local` buffer is trimmed with
`trimKept()` once the run is done with it:

```cpp
thread_local std::vector<float> row;
row.resize(width);
// ... use it ...
sfs::trimKept(row); // freed if it grew past the cap
```
