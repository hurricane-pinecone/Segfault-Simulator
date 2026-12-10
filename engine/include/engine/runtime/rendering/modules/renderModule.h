#pragma once

#include "engine/core/ecs/moduleSettings.h"

#include <iterator>
#include <vector>

namespace sfs
{

class Registry;
class AssetStore;
template <typename TContext>
class RenderModuleHost;

/**
 * The render-command type a module for TContext emits: specialised next to
 * the context's definition (RenderContext's: AnyRenderCommand).
 */
template <typename TContext>
struct RenderCommandTraits;

template <typename TContext>
using RenderCommandFor = typename RenderCommandTraits<TContext>::Command;

/** Dependencies injected into a render module at registration. */
struct ModuleInit
{
  Registry* registry = nullptr;
  AssetStore* assetStore = nullptr;
};

/**
 * A unit of rendering composed into a render system via RenderModuleHost.
 * Registration is the enable. The host constructs + owns modules, init()s them,
 * and each frame forwards update(), then in the render phase prepare() and
 * emit(). Where nothing's presented (a headless run: IRenderer::presents())
 * only prepare() runs: update() and emit() are for what's seen, and nothing
 * game code reads may change in them.
 *
 * Templated on the render context the module consumes, so a module is matched
 * at compile time to the render systems that can host it.
 */
template <typename TContext>
class IRenderModule
{
public:
  virtual ~IRenderModule() = default;

  /**
   * Appends this module's render commands for the frame, after prepare().
   * Not run where nothing's presented.
   * @param context what the frame's drawn with
   * @param out the frame's commands
   */
  virtual void emit(const TContext& context,
                    std::vector<RenderCommandFor<TContext>>& out) = 0;

  /** Receive registration-time dependencies (registry, asset store). */
  virtual void init(const ModuleInit&) {}

  /**
   * Keeps what game code reads from the module current, once a frame in the
   * render phase before emit(): state the module keeps for the scene rather
   * than for the picture (a grass patch's maps around the camera). Runs
   * whether or not anything's presented. Default: nothing.
   * @param context what the frame's drawn with: its camera, viewport and
   *        meshes (headless, only those)
   */
  virtual void prepare(const TContext& /*context*/) {}

  /**
   * Receive the host this module was registered on, to reach what it offers
   * without depending on a sibling module. Default: ignored.
   */
  virtual void setHost(RenderModuleHost<TContext>&) {}

  /**
   * UI-agnostic descriptors for this module's settings, for a debug panel or
   * editor. The render context lets a module expose only the settings that
   * apply to what's being drawn. Default: none.
   */
  virtual std::vector<ModuleSetting> settings(const TContext&) { return {}; }

  /**
   * Advances what the module animates for the picture (grass bending, puddles
   * filling), once a frame. Not run where nothing's presented.
   * @param deltaTime the frame's real time (seconds)
   */
  virtual void update(double /*deltaTime*/) {}
};

/** Helper base for modules that build a vector of one command type. */
template <typename TContext, typename TCommand>
class CommandModule : public IRenderModule<TContext>
{
public:
  /**
   * The commands the last computeCommands() built. A module that builds them
   * afresh every frame, as rebuildsEveryFrame() says, hands them on in
   * emit(), so after an emit() its commands are no longer whole: read them
   * from what was drawn, or call computeCommands() directly to read them
   * here.
   * @return the commands
   */
  const std::vector<TCommand>& commands() const { return m_commands; }

  /** Build the frame's commands into m_commands. */
  virtual void computeCommands(const TContext& context) = 0;

  void emit(const TContext& context,
            std::vector<RenderCommandFor<TContext>>& out) override
  {
    computeCommands(context);

    // TCommand -> the context's command variant.
    if (rebuildsEveryFrame())
      out.insert(out.end(),
                 std::make_move_iterator(m_commands.begin()),
                 std::make_move_iterator(m_commands.end()));
    else
      out.insert(out.end(), m_commands.begin(), m_commands.end());
  }

protected:
  void flush() { m_commands.clear(); }

  /**
   * Whether computeCommands() always starts with flush() and builds every
   * command again, so emit() can move them into the frame's list instead of
   * copying them and all their instances. Default: false, for a module
   * that keeps its commands from frame to frame.
   * @return true to have them moved
   */
  virtual bool rebuildsEveryFrame() const { return false; }

  std::vector<TCommand> m_commands;
};

} // namespace sfs
