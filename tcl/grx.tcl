# grx's user-facing commands: each parses its flags, calls the SWIG function,
# raises its error, prints what it says and registers its help.

namespace eval grx {}

# Makes the calling command return its usage if `arguments` ask for help.
proc grx::_help {command arguments} {
    if {"-help" in $arguments} {
        return -level 2 [dict get $::command_help $command usage]
    }
}

# Reads `args` over `defaults`, a list of flags and values. A flag in `switches`
# takes no value and is 1 when given.
proc grx::_options {command arguments defaults {switches {}}} {
    set options $defaults
    foreach switch $switches {
        dict set options $switch 0
    }
    for {set i 0} {$i < [llength $arguments]} {incr i} {
        set flag [lindex $arguments $i]
        if {$flag in $switches} {
            dict set options $flag 1
        } elseif {![dict exists $defaults $flag]} {
            error "$command: unknown option $flag"
        } elseif {[incr i] >= [llength $arguments]} {
            error "$command: $flag needs a value"
        } else {
            dict set options $flag [lindex $arguments $i]
        }
    }
    return $options
}

# Checks a number, and that it is finite.
proc grx::_number {command flag value {least 0}} {
    if {[catch {expr {$value + 0.0}} number] || $number == Inf || $number < $least} {
        error "$command: $flag takes a number, $least or more, got \"$value\""
    }
    return $number
}

# A layer or rule by its name or its token.
proc grx::_name {kind value} {
    if {[string match "$kind:*" $value]} {
        return [string range $value [string length "$kind:"] end]
    }
    return $value
}

# Nets, by token or name, as grx's C++ reads them.
proc grx::_nets {command nets} {
    set tokens {}
    foreach net $nets {
        if {[string match net:* $net]} {
            lappend tokens $net
            continue
        }
        set found [get_nets $net]
        if {[llength $found] == 0} {
            error "$command: there is no net $net"
        }
        lappend tokens {*}$found
    }
    return [join $tokens "\n"]
}

# Raises the error a SWIG command recorded, or prints what it has to say.
proc grx::_finish {command status} {
    if {$status != 0} {
        error "$command: [grx_last_error_cmd]"
    }
    puts -nonewline [grx_last_messages_cmd]
}

# Both -lowest_layer and -highest_layer, which have no default.
proc grx::_layers {command options} {
    foreach flag {-lowest_layer -highest_layer} {
        if {[dict get $options $flag] eq ""} {
            error "$command: needs $flag"
        }
    }
    return [list [grx::_name layer [dict get $options -lowest_layer]] [grx::_name layer [dict get $options -highest_layer]]]
}

