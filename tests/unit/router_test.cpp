#include "grx/router.hpp"

#include <gtest/gtest.h>
#include <oneapi/tbb/global_control.h>

#include <algorithm>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <tuple>

using namespace grx;

namespace
{
    /// An empty grid: layer 0 runs across, layer 1 up, and so on.
    Problem grid(std::uint32_t columns, std::uint32_t rows, std::size_t layers, float open)
    {
        Problem problem;
        problem.columns = columns;
        problem.rows = rows;
        for (std::size_t i = 0; i < layers; ++i)
            problem.layers.push_back({.horizontal = i % 2 == 0, .via = 0.1f});
        problem.open.assign(layers * problem.cells(), open);
        problem.tracks = {Tracks(layers, 1.0f)};
        return problem;
    }

    void add_net(Problem &problem, const std::vector<GridTerminal> &terminals, std::uint8_t lowest = 0)
    {
        problem.nets.push_back({std::uint32_t(problem.terminals.size()), std::uint32_t(terminals.size()), lowest, std::uint8_t(problem.layers.size() - 1), 0});
        problem.terminals.insert(problem.terminals.end(), terminals.begin(), terminals.end());
    }

    void add_random_nets(Problem &problem, std::size_t count, std::uint32_t reach, std::uint32_t seed = 1)
    {
        std::mt19937 random(seed);
        const auto below = [&](std::uint32_t limit) { return std::uint32_t(random() % limit); };
        for (std::size_t i = 0; i < count; ++i)
        {
            const std::uint32_t x = below(problem.columns - reach), y = below(problem.rows - reach), pins = 2 + below(5);
            std::map<std::pair<std::uint32_t, std::uint32_t>, GridTerminal> cells;
            for (std::uint32_t pin = 0; pin < pins; ++pin)
            {
                const std::uint16_t px = std::uint16_t(x + below(reach)), py = std::uint16_t(y + below(reach));
                const std::uint8_t low = std::uint8_t(below(2));
                cells[{px, py}] = {px, py, low, std::uint8_t(low + below(2))};
            }
            std::vector<GridTerminal> terminals;
            for (const auto &[at, terminal] : cells)
                terminals.push_back(terminal);
            add_net(problem, terminals);
        }
    }

    /// Every route is a tree of straight pieces that joins its net's terminals
    /// on layers it may use, and the tracks in use are what the routes take.
    void check(const Problem &problem, const Solution &solution)
    {
        ASSERT_EQ(solution.routes.size(), problem.nets.size());
        std::vector<double> used(problem.taken.begin(), problem.taken.end());
        used.resize(problem.open.size());
        for (std::size_t i = 0; i < problem.nets.size(); ++i)
        {
            const GridNet &net = problem.nets[i];
            using Node = std::tuple<int, int, int>;
            std::map<Node, std::vector<Node>> near;
            std::size_t edges = 0;
            for (const Piece &piece : solution.routes[i])
            {
                EXPECT_GE(piece.layer1, net.lowest);
                EXPECT_LE(piece.layer2, net.highest);
                const int dx = piece.x2 > piece.x1, dy = piece.y2 > piece.y1, dl = piece.layer2 > piece.layer1;
                ASSERT_EQ(dx + dy + dl, 1) << "net " << i;
                EXPECT_TRUE(dl || problem.layers[piece.layer1].horizontal == (dx == 1)) << "net " << i;
                const float tracks = problem.tracks[net.tracks][piece.layer1];
                const Node last{piece.layer2, piece.x2, piece.y2};
                for (Node at{piece.layer1, piece.x1, piece.y1}; at != last; ++edges)
                {
                    const auto [layer, x, y] = at;
                    const Node next{layer + dl, x + dx, y + dy};
                    near[at].push_back(next);
                    near[next].push_back(at);
                    const auto take = [&](const Node &node) {
                        const auto [l, nx, ny] = node;
                        used[problem.at(l, nx, ny)] += 0.5 * (dl ? problem.tracks[net.tracks][l] * problem.layers[l].via : tracks);
                    };
                    take(at);
                    take(next);
                    at = next;
                }
            }
            if (net.terminal_count < 2)
            {
                EXPECT_TRUE(solution.routes[i].empty());
                continue;
            }
            EXPECT_EQ(edges + 1, near.size()) << "net " << i << " isn't a tree";
            std::set<Node> seen;
            std::vector<Node> todo;
            const auto reach = [&](const Node &node) {
                if (seen.insert(node).second)
                    todo.push_back(node);
            };
            const GridTerminal &first = problem.terminals[net.first_terminal];
            reach({first.low, first.x, first.y});
            while (!todo.empty())
            {
                const Node node = todo.back();
                todo.pop_back();
                for (const Node &next : near[node])
                    reach(next);
            }
            for (std::uint32_t t = 0; t < net.terminal_count; ++t)
            {
                const GridTerminal &terminal = problem.terminals[net.first_terminal + t];
                EXPECT_TRUE(seen.contains({terminal.low, terminal.x, terminal.y})) << "net " << i << " terminal " << t;
                EXPECT_TRUE(seen.contains({terminal.high, terminal.x, terminal.y})) << "net " << i << " terminal " << t;
            }
        }
        for (std::size_t cell = 0; cell < used.size(); ++cell)
            ASSERT_NEAR(solution.used[cell], used[cell], 0.1) << cell;
    }

