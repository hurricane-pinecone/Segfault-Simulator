#pragma once

#include <algorithm>
#include <functional>
#include <utility>
#include <vector>

namespace sfs
{

/**
 * A binary min-heap over a vector it borrows, as std::priority_queue with
 * std::greater, but leaving the vector's room with its owner: a search that
 * runs again and again on one thread keeps one vector and allocates nothing
 * once it has grown. It pushes and pops with std::push_heap and std::pop_heap,
 * as std::priority_queue does, so the same pushes pop in the same order.
 * @tparam T the items, ordered by operator<
 */
template <typename T>
class MinHeap
{
public:
  /**
   * A heap over a vector.
   * @param items the vector, outliving the heap: a heap already, such as
   * an empty one
   */
  explicit MinHeap(std::vector<T>& items) : m_items(items) {}

  /** Empties it, keeping the vector's room. */
  void clear() { m_items.clear(); }

  /**
   * Whether it holds nothing.
   * @return true when it's empty
   */
  bool empty() const { return m_items.empty(); }

  /**
   * Takes the least item out.
   * @return the item
   */
  T pop()
  {
    std::pop_heap(m_items.begin(), m_items.end(), std::greater<>());
    T least = std::move(m_items.back());
    m_items.pop_back();
    return least;
  }

  /**
   * Adds an item.
   * @param item the item
   */
  void push(const T& item)
  {
    m_items.push_back(item);
    std::push_heap(m_items.begin(), m_items.end(), std::greater<>());
  }

  /**
   * How many items it holds.
   * @return the count
   */
  std::size_t size() const { return m_items.size(); }

  /**
   * The least item.
   * @return the item
   */
  const T& top() const { return m_items.front(); }

private:
  /** The items, a heap with the least first. */
  std::vector<T>& m_items;
};

} // namespace sfs
