#pragma once
// The layers that some nets keep to, and the tracks held back on each layer.
// Other extensions may read these: include this header, name grx in the
// [dependencies] of le_extension.toml, and pass a context of your own.

#include "grx/layers.hpp"

#include <le/extension.hpp>

#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>

namespace grx
{
    /// @brief The lowest and highest layer that wires may be on. Only vias to
    /// pins leave them.
    struct LayerNames
    {
        std::string lowest, highest;
        friend auto operator<=>(const LayerNames &, const LayerNames &) = default;
    };

    /// @brief What was set in this session. It isn't saved in .led files, and
    /// a new or newly read database starts with none.
    struct Limits
    {
        std::map<le::OccurrenceOf<le::NetId>, LayerNames> nets;
        std::map<le::NonDefaultRuleId, LayerNames> rules;
        std::map<std::string, double> held_back; // by layer: a share of its tracks
    };

    /// @brief The limits of a view's database. Don't hold a lock on state of
    /// your own that a holder of a view may wait for.
    Limits limits(const le::ext::ExtensionContext &ctx, const le::ext::ReadView &view);

    /// @brief Limits nets, whatever their rule says, or with no names lets go
    /// of them. An error, with nothing changed, if wires can't be routed on
    /// just those layers.
    std::expected<void, std::string> limit_nets(const le::ext::ExtensionContext &ctx, std::span<const le::OccurrenceOf<le::NetId>> nets,
                                                const std::optional<LayerNames> &layers);
    /// @brief The same for every net with a non-default rule that has no
    /// limits of its own.
    std::expected<void, std::string> limit_rule(const le::ext::ExtensionContext &ctx, le::NonDefaultRuleId rule, const std::optional<LayerNames> &layers);
    /// @brief Leaves a share of a layer's tracks, from 0 to less than 1, unused.
    std::expected<void, std::string> hold_back(const le::ext::ExtensionContext &ctx, const std::string &layer, double share);

    /// @brief The non-default rule of a net: that of its highest part with one.
    /// An error if two parts have different ones.
    std::expected<le::NonDefaultRuleId, std::string> rule_of(const le::Root &root, const le::FlatConnectivity &flat, le::FlatConnectivity::Index net);
    /// @brief The layers a net keeps to: its own limits, else its rule's, else
    /// none, which leaves it the ones the whole design is routed on. An error
    /// if two parts of the net have different limits.
    std::expected<std::optional<LayerNames>, std::string> limits_of(const Limits &limits, const le::Root &root, const le::FlatConnectivity &flat,
                                                                    le::FlatConnectivity::Index net);
}
