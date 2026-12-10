#pragma once

#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"

#include <typeinfo>
#include <utility>

namespace sfs
{

namespace facility
{

/**
 * The scene's background jobs, as game code uses them (`jobs()` on a System,
 * Service, GameObject or Scene), as Unity's job system and Godot's
 * WorkerThreadPool: slow work (building a big mesh's data, a search over a
 * snapshot) run on a worker thread, its result handed back as an AsyncResult
 * to poll each frame (docs/runtime/jobs).
 *
 *   m_build = jobs().submit(
 *       [snapshot = takeSnapshot()] { return build(snapshot); });
 *   ...
 *   if (m_build.ready())
 *     use(m_build.take());
 *
 * A job takes copies of what it reads, never references to game state that
 * changes while it runs. What it sends (an EventBroadcast's news, a
 * Responder's responses) and logs reaches the game as a worker's does. In a
 * deterministic run its result is ready at the start of the next frame and
 * what it sent and logged is committed then, in submission order, so the
 * game plays the same whatever the threads do; game code is the same either
 * way. A registry with no scene (a tool or test) runs a job at once, on the
 * calling thread.
 *
 * A value handle, valid for the step that got it: get it where it's used and
 * keep it in no member (keep the AsyncResult).
 */
class Jobs
{
public:
  /**
   * The background jobs of a registry's scene, as the accessors give them.
   * @param registry the registry (null: none, jobs run at once)
   * @param owner what submits them (a system, service, object, scene or
   *        render module): the profiler times each job under "job/" and its
   *        type's name; null: under "job"
   * @return its facade
   */
  static Jobs in(const Registry* registry,
                 const std::type_info* owner = nullptr);

  /**
   * Runs a job in the background (JobSystem::submit()).
   * @param job what to run, with copies of what it reads; its result type
   *        must be void or default-constructible
   * @return its result, to poll with ready()
   */
  template <typename TFunction>
  AsyncResult<detail::JobResultOf<TFunction>> submit(TFunction&& job) const
  {
    const profiling::Marker* marker = m_owner && profiling::active()
                                          ? profiling::marker("job/", *m_owner)
                                          : nullptr;

    if (m_system)
      return m_system->submit(std::forward<TFunction>(job), marker);

    auto state = detail::makeJob(std::forward<TFunction>(job));
    state->setMarker(marker);
    state->run();
    return AsyncResult<detail::JobResultOf<TFunction>>(std::move(state));
  }

private:
  friend class sfs::GameObject;

  inline Jobs(JobSystem* system, const std::type_info* owner)
      : m_owner(owner), m_system(system)
  {
  }

  // The same jobs, profiled under another owner's name.
  inline Jobs ownedBy(const std::type_info& owner) const
  {
    return Jobs(m_system, &owner);
  }

  const std::type_info* m_owner = nullptr;
  JobSystem* m_system = nullptr;
};

} // namespace facility

inline facility::Jobs System::jobs() const
{
  return facility::Jobs::in(registry, &typeid(*this));
}

inline facility::Jobs Service::jobs() const
{
  return facility::Jobs::in(m_registry, &typeid(*this));
}

inline facility::Jobs GameObject::jobs() const
{
  return m_scene ? m_scene->jobs().ownedBy(typeid(*this))
                 : facility::Jobs::in(nullptr, &typeid(*this));
}

inline facility::Jobs Scene::jobs()
{
  return facility::Jobs::in(&m_registry, &typeid(*this));
}

} // namespace sfs
