# Routing and congestion

## What a run needs

A design with a netlist and placed cells, `link`ed, and a die area. Every cell
and port on a signal net needs a place, unless `-allow_unplaced` leaves those
pins out.

`-lowest_layer` and `-highest_layer` have no default. They are the layers for
wires; vias go below the lowest to reach pins. There has to be a layer in each
direction between them.

Power and ground nets get no routes. `-leave_out` names more nets to skip, such
as clocks before their trees are made. Wiring that a skipped net already has is
in the way of the others.

## The grid

Cells are square, 15 tracks of the finest layer routed on, or as many as
`-cell_tracks` says, or `-cell_size` microns. Smaller cells show congestion in
more detail and take longer: up to 64 million cells work, which is a die of about
17 by 17 mm with cells of 2.1 um. The last column and row take what is left of the
die, so they are half to one and a half times as wide as the others.

## Open tracks

Each layer's tracks are the design's own (DEF `TRACKS`), or the LEF's pitch and
offset. In every grid cell a track counts for the longest part of it that a
wire can run through. In the way are:

- special wiring: power and ground straps, their vias and shapes
- routing blockages
- the pins and obstructions of placed cells, and of macros
- the wiring of nets that were left out

A wire keeps the layer's spacing from each, wider next to wide metal if the LEF
says so. So any power grid is counted as it is drawn, on whichever layers it
has straps.

No detailed router fills every track. `grx_hold_back -layer M2 -share 0.2`
leaves a fifth of M2's open tracks out of the count.

A net takes one track a wire, or more if its non-default rule has wider wires
or spacing, or if it has shield nets.

## How routes are found

1. Every net gets a tree over the grid cells its pins are in, and its branches
   are put on layers together, with few bends and vias. Fuller cells cost more,
   which spreads the wires over the layers.
2. Nets through overfull cells are taken out and routed again, free to go
   anywhere near. Of a net longer than 128 cells, just the parts round the
   overfull cells are. Each round makes the cells that are still overfull cost
   more.
3. It stops when no cell is overfull, after `-rounds`, or when four rounds have
   brought little. The round with the least overflow is kept.

The same design and options always give the same routes.

Cells can be left overfull. That is a result, not an error: `grx_route` returns
how many there are, counting each layer.

## Layers for some nets

`grx_limit_layers` gives nets their own lowest and highest layer, by name or
through their non-default rule. A net's own limits win over its rule's, and
those over `grx_route`'s layers, so clocks can use layers above the other nets.
Wires never leave their layers.

## Results

- **Routes:** a `global_route` for each net whose pins are in more than one
  grid cell. Moving a cell doesn't change them: run `grx_route` again.
- **`grx_report`:** for each layer the open and used tracks added up over the
  grid cells, the overfull cells and how many tracks they lack, wire length and
  vias; then the worst areas.
- **The congestion map:** see below.

Neither the routes nor the map are saved with the design. Each run or clear is
one undo step.

## The congestion map

`grx_show_congestion`, the toolbar's Congest button or the Congestion window
turn it on. It colors each grid cell by the percentage of its open tracks in
use on its fullest layer. The window has a switch for each layer and one for all
of them, and `-layers` takes a list, `all` or `none`: only the layers that are
switched on count.

A range of percentages has a color. A cell is in a range when it is above the
range's start, up to and including its end, so the range from 100 has just the
overfull cells. In the window each range can be:

- switched on or off
- given another color, start or end; one that touches its neighbor moves it too
- split in two, or removed

The number of cells in each range is beside it. There can be 32 ranges. They
are saved with the Settings panel's Save, and the layers aren't. Zoomed far out, a pixel shows the fullest of its cells
that have a color.

The window says so when the design was edited after the routing: the map isn't
of the design as it is now.

## Left out

- Pins are joined at their grid cell: there is no track or via choice inside it.
- Vias take up part of a track where they are, by their size. How hard a pin is
  to reach isn't counted.
- Timing: no net goes before another for its slack.
