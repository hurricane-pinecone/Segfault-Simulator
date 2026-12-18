#pragma once

#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace sfs
{

template <typename Signature>
class FunctionRef;

/**
 * A callable passed down a call without being owned, as C++26's
 * std::function_ref: two pointers, the callable's address and a function that
 * calls it, so passing a lambda that captures by reference never allocates,
 * as a std::function holding more than its small buffer does. It refers to
 * the callable it was made from, which must outlive it: take it as a
 * parameter, never keep it. A plain function is referred to by its address.
 * @tparam R what a call returns
 * @tparam Args what a call takes
 */
template <typename R, typename... Args>
class FunctionRef<R(Args...)>
{
public:
  /**
   * Refers to a callable.
   * @param f the callable, outliving this
   */
  template <typename F>
    requires(!std::is_same_v<std::remove_cvref_t<F>, FunctionRef> &&
             !std::is_function_v<std::remove_reference_t<F>> &&
             std::is_invocable_r_v<R, F&, Args...>)
  FunctionRef(F&& f) noexcept
      : m_call(&call<std::remove_reference_t<F>>),
        m_callable(
            const_cast<void*>(static_cast<const void*>(std::addressof(f))))
  {
  }

  /**
   * Refers to a plain function.
   * @param f the function
   */
  template <typename F>
    requires(std::is_function_v<F> && std::is_invocable_r_v<R, F&, Args...>)
  FunctionRef(F* f) noexcept
      : m_call(&callFunction<F>), m_callable(reinterpret_cast<void*>(f))
  {
  }

  /**
   * Calls the callable.
   * @param args what it's called with
   * @return what it returns
   */
  R operator()(Args... args) const
  {
    return m_call(m_callable, std::forward<Args>(args)...);
  }

private:
  /**
   * Calls a callable of a known type through its address.
   * @tparam F the callable's type
   * @param callable its address
   * @param args what it's called with
   * @return what it returns
   */
  template <typename F>
  static R call(void* callable, Args... args)
  {
    return std::invoke(*static_cast<F*>(callable), std::forward<Args>(args)...);
  }

  /**
   * Calls a plain function of a known type through its address.
   * @tparam F the function's type
   * @param function its address
   * @param args what it's called with
   * @return what it returns
   */
  template <typename F>
  static R callFunction(void* function, Args... args)
  {
    return std::invoke(
        reinterpret_cast<F*>(function), std::forward<Args>(args)...);
  }

  /** Calls the callable, knowing its type. */
  R (*m_call)(void*, Args...);
  /** The callable's address. */
  void* m_callable;
};

} // namespace sfs
