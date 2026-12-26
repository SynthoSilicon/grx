#pragma once

namespace le::ext
{
    class OverlayContext;
}

namespace grx
{
    /// Draws the congestion map over the layout it is of, if it's on.
    void draw_map(le::ext::OverlayContext &ctx);
}