    double overflow(const Problem &problem, const Solution &solution)
    {
        double sum = 0.0;
        for (std::size_t cell = 0; cell < problem.open.size(); ++cell)
            sum += overflow_of(problem.open[cell], solution.used[cell]);
        return sum;
    }

    std::uint32_t wire_cells(const GridRoute &route)
    {
        std::uint32_t sum = 0;
        for (const Piece &piece : route)
            sum += piece.via() ? 0 : piece.cells();
        return sum;
    }
}

TEST(Router, JoinsTwoCellsOfARowWithOneWire)
{
    Problem problem = grid(10, 10, 2, 10.0f);
    add_net(problem, {{2, 3, 0, 0}, {7, 3, 0, 0}});
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    EXPECT_EQ(solution->routes[0], (GridRoute{{2, 3, 7, 3, 0, 0}}));
    EXPECT_FLOAT_EQ(solution->used[problem.at(0, 2, 3)], 0.5f);
    EXPECT_FLOAT_EQ(solution->used[problem.at(0, 4, 3)], 1.0f);
    EXPECT_FLOAT_EQ(solution->used[problem.at(1, 4, 3)], 0.0f);
}

TEST(Router, TurnsWithAViaBetweenLayers)
{
    Problem problem = grid(10, 10, 2, 10.0f);
    add_net(problem, {{2, 3, 0, 0}, {7, 8, 1, 1}});
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    EXPECT_EQ(solution->routes[0].size(), 3u);
    EXPECT_EQ(wire_cells(solution->routes[0]), 10u);
}

TEST(Router, ANetWithOneTerminalHasNoRoute)
{
    Problem problem = grid(4, 4, 2, 10.0f);
    add_net(problem, {{2, 3, 0, 0}});
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    EXPECT_TRUE(solution->routes[0].empty());
}

TEST(Router, KeepsToTheLayersOfANet)
{
    Problem problem = grid(10, 10, 6, 10.0f);
    add_net(problem, {{2, 3, 2, 2}, {7, 8, 2, 2}, {1, 9, 2, 3}}, 2);
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
}

TEST(Router, GoesRoundAWall)
{
    // Column 5 has no tracks across, but for the top row.
    Problem problem = grid(11, 40, 2, 10.0f);
    for (std::uint32_t y = 0; y < 39; ++y)
        problem.open[problem.at(0, 5, y)] = 0.0f;
    add_net(problem, {{2, 30, 0, 0}, {8, 30, 0, 0}});
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    EXPECT_EQ(overflow(problem, *solution), 0.0);
    EXPECT_EQ(wire_cells(solution->routes[0]), 6u + 2 * 9u);
}

TEST(Router, SpreadsNetsOverFreeRows)
{
    // Eight nets along one row with room for two in each: only the rows beside
    // it have room for the rest.
    Problem problem = grid(20, 20, 2, 2.0f);
    std::ranges::fill(problem.open.begin() + std::ptrdiff_t(problem.cells()), problem.open.end(), 20.0f);
    for (int i = 0; i < 8; ++i)
        add_net(problem, {{2, 10, 1, 1}, {17, 10, 1, 1}});
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    EXPECT_GT(solution->rounds.front().overflow, 0.0);
    EXPECT_EQ(solution->rounds[solution->best_round].overflow, 0.0);
    EXPECT_EQ(overflow(problem, *solution), 0.0);
}

TEST(Router, BalanceSpreadsWiresOverTheLayers)
{
    // 24 wires along a row, with room for all on the lowest layer.
    Problem problem = grid(30, 3, 3, 40.0f);
    for (int i = 0; i < 24; ++i)
        add_net(problem, {{0, 1, 0, 0}, {29, 1, 0, 0}});
    const auto on_top = [&](float balance) {
        const auto solution = solve(problem, {.balance = balance});
        EXPECT_TRUE(solution);
        std::size_t count = 0;
        for (const GridRoute &route : solution->routes)
            count += std::ranges::any_of(route, [](const Piece &piece) { return !piece.via() && piece.layer1 == 2; });
        return count;
    };
    EXPECT_EQ(on_top(0.0f), 0u);
    EXPECT_GE(on_top(0.75f), 8u);
}

TEST(Router, CountsWhatIsTakenBefore)
{
    Problem problem = grid(12, 12, 2, 4.0f);
    problem.taken.assign(problem.open.size(), 0.0f);
    for (std::uint32_t x = 4; x < 8; ++x)
        problem.taken[problem.at(0, x, 5)] = 4.0f;
    add_net(problem, {{1, 5, 0, 0}, {10, 5, 0, 0}});
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    EXPECT_EQ(overflow(problem, *solution), 0.0);
}

