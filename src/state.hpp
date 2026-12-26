#pragma once
// What grx keeps for a session.

#include "grx/limits.hpp"
#include "grx/map.hpp"
#include "grx/route.hpp"
#include "map_cache.hpp"

#include <cstdint>
#include <memory>
#include <utility>

namespace grx
{
    /// Used only through with_data(), and never waiting for a view inside it:
    /// a holder of a view may be waiting for this.
    struct State
    {
        std::uint64_t database = 0; // Root::serial() of what it is about
        Limits limits;
        std::shared_ptr<const Result> result;
        MapSettings map; // the user's, whatever database is open
        MapCache map_cache;
    };

    /// Calls `use` with the state, cleared first if it is another database's.
    template <class Use>
    auto with_state(const le::ext::ExtensionContext &ctx, std::uint64_t database, const Use &use)
    {
        // There as long as this code is.
        return ctx.other("grx")->template with_data<State>([&](State &state) {
            if (state.database != database)
                state = State{.database = database, .limits = {}, .result = {}, .map = std::move(state.map), .map_cache = {}};
            return use(state);
        });
    }
}