proc grx_route {args} {
    grx::_help grx_route $args
    set options [grx::_options grx_route $args {-lowest_layer {} -highest_layer {} -cell_tracks {} -cell_size {} -leave_out {} -rounds 30} \
        {-allow_unplaced -replace}]
    lassign [grx::_layers grx_route $options] lowest highest
    dict with options {}
    if {${-cell_tracks} ne "" && ${-cell_size} ne ""} {
        error "grx_route: give -cell_tracks or -cell_size, not both"
    }
    set tracks [expr {${-cell_tracks} eq "" ? 15 : [grx::_number grx_route -cell_tracks ${-cell_tracks} 2]}]
    set size [expr {${-cell_size} eq "" ? 0 : [grx::_number grx_route -cell_size ${-cell_size}]}]
    if {${-cell_size} ne "" && $size == 0} {
        error "grx_route: -cell_size takes a length above 0"
    }
    if {![string is integer -strict ${-rounds}] || ${-rounds} < 0} {
        error "grx_route: -rounds takes a whole number, 0 or more, got \"${-rounds}\""
    }
    grx::_finish grx_route [grx_route_cmd $lowest $highest $tracks $size [grx::_nets grx_route ${-leave_out}] ${-allow_unplaced} ${-replace} ${-rounds}]
    return [grx_last_result_cmd]
}
register_command_help grx_route \
    "grx_route -lowest_layer layer -highest_layer layer \[-cell_tracks number | -cell_size um\] \[-leave_out nets\] \[-allow_unplaced\] \[-replace\] \[-rounds number\] \[-help\] - Routes the current layout on a coarse grid" \
    "Finds a route for every net of the current layout, or the only one, over a grid of square cells, on real layers, and moves nets out of cells with more wires than tracks. The routes are GlobalRoutes, which other extensions can read; they aren't wiring, and aren't saved. Each run replaces the last one's, as one undo step. Returns how many cells are left overfull, counting each layer: that is a result, not an error. Power and ground nets have no routes." \
    {
        {-lowest_layer {type str required 1 description {The lowest layer for wires, by name or token. Vias go down from it to the pins}}}
        {-highest_layer {type str required 1 description {The highest layer for wires}}}
        {-cell_tracks {type double required 0 description {A grid cell's side, in tracks of the layer with the smallest pitch (default 15)}}}
        {-cell_size {type double required 0 description {A grid cell's side in microns, in place of -cell_tracks}}}
        {-leave_out {type str required 0 description {Nets to leave without a route, by name or token, such as clocks before their trees are made. Wiring that they have already is in the way of the others}}}
        {-allow_unplaced {type flag required 0 description {Go without the pins of cells and ports that aren't placed (default: that is an error)}}}
        {-replace {type flag required 0 description {Also replace global routes that something else made}}}
        {-rounds {type int required 0 description {The most times to route nets in overfull cells again (default 30). It stops sooner when that no longer helps}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc grx_limit_layers {args} {
    grx::_help grx_limit_layers $args
    set options [grx::_options grx_limit_layers $args {-nets {} -rule {} -lowest_layer {} -highest_layer {}} {-remove}]
    dict with options {}
    if {([llength ${-nets}] == 0) == (${-rule} eq "")} {
        error "grx_limit_layers: needs either -nets or -rule"
    }
    set lowest {}
    set highest {}
    if {!${-remove}} {
        lassign [grx::_layers grx_limit_layers $options] lowest highest
    } elseif {${-lowest_layer} ne "" || ${-highest_layer} ne ""} {
        error "grx_limit_layers: -remove takes no layers"
    }
    grx::_finish grx_limit_layers [grx_limit_layers_cmd [grx::_nets grx_limit_layers ${-nets}] [grx::_name non_default_rule ${-rule}] $lowest $highest]
    return
}
register_command_help grx_limit_layers \
    "grx_limit_layers {-nets nets | -rule rule} {-lowest_layer layer -highest_layer layer | -remove} \[-help\] - Keeps nets to some layers" \
    "Sets the lowest and highest layer for the wires of some nets, or of every net with a non-default rule. They take the place of grx_route's layers, so clocks can go above the other nets. A net's own limits win over its rule's. Wires never leave them, but vias to the pins do. They last for the session." \
    {
        {-nets {type str required 0 description {The nets, by name or token}}}
        {-rule {type str required 0 description {A non-default rule, by name or token}}}
        {-lowest_layer {type str required 0 description {The lowest layer for their wires, by name or token}}}
        {-highest_layer {type str required 0 description {The highest layer for their wires}}}
        {-remove {type flag required 0 description {Take the limits away}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc grx_get_layer_limits {args} {
    grx::_help grx_get_layer_limits $args
    set options [grx::_options grx_get_layer_limits $args {-net {} -rule {}}]
    dict with options {}
    if {([llength ${-net}] == 0) == (${-rule} eq "")} {
        error "grx_get_layer_limits: needs either -net or -rule"
    }
    set net [grx::_nets grx_get_layer_limits ${-net}]
    if {[llength [split $net "\n"]] > 1} {
        error "grx_get_layer_limits: -net takes one net"
    }
    grx::_finish grx_get_layer_limits [grx_layer_limits_cmd $net [grx::_name non_default_rule ${-rule}]]
    return [grx_last_result_cmd]
}
register_command_help grx_get_layer_limits \
    "grx_get_layer_limits {-net net | -rule rule} \[-help\] - Returns the layers a net or rule is limited to" \
    "Returns the names of the lowest and highest layer that grx_limit_layers set, or an empty list if there are none. For a net: its own limits, or else those of its non-default rule." \
    {
        {-net {type str required 0 description {The net, by name or token}}}
        {-rule {type str required 0 description {A non-default rule, by name or token}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc grx_hold_back {args} {
    grx::_help grx_hold_back $args
    set options [grx::_options grx_hold_back $args {-layer {} -share {}}]
    dict with options {}
    foreach flag {-layer -share} {
        if {[dict get $options $flag] eq ""} {
            error "grx_hold_back: needs $flag"
        }
    }
    grx::_finish grx_hold_back [grx_hold_back_cmd [grx::_name layer ${-layer}] [grx::_number grx_hold_back -share ${-share}]]
    return
}
register_command_help grx_hold_back \
    "grx_hold_back -layer layer -share number \[-help\] - Leaves part of a layer's tracks unused" \
    "Leaves a share of a layer's open tracks out of the count in every grid cell, as detailed routing never fills them all. It lasts for the session, from the next grx_route." \
    {
        {-layer {type str required 1 description {The routing layer, by name or token}}}
        {-share {type double required 1 description {The share to leave, from 0 (none) to less than 1}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc grx_report {args} {
    grx::_help grx_report $args
    set options [grx::_options grx_report $args {-areas 10}]
    dict with options {}
    if {![string is integer -strict ${-areas}] || ${-areas} < 0} {
        error "grx_report: -areas takes a whole number, 0 or more, got \"${-areas}\""
    }
    grx::_finish grx_report [grx_report_cmd ${-areas}]
    return
}
register_command_help grx_report \
    "grx_report \[-areas number\] \[-help\] - Prints how full the last routing left each layer" \
    "Prints, for each layer of the last grx_route, its open and used tracks added up over the grid cells, its overfull cells and how many tracks they are short of, and its wire length and vias. Then the worst overfull areas and where they are." \
    {
        {-areas {type int required 0 description {The most overfull areas to list (default 10)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc grx_clear {args} {
    grx::_help grx_clear $args
    grx::_options grx_clear $args {}
    grx::_finish grx_clear [grx_clear_cmd]
    return [grx_last_result_cmd]
}
register_command_help grx_clear \
    "grx_clear \[-help\] - Deletes the routes grx_route made" \
    "Deletes the global routes that grx_route made for the current layout, as one undo step, and returns how many there were." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# One range of -ranges as the C++ reads it.
proc grx::_range {range} {
    if {[llength $range] < 3 || [llength $range] > 4} {
        error "grx_show_congestion: a range is {start end color} or {start end color on|off}, got \"$range\""
    }
    lassign $range from to color shown
    foreach value [list $from $to] {
        if {![string is double -strict $value]} {
            error "grx_show_congestion: a range starts and ends at a percentage, got \"$value\""
        }
    }
    if {![regexp {^#[0-9a-fA-F]{6}$} $color]} {
        error "grx_show_congestion: a color is #rrggbb, got \"$color\""
    }
    if {$shown eq ""} {set shown on}
    if {![string is boolean -strict $shown]} {
        error "grx_show_congestion: a range is on or off, got \"$shown\""
    }
    return "[expr {double($from)}] [expr {double($to)}] [string range $color 1 end] [expr {bool($shown)}]"
}

proc grx_show_congestion {args} {
    grx::_help grx_show_congestion $args
    set options [grx::_options grx_show_congestion $args {-layers {} -ranges {} -opacity {}} {-off}]
    dict with options {}
    if {"-layers" in $args && [llength ${-layers}] == 0} {
        error "grx_show_congestion: -layers takes all, none or a list of layers"
    }
    if {${-off} && [llength ${-layers}] > 0} {
        error "grx_show_congestion: give -layers or -off, not both"
    }
    set layers [join [lmap layer ${-layers} {grx::_name layer $layer}] "\n"]
    set opacity -1
    if {${-opacity} ne ""} {
        set opacity [grx::_number grx_show_congestion -opacity ${-opacity}]
    }
    set ranges ${-ranges}
    if {$ranges ne "default"} {
        set ranges [join [lmap range $ranges {grx::_range $range}] "\n"]
    }
    grx::_finish grx_show_congestion [grx_show_congestion_cmd [expr {!${-off}}] $layers $ranges $opacity]
    return
}
register_command_help grx_show_congestion \
    "grx_show_congestion \[-layers layers|all|none | -off\] \[-ranges ranges | default\] \[-opacity number\] \[-help\] - Shows the congestion map over the layout" \
    "Draws how full each grid cell was after the last grx_route over its layout, with a color for each range of percentages of the open tracks. What isn't given stays as it was. The Congestion window has the same settings." \
    {
        {-layers {type str required 0 description {The layers to show, by name or token, or all or none. A cell's color is that of the fullest of them}}}
        {-ranges {type str required 0 description {The ranges, lowest first, each {start end color} or {start end color on|off}: percentages, with inf for no end, and #rrggbb. A cell is in a range when it is above its start, up to and including its end. default brings back the first ones}}}
        {-opacity {type double required 0 description {From 0, clear, to 1, solid (0.6 to begin with)}}}
        {-off {type flag required 0 description {Hide the map}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc grx_get_congestion_ranges {args} {
    grx::_help grx_get_congestion_ranges $args
    grx::_options grx_get_congestion_ranges $args {}
    grx::_finish grx_get_congestion_ranges [grx_congestion_ranges_cmd]
    return [grx_last_result_cmd]
}
register_command_help grx_get_congestion_ranges \
    "grx_get_congestion_ranges \[-help\] - Returns the congestion map's ranges and the cells in each" \
    "Returns a list with {start end color on|off cells} for each range of the congestion map: how many grid cells of the last grx_route are in it, for what the map shows." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
