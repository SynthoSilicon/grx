# grx's commands in le_shell, on a placed design read from LEF, Verilog and
# DEF. Every coordinate is in tests/data/tiny.*. With cells of 3 um (15 tracks
# of 0.2) the die has 17 by 7 of them: net `in` goes from cell 0,3 to 0,0, n1
# from 0,0 to 3,0, n2 from 3,0 to 6,1 and `out` from 7,1 to 16,1, the last column,
# which is 2 um wide.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

proc expect_error {what pattern script} {
    if {![catch {uplevel 1 $script} message]} {
        error "$what: no error"
    }
    if {![string match $pattern $message]} {
        error "$what: expected an error matching \"$pattern\", got \"$message\""
    }
}

# What a command prints.
proc printed {script} {
    set ::printed ""
    rename puts real_puts
    proc puts {args} {
        append ::printed [lindex $args end]
        if {[lindex $args 0] ne "-nonewline"} {append ::printed "\n"}
    }
    set failed [catch {uplevel 1 $script} message]
    rename puts ""
    rename real_puts puts
    if {$failed} {error $message}
    return $::printed
}

proc expect_printed {what pattern script} {
    set text [printed {uplevel 1 $script}]
    if {![string match $pattern $text]} {
        error "$what: expected output matching \"$pattern\", got \"$text\""
    }
}

# A net's one route, and its wires' length in microns.
proc route_of {net} {
    foreach route [get_global_routes] {
        if {[get_properties $route .net] eq "net:$net"} {return $route}
    }
    return ""
}
proc length {net} {
    set route [route_of $net]
    set total 0.0
    foreach x1 [get_properties $route .wire_x1] y1 [get_properties $route .wire_y1] \
        x2 [get_properties $route .wire_x2] y2 [get_properties $route .wire_y2] {
        set total [expr {$total + abs($x2 - $x1) + abs($y2 - $y1)}]
    }
    return [format %g $total]
}

set data [file normalize [file join [file dirname [file normalize [info script]]] .. data]]

expect_error "no layout" "*layout*" {grx_route -lowest_layer M1 -highest_layer M3}
expect_error "nothing routed" "*use grx_route*" {grx_report}

read_lef -library cells [file join $data tiny.lef]
read_verilog -netlist -library tiny [file join $data tiny.v]
read_def -library tiny [file join $data tiny.def]
link
current_schematic [get_schematics -of design:tiny]
current_layout [get_layouts -of design:tiny]

# Both layers have to be named.
expect_error "no lowest" "*needs -lowest_layer*" {grx_route -highest_layer M3}
expect_error "no highest" "*needs -highest_layer*" {grx_route -lowest_layer M1}
expect_error "unknown layer" "*M9*" {grx_route -lowest_layer M1 -highest_layer M9}
expect_error "wrong order" "*" {grx_route -lowest_layer M3 -highest_layer M1}
expect_error "unknown option" "*unknown option -top*" {grx_route -top M3}
expect_error "two sizes" "*not both*" {grx_route -lowest_layer M1 -highest_layer M3 -cell_tracks 10 -cell_size 3}
expect_error "not a number" "*takes a number*" {grx_route -lowest_layer M1 -highest_layer M3 -cell_tracks many}
expect_error "rounds" "*whole number*" {grx_route -lowest_layer M1 -highest_layer M3 -rounds 1.5}
expect "nothing made by failures" [get_global_routes] ""

expect_printed "routing" "*4 nets routed on layers M1 to M3, in 17 x 7 cells of 3 um*no cell is overfull*" {
    expect "overfull cells" [grx_route -lowest_layer M1 -highest_layer layer:M3] 0
}
expect "routes" [llength [get_global_routes]] 4
expect "in" [length in] 9
expect "n1" [length n1] 9
expect "n2" [length n2] 12
expect "out" [length out] 26.5
expect "source" [get_properties [route_of n1] .source] grx
expect_printed "report" "*Layer*M1*M2*M3*" {grx_report}

# One undo step for the whole routing, and one for clearing it.
undo
expect "undone" [get_global_routes] ""
redo
expect "redone" [llength [get_global_routes]] 4
expect "cleared" [grx_clear] 4
expect "after clear" [get_global_routes] ""
undo
expect "back" [llength [get_global_routes]] 4

