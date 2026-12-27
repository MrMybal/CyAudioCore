#pragma once
#include "cyaudio/core/DspTypes.h"
#include <cstddef>
#include <memory>
namespace cyaudio {
// audio: as urgent as the callback of a sound card. background: below ordinary threads, for a
// render that must never delay the live sound.
enum class CrewPriority { audio, background };
// A few threads that share the work of one block with the thread that asks for it. Several crews
// may live at once, such as one for the live sound and one for a background render.
//
// start and stop belong to a control thread, while nothing runs. Everything else neither
// allocates nor locks. The caller takes its share of the tasks: helpers that wake up late find
// less to do, or nothing, and are not waited for. Only a task already begun by a helper is.
class RenderCrew {
  public:
    // Called once for each index below count, in any order, on any thread of the crew. Helpers
    // use the floating-point mode of the caller (rounding, denormals): the samples do not depend
    // on who computes them.
    using Task = void (*)(void* context, std::size_t index) noexcept;
    RenderCrew();
    ~RenderCrew(); // Stops.
    RenderCrew(RenderCrew&&) = delete;
    RenderCrew& operator=(RenderCrew&&) = delete;
    // Helpers worth having on this machine: with the caller, one thread for each core, and no more
    // than eight. 0 on a small machine.
    [[nodiscard]] static std::size_t recommendedHelpers() noexcept;
    // Replaces the threads of an earlier start, and returns when they are ready. 0 is valid: the
    // caller then does everything.
    Status start(std::size_t helpers, CrewPriority = CrewPriority::audio) noexcept;
    void stop() noexcept;
    [[nodiscard]] std::size_t helpers() const noexcept;
    // The system granted the priority to every helper. Otherwise they still work, less surely.
    [[nodiscard]] bool prioritized() const noexcept;
    // Runs the tasks and returns when all are over. While another run is going on, asked by
    // another thread or by one of its own tasks, the caller does all of its tasks by itself.
    // False after an interruption: the tasks begun are over, the others will not run.
    bool run(Task, void* context, std::size_t count) noexcept;
    // Any thread. From now on run hands out nothing more, until resume. A long task may check
    // interrupted by itself.
    void interrupt() noexcept;
    void resume() noexcept;
    [[nodiscard]] bool interrupted() const noexcept;
    // The same work as run in the shape of a plain function, for a graph that takes an executor:
    // crew is a RenderCrew*. Never interrupted halfway, because a graph would keep part of a
    // block; check interrupted between two blocks.
    static void execute(void* crew, Task, void* context, std::size_t count) noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
