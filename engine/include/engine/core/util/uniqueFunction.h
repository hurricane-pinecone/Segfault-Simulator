#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace sfs
{

template <typename Signature>
class UniqueFunction;

/**
 * A callable that may hold what can only be moved (a unique_ptr, a promise),
 * moved and never copied: C++23's std::move_only_function, which not every
 * standard library the engine builds with has yet (the web's libc++ hasn't).
 * Empty when default-made or moved from; calling an empty one is an error.
 *
 *   UniqueFunction<void()> job = [data = std::make_unique<Data>()] {
 * use(*data); }; job();
 *
 * Holding a callable allocates once (it's kept on the heap); moving it
 * doesn't.
 */
template <typename R, typename... Args>
class UniqueFunction<R(Args...)>
{
public:
  UniqueFunction() = default;
  /** Empty, as default-made. */
  UniqueFunction(std::nullptr_t) noexcept {}
  /** Holds `callable`, moved (or copied) in. */
  template <typename F>
    requires(!std::is_same_v<std::decay_t<F>, UniqueFunction> &&
             std::is_invocable_r_v<R, std::decay_t<F>&, Args...>)
  UniqueFunction(F&& callable)
      : m_held(
            std::make_unique<Held<std::decay_t<F>>>(std::forward<F>(callable)))
  {
  }
  UniqueFunction(UniqueFunction&&) noexcept = default;
  UniqueFunction(const UniqueFunction&) = delete;
  UniqueFunction& operator=(UniqueFunction&&) noexcept = default;
  UniqueFunction& operator=(const UniqueFunction&) = delete;
  /** Empties it: what it held is destroyed. */
  UniqueFunction& operator=(std::nullptr_t) noexcept
  {
    m_held.reset();
    return *this;
  }

  /** @return whether it holds a callable */
  explicit operator bool() const { return m_held != nullptr; }

  /**
   * Calls what it holds.
   * @param args what the callable takes
   * @return what it returns
   */
  R operator()(Args... args)
  {
    return m_held->call(std::forward<Args>(args)...);
  }

private:
  struct Callable
  {
    virtual ~Callable() = default;
    virtual R call(Args&&... args) = 0;
  };

  template <typename F>
  struct Held final : Callable
  {
    template <typename G>
    explicit Held(G&& callable) : function(std::forward<G>(callable))
    {
    }

    R call(Args&&... args) override
    {
      return std::invoke(function, std::forward<Args>(args)...);
    }

    F function;
  };

  std::unique_ptr<Callable> m_held;
};

} // namespace sfs
