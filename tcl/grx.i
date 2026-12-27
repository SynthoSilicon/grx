// grx's SWIG declarations, %include'd into the le_tcl module (TCL_SWIG).
// These take and return plain C types; the procs in tcl/grx.tcl wrap them.
// A function returning int returns 0 on success and 1 on failure, with the
// reason in grx_last_error_cmd(). Nets are tokens, one on each line.
%{
int grx_route_cmd(const char *lowest, const char *highest, double cell_tracks, double cell_um, const char *leave_out, int allow_unplaced, int replace, int rounds);
int grx_limit_layers_cmd(const char *nets, const char *rule, const char *lowest, const char *highest);
int grx_layer_limits_cmd(const char *net, const char *rule);
int grx_hold_back_cmd(const char *layer, double share);
int grx_report_cmd(int areas);
int grx_clear_cmd();
int grx_show_congestion_cmd(int on, const char *layers, const char *ranges, double opacity);
int grx_congestion_ranges_cmd();
const char *grx_last_error_cmd();
const char *grx_last_result_cmd();
const char *grx_last_messages_cmd();
%}

int grx_route_cmd(const char *lowest, const char *highest, double cell_tracks, double cell_um, const char *leave_out, int allow_unplaced, int replace, int rounds);
int grx_limit_layers_cmd(const char *nets, const char *rule, const char *lowest, const char *highest);
int grx_layer_limits_cmd(const char *net, const char *rule);
int grx_hold_back_cmd(const char *layer, double share);
int grx_report_cmd(int areas);
int grx_clear_cmd();
int grx_show_congestion_cmd(int on, const char *layers, const char *ranges, double opacity);
int grx_congestion_ranges_cmd();
const char *grx_last_error_cmd();
const char *grx_last_result_cmd();
const char *grx_last_messages_cmd();
