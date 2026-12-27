#pragma once

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>

#include <cstddef>

namespace grx
{
    /// Calls each(i) for 0 to count - 1, `grain` or more in a row on a thread.
    /// Isolated: while it waits, this thread must not start another task that
    /// wants a lock it holds.
    template <class Each>
    void in_parallel(std::size_t count, std::size_t grain, const Each &each)
    {
        oneapi::tbb::this_task_arena::isolate([&] {
            oneapi::tbb::parallel_for(oneapi::tbb::blocked_range<std::size_t>(0, count, grain), [&](const auto &range) {
                for (std::size_t i = range.begin(); i != range.end(); ++i)
                    each(i);
            });
        });
    }
}
