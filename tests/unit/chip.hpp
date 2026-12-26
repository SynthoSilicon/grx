#pragma once
// A small placed design for the tests, made in the database: two cells, eight
// routing layers and round numbers, so results can be worked out by hand.

#include "grx/capacity.hpp"
#include "grx/layers.hpp"
#include "grx/placed_pins.hpp"

#include <le/extension.hpp>

#include <gtest/gtest.h>

#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace grx::test
{
    // Unwraps, failing the test with the error.
    template <class T>
    T ok(std::expected<T, std::string> value)
    {
        if (!value)
        {
            ADD_FAILURE() << value.error();
            throw std::runtime_error(value.error());
        }
        if constexpr (!std::is_void_v<T>)
            return std::move(*value);
    }

    // 1000 dbu per micron. Routing layers M1 to M8: odd ones horizontal, even
    // ones vertical. M1 to M5 have wires 0.1 um wide every 0.2, M6 to M8 0.2
    // every 0.4, half a pitch from the origin.
    struct Chip
    {
        le::Session session;
        le::ext::ExtensionContext ctx{session.handle(), "grx"};
        le::TechnologyId technology;
        std::map<std::string, le::LayerId> layers;
        le::LibraryId library;
        le::DesignId top, inv, buf;
        le::SchematicId schematic;
        le::LayoutId layout;

        Chip()
        {
            le::ext::register_all();
            le::WriteView view = session.write("edit");
            technology = ok(view.create_technology({.database_units_microns = 1000}));
            for (int i = 1; i <= 8; ++i)
            {
                const std::string name = "M" + std::to_string(i);
                if (i > 1)
                {
                    const std::string cut = "V" + std::to_string(i - 1);
                    layers[cut] = ok(view.create_layer({.technology = technology, .name = cut, .type = "CUT"}));
                }
                const bool wide = i >= 6;
                layers[name] = ok(view.create_layer({.technology = technology,
                                                     .name = name,
                                                     .type = "ROUTING",
                                                     .direction = i % 2 ? le::RoutingDirection::H : le::RoutingDirection::V,
                                                     .width = wide ? 200 : 100,
                                                     .pitch = wide ? 400 : 200}));
            }
            library = ok(view.create_library({.name = "lib"}));
            inv = cell(view, "INV", {2000, 2000}, {{"A", {500, 1000}}, {"Y", {1500, 1000}}});
            buf = cell(view, "BUF", {4000, 2000}, {{"A", {300, 700}}, {"Y", {3500, 1200}}});
            top = ok(view.create_design({.library = library, .name = "top"}));
            schematic = ok(view.create_schematic({.design = top}));
            layout = ok(view.create_layout({.design = top}));
            ok(view.open_layout(top));
        }

        // One more horizontal routing layer, like M1 but for its spacing.
        void layer_with_table(const std::string &name, le::ParallelRunLengthSpacingTable table)
        {
            layers[name] = ok(session.write("edit").create_layer({.technology = technology,
                                                                  .name = name,
                                                                  .type = "ROUTING",
                                                                  .direction = le::RoutingDirection::H,
                                                                  .width = 100,
                                                                  .pitch = 200,
                                                                  .spacing_table_parallel_run_length = std::move(table)}));
        }

        // A cell with 0.2 um square M1 pins centred on the points given.
        le::DesignId cell(le::WriteView &view, const std::string &name, le::Point size, const std::vector<std::pair<std::string, le::Point>> &pins)
        {
            const le::DesignId design = ok(view.create_design({.library = library, .name = name}));
            const le::AbstractId abstract = ok(view.create_abstract({.design = design, .size = size}));
            for (const auto &[pin, at] : pins)
            {
                const le::TerminalId terminal = ok(view.create_terminal(
                    {.abstract = abstract, .name = pin, .direction = pin == "Y" ? le::SignalDirection::OUTPUT : le::SignalDirection::INPUT}));
                shape(view, le::ShapeOwner::terminal_port(ok(view.create_terminal_port({.terminal = terminal}))), "M1", at);
            }
            return design;
        }

        le::ShapeId shape(le::WriteView &view, le::ShapeOwner owner, const std::string &layer, le::Point at)
        {
            le::ShapeData data{.owner = owner, .layer = layers.at(layer)};
            data.rects = std::vector<le::Rect>{{{at.x - 100, at.y - 100}, {at.x + 100, at.y + 100}}};
            return ok(view.create_shape(std::move(data)));
        }

        // An Instance in `in` with a pin for each of its cell's terminals.
        le::InstanceId instance(le::WriteView &view, le::SchematicId in, const std::string &name, le::DesignId design)
        {
            const le::InstanceId id = ok(view.create_instance({.schematic = in, .name = name, .reference_design = design}));
            const std::vector<le::TerminalId> terminals = view.root().get_abstract_terminals(view.root().get_design_abstract(design));
            for (const le::TerminalId terminal : terminals)
            {
                const le::TerminalData data = *view.root().get_terminal(terminal);
                ok(view.create_pin({.instance = id, .name = data.name, .direction = data.direction}));
            }
            return id;
        }

        le::PlacementId place(le::WriteView &view, le::LayoutId in, const std::string &name, le::DesignId design, le::InstanceId instance, le::Point at,
                              le::Orientation orientation = le::Orientation::N)
        {
            return ok(view.create_placement({.layout = in,
                                             .name = name,
                                             .reference_design = design,
                                             .instance = instance,
                                             .placement_status = le::PlacementStatus::PLACED,
                                             .location = at,
                                             .orientation = orientation}));
        }

        // An instance of the top, placed.
        le::InstanceId add(const std::string &name, le::DesignId design, le::Point at, le::Orientation orientation = le::Orientation::N)
        {
            le::WriteView view = session.write("edit");
            const le::InstanceId id = instance(view, schematic, name, design);
            place(view, layout, name, design, id, at, orientation);
            return id;
        }

        le::PinId pin(const le::Root &root, le::InstanceId instance, const std::string &name) const
        {
            for (const le::PinId id : root.get_instance_pins(instance))
                if (root.get_pin(id)->name == name)
                    return id;
            return {};
        }

        // Joins pins, each "instance/pin", with a new net of the top.
        le::NetId connect(const std::string &name, const std::vector<std::string> &pins)
        {
            le::WriteView view = session.write("edit");
            const le::NetId net = ok(view.create_net({.schematic = schematic, .name = name}));
            for (const std::string &path : pins)
            {
                const std::size_t slash = path.find('/');
                const le::InstanceId instance = view.root().get_instance_by_name(schematic, path.substr(0, slash));
                ok(view.update_pin(pin(view.root(), instance, path.substr(slash + 1)), {.net = net}));
            }
            return net;
        }

        // A top port on `net` with an M3 shape centred on `at`.
        le::PhysicalPortId port(const std::string &name, le::NetId net, le::Point at)
        {
            le::WriteView view = session.write("edit");
            ok(view.create_port({.schematic = schematic, .name = name, .direction = le::SignalDirection::INPUT, .net = net}));
            const le::PhysicalPortId id = ok(view.create_physical_port(
                {.layout = layout, .name = name, .net = net, .placement_status = le::PlacementStatus::PLACED, .location = at}));
            shape(view, le::ShapeOwner::physical_port_segment(ok(view.create_physical_port_segment({.physical_port = id}))), "M3", at);
            return id;
        }

        le::PlacementId placement(const std::string &name)
        {
            const le::ReadView view = session.read();
            for (const le::PlacementId id : view.root().get_layout_placements(layout))
                if (view.root().get_placement(id)->name == name)
                    return id;
            return {};
        }

        void change(const std::string &placement_name, const le::PlacementChanges &changes)
        {
            const le::PlacementId id = placement(placement_name);
            ok(session.write("edit").update_placement(id, changes));
        }
        void move(const std::string &name, le::Point to) { change(name, {.location = to}); }
        void unplace(const std::string &name)
        {
            const le::PlacementId id = placement(name);
            ok(session.write("edit").delete_placement(id));
        }

        // The top Layout's die area.
        le::ShapeId die(const le::Rect &box)
        {
            le::ShapeData data{.owner = le::ShapeOwner::layout(layout)};
            data.rects = std::vector<le::Rect>{box};
            return ok(session.write("edit").create_shape(std::move(data)));
        }

        // Special wiring in a Layout: a rectangle on a routing layer.
        le::ShapeId strap(le::LayoutId in, const std::string &layer, const le::Rect &box, bool special = true)
        {
            le::WriteView view = session.write("edit");
            le::RouteId route = view.root().get_route_by_name(in, "VDD");
            if (!view.root().get_route(route))
                route = ok(view.create_route({.layout = in, .name = "VDD"}));
            le::ShapeData data{.owner = le::ShapeOwner::route(route), .layer = layers.at(layer), .is_special = special};
            data.rects = std::vector<le::Rect>{box};
            return ok(view.create_shape(std::move(data)));
        }
    };
}
