#include "engine/core/jobs/jobCapture.h"

#include <functional>
#include <utility>
#include <vector>

namespace sfs::detail
{

namespace
{
// The capture holding this thread's side effects, if any.
thread_local JobCapture* t_current = nullptr;
} // namespace

void JobCapture::commit()
{
  // An action may hold nothing more (this thread has no capture), so the list
  // doesn't change under the loop.
  for (std::move_only_function<void()>& action : m_held)
    action();

  m_held.clear();
}

JobCapture* JobCapture::current() { return t_current; }

void JobCapture::hold(std::move_only_function<void()> action)
{
  m_held.push_back(std::move(action));
}

JobCapture::Scope::Scope(JobCapture& capture) : m_before(t_current)
{
  t_current = &capture;
}

JobCapture::Scope::~Scope() { t_current = m_before; }

} // namespace sfs::detail