# Routing again replaces the routes.
grx_route -lowest_layer M1 -highest_layer M3 -cell_size 5
expect "routes again" [llength [get_global_routes]] 4
expect "a cell of 5 um" [length n1] 10
expect "leaving a net out" [grx_route -lowest_layer M1 -highest_layer M3 -leave_out n1] 0
expect "left out" [route_of n1] ""
expect_error "no such net" "*no net nothing*" {grx_route -lowest_layer M1 -highest_layer M3 -leave_out nothing}

# Limits: a net's wires stay on its layers.
expect "no limits" [grx_get_layer_limits -net n1] ""
expect_error "one direction" "*all horizontal*" {grx_limit_layers -nets n1 -lowest_layer M3 -highest_layer M3}
grx_limit_layers -nets n1 -lowest_layer M2 -highest_layer M3
expect "limits" [grx_get_layer_limits -net net:n1] "M2 M3"
grx_route -lowest_layer M1 -highest_layer M3
expect "n1's layers" [lsort -unique [lmap i [get_properties [route_of n1] .wire_layer] {lindex [get_properties [route_of n1] .layers] $i}]] layer:M3
grx_limit_layers -nets n1 -remove
expect "limits removed" [grx_get_layer_limits -net n1] ""
create_non_default_rule -name wide
grx_limit_layers -rule wide -lowest_layer M2 -highest_layer M3
expect "a rule's limits" [grx_get_layer_limits -rule non_default_rule:wide] "M2 M3"
update_net net:n2 -non_default_rule non_default_rule:wide
expect "a net's from its rule" [grx_get_layer_limits -net n2] "M2 M3"
expect_error "neither" "*either -nets or -rule*" {grx_limit_layers -lowest_layer M1 -highest_layer M2}
expect_error "blank nets" "*either -nets or -rule*" {grx_limit_layers -nets { } -lowest_layer M1 -highest_layer M2}
expect_error "a blank net" "*either -net or -rule*" {grx_get_layer_limits -net { }}
expect_error "one layer" "*needs -highest_layer*" {grx_limit_layers -nets n1 -lowest_layer M1}
expect_error "no such rule" "*no non-default rule narrow*" {grx_limit_layers -rule narrow -lowest_layer M1 -highest_layer M2}

grx_hold_back -layer M1 -share 0.2
expect_error "all of a layer" "*" {grx_hold_back -layer M1 -share 1}
expect_error "no share" "*needs -share*" {grx_hold_back -layer M1}

# The congestion map, on the 17 by 7 cells of the last routing.
expect_error "no such layer" "*M9 isn't a layer*" {grx_show_congestion -layers {M1 M9}}
expect_error "no layers" "*all, none or a list*" {grx_show_congestion -layers {}}
expect_error "overlap" "*starts before*" {grx_show_congestion -ranges {{0 60 #112233} {50 80 #445566}}}
expect_error "color" "*#rrggbb*" {grx_show_congestion -ranges {{0 60 red}}}
expect_error "opacity" "*from 0 to 1*" {grx_show_congestion -opacity 2}
grx_show_congestion -layers M1 -ranges {{0 50 #112233 off} {50 inf #445566}} -opacity 0.5
set ranges [grx_get_congestion_ranges]
expect "ranges" [lmap range $ranges {lrange $range 0 3}] {{0 50 #112233 off} {50 inf #445566 on}}
expect "every cell is in one" [expr {[lindex $ranges 0 4] + [lindex $ranges 1 4]}] 119
proc cells {} {
    set cells 0
    foreach range [grx_get_congestion_ranges] {incr cells [lindex $range 4]}
    return $cells
}
grx_show_congestion -layers none
expect "no layer" [cells] 0
grx_show_congestion -opacity 0.7
expect "still none" [cells] 0
grx_show_congestion -layers {layer:M1 M2}
expect "two layers" [cells] 119
grx_show_congestion -layers none
grx_show_congestion -layers all
expect "all layers" [cells] 119
grx_show_congestion -ranges default
expect "default ranges" [llength [grx_get_congestion_ranges]] 6
grx_show_congestion -off
expect_error "off and layers" "*not both*" {grx_show_congestion -off -layers M1}

# An edit makes the report say that it's older than the design.
expect "routed" [grx_route -lowest_layer M1 -highest_layer M3] 0
update_placement placement:u2 -location {12 0}
expect_printed "after an edit" "*edited after this routing*" {grx_report}

foreach command {grx_route grx_limit_layers grx_get_layer_limits grx_hold_back grx_report grx_clear
    grx_show_congestion grx_get_congestion_ranges} {
    if {![string match "$command *" [$command -help]]} {error "$command -help"}
}