TEST(Router, AWideNetTakesMoreTracks)
{
    Problem problem = grid(10, 10, 2, 10.0f);
    problem.tracks.push_back({3.0f, 5.0f});
    add_net(problem, {{2, 3, 0, 0}, {7, 3, 0, 0}});
    problem.nets[0].tracks = 1;
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    EXPECT_FLOAT_EQ(solution->used[problem.at(0, 4, 3)], 3.0f);
}

TEST(Router, RandomNetsAreTreesThatFit)
{
    Problem problem = grid(60, 50, 6, 8.0f);
    add_random_nets(problem, 3000, 15);
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    EXPECT_GT(solution->rounds.front().overflow, 0.0);
    EXPECT_EQ(overflow(problem, *solution), 0.0);
}

TEST(Router, ReturnsTheBestRoundWhenNotEverythingFits)
{
    Problem problem = grid(30, 30, 4, 4.0f);
    add_random_nets(problem, 600, 20);
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    const auto least = std::ranges::min(solution->rounds, {}, &Round::overflow);
    EXPECT_GT(least.overflow, 0.0);
    EXPECT_LT(least.overflow, solution->rounds.front().overflow);
    EXPECT_EQ(solution->rounds[solution->best_round].overflow, least.overflow);
    EXPECT_NEAR(overflow(problem, *solution), least.overflow, least.overflow * 1e-3);
}

TEST(Router, SameRoutesWithAnyNumberOfThreads)
{
    Problem problem = grid(80, 80, 4, 4.0f);
    add_random_nets(problem, 1200, 20);
    std::vector<Solution> solutions;
    for (const std::size_t threads : {1, 2, 8})
    {
        const oneapi::tbb::global_control limit(oneapi::tbb::global_control::max_allowed_parallelism, threads);
        auto solution = solve(problem);
        ASSERT_TRUE(solution) << solution.error();
        solutions.push_back(std::move(*solution));
    }
    EXPECT_GT(solutions[0].rounds.size(), 1u);
    for (const Solution &other : solutions)
    {
        EXPECT_EQ(other.routes, solutions[0].routes);
        EXPECT_EQ(other.used, solutions[0].used);
    }
}

TEST(Router, LongNetsGoRoundAWallNearIt)
{
    // Column 300 has no tracks across, but for every 20th row.
    Problem problem = grid(600, 60, 2, 10.0f);
    for (std::uint32_t y = 0; y < 60; ++y)
        if (y % 20 != 0)
            problem.open[problem.at(0, 300, y)] = 0.0f;
    add_net(problem, {{10, 30, 0, 0}, {590, 30, 0, 0}});
    const auto solution = solve(problem);
    ASSERT_TRUE(solution) << solution.error();
    check(problem, *solution);
    EXPECT_EQ(overflow(problem, *solution), 0.0);
    EXPECT_EQ(wire_cells(solution->routes[0]), 580u + 2 * 10u);
}

TEST(Router, RandomLongNetsAreTreesThatFit)
{
    Problem problem = grid(200, 200, 4, 10.0f);
    add_random_nets(problem, 3000, 150);
    std::vector<Solution> solutions;
    for (const std::size_t threads : {1, 8})
    {
        const oneapi::tbb::global_control limit(oneapi::tbb::global_control::max_allowed_parallelism, threads);
        auto solution = solve(problem);
        ASSERT_TRUE(solution) << solution.error();
        solutions.push_back(std::move(*solution));
    }
    check(problem, solutions[0]);
    EXPECT_GT(solutions[0].rounds.front().overflow, 0.0);
    EXPECT_EQ(overflow(problem, solutions[0]), 0.0);
    EXPECT_EQ(solutions[1].routes, solutions[0].routes);
    EXPECT_EQ(solutions[1].used, solutions[0].used);
}

TEST(Router, SaysWhenALayerDirectionIsMissing)
{
    Problem problem = grid(10, 10, 3, 10.0f);
    add_net(problem, {{2, 3, 2, 2}, {7, 8, 2, 2}}, 2);
    const auto solution = solve(problem);
    ASSERT_FALSE(solution);
    EXPECT_NE(solution.error().find("vertical"), std::string::npos) << solution.error();
    problem.terminals[1].y = 3; // along one row, it needs none
    EXPECT_TRUE(solve(problem));
}

TEST(Router, TidyRemovesLoopsOverlapsAndLooseEnds)
{
    const std::vector<GridTerminal> terminals{{0, 0, 0, 0}, {4, 0, 0, 0}};
    GridRoute route{
        {0, 0, 3, 0, 0, 0}, {2, 0, 4, 0, 0, 0},                                         // overlap
        {1, 0, 1, 0, 0, 1}, {1, 0, 1, 2, 1, 1}, {1, 2, 1, 2, 0, 1}, {1, 2, 3, 2, 0, 0}, // a loop
        {3, 2, 3, 2, 0, 1}, {3, 0, 3, 2, 1, 1}, {3, 0, 3, 0, 0, 1},
        {4, 0, 4, 0, 0, 1}, {4, 0, 4, 5, 1, 1}, // leads nowhere
    };
    detail::tidy(route, terminals.data(), terminals.size());
    EXPECT_EQ(route, (GridRoute{{0, 0, 4, 0, 0, 0}}));
}
