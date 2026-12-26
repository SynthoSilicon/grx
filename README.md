# grx

[![CI](https://github.com/SynthoSilicon/grx/actions/workflows/ci.yml/badge.svg)](https://github.com/SynthoSilicon/grx/actions/workflows/ci.yml)

A global router for [Layout Engine](https://github.com/SynthoSilicon/layout_engine).
It lays a grid over a placed design, counts the routing tracks left open in each
cell by the power grid, blockages and pins, and finds a route on real layers for
every net, moving nets away from cells with more wires than tracks. A map over
the layout shows what is still congested. The routes are Layout Engine's
`global_route` objects, which other extensions such as `rcx` can read.

```tcl
read_lef -library cells tech_and_cells.lef
read_verilog -netlist -library top top.v
read_def -library top placed.def
link                    ;# matches the placed cells to the netlist
current_layout [get_layouts -of design:top]

grx_limit_layers -rule clock_rule -lowest_layer M7 -highest_layer M8
grx_route -lowest_layer M2 -highest_layer M6
grx_report              ;# how full each layer is, and the worst areas
grx_show_congestion     ;# the map, with the Congestion window's ranges
```

[docs/ROUTING.md](docs/ROUTING.md) says what is counted, how routes are found,
and what is left out.

## Commands

| Command | Does |
|---|---|
| `grx_route` | Routes the current layout between the two layers given |
| `grx_limit_layers` | Keeps some nets, or those with a non-default rule, to other layers |
| `grx_get_layer_limits` | Returns the limits of a net or rule |
| `grx_hold_back` | Leaves a share of a layer's tracks unused |
| `grx_report` | Prints how full each layer is, and the worst areas |
| `grx_show_congestion` | Shows or hides the congestion map, and sets its ranges |
| `grx_get_congestion_ranges` | Returns the map's ranges and how many cells are in each |
| `grx_clear` | Deletes the routes |

`help <command>` in `le_shell` lists their options.

## Building and testing

With [`le`](https://github.com/SynthoSilicon/layout_engine/tree/main/tools/le)
installed, from this directory:

```
le doctor          # what this machine lacks
le install         # builds Layout Engine with the extension into .le/
le test grx        # builds what changed and runs the extension's tests
le shell           # le_shell with grx loaded
```

The extension is the repository's root (so other projects can pin it by
GitHub revision); `AGENTS.md` has the conventions for working on it.

## Using it in another project

```
le add grx --github SynthoSilicon/grx --rev <commit> --allow-unsigned
```

An extension that needs the layer limits lists grx under `[dependencies]` and
includes `grx/limits.hpp`; `grx_get_layer_limits` returns them in Tcl.

## License

Apache-2.0: see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE).
