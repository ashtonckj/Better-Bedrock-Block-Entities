// Plain executable, no framework: exit code 0 means every check passed.
#include "core/BakeRegistry.h"
#include "core/Model.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

using namespace bbbe::core;

namespace {

int gFailures = 0;
int gChecks   = 0;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        ++gChecks;                                                                                                     \
        if (!(condition)) {                                                                                            \
            ++gFailures;                                                                                               \
            std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #condition);                                         \
        }                                                                                                              \
    } while (false)

// The six faces of a box, the way a cube tessellator emits them.
std::array<std::array<Vec3f, 4>, 6> facesOf(Box const& b) {
    auto const [x0, y0, z0] = b.min;
    auto const [x1, y1, z1] = b.max;
    return {{
        {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}},
        {{{x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}}},
        {{{x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}}},
        {{{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}},
        {{{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}}},
        {{{x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}}},
    }};
}

bool near(float a, float b) { return std::abs(a - b) < 1e-4f; }

Shape chest(Horizontal facing) { return {ModelKind::SingleChest, 0, chestRotation(facing)}; }

void testBounds() {
    for (int f = 0; f < 4; ++f) {
        auto const base = cuboidBounds(chest(static_cast<Horizontal>(f)), 0);
        auto const lid  = cuboidBounds(chest(static_cast<Horizontal>(f)), 1);
        CHECK(base && near(base->min.y, 0) && near(base->max.y, 9.0f / 16));
        CHECK(lid && near(lid->min.y, 9.0f / 16) && near(lid->max.y, 14.0f / 16));
        CHECK(near(base->min.x, 1.0f / 16) && near(base->max.x, 15.0f / 16));
    }
    // The lock sticks out on the side the chest faces.
    CHECK(near(cuboidBounds(chest(Horizontal::South), 2)->max.z, 1));
    CHECK(near(cuboidBounds(chest(Horizontal::North), 2)->min.z, 0));
    CHECK(near(cuboidBounds(chest(Horizontal::West), 2)->min.x, 0));
    CHECK(near(cuboidBounds(chest(Horizontal::East), 2)->max.x, 1));
    // The shulker base (8 px tall) sits on the side opposite to its facing.
    auto const base = [](Face f) { return *cuboidBounds({ModelKind::ShulkerBox, 0, shulkerRotation(f)}, 0); };
    CHECK(near(base(Face::Up).min.y, 0) && near(base(Face::Up).max.y, 0.5f));
    CHECK(near(base(Face::Down).min.y, 0.5f));
    CHECK(near(base(Face::North).min.z, 0.5f));
    CHECK(near(base(Face::South).max.z, 0.5f));
    CHECK(near(base(Face::West).min.x, 0.5f));
    CHECK(near(base(Face::East).max.x, 0.5f));
    CHECK(!cuboidBounds(chest(Horizontal::South), 3));
}

void testRotationsAreProper() {
    auto const determinant = [](Rotation const& r) {
        auto const& m = r.m;
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
             + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    };
    for (int f = 0; f < 4; ++f) CHECK(determinant(chestRotation(static_cast<Horizontal>(f))) == 1);
    for (int f = 0; f < 6; ++f) CHECK(determinant(shulkerRotation(static_cast<Face>(f))) == 1);
}

void testPairing() {
    for (int f = 0; f < 4; ++f) {
        auto const facing = static_cast<Horizontal>(f);
        auto const step   = secondHalfOffset(facing);
        Pos const  a{-3, 70, 16}, b{a.x + step.x, a.y, a.z + step.z};
        CHECK(halfOf(a, b, facing) == 0);
        CHECK(halfOf(b, a, facing) == 1);
        CHECK(!halfOf(a, {a.x, a.y + 1, a.z}, facing));
        CHECK(!halfOf(a, {a.x + step.z, a.y, a.z + step.x}, facing));
    }
    CHECK((secondHalfOffset(Horizontal::South) == Pos{1, 0, 0}));
}

void testQuads() {
    std::vector<Shape> shapes;
    for (int f = 0; f < 4; ++f) {
        auto const r = chestRotation(static_cast<Horizontal>(f));
        shapes.push_back({ModelKind::SingleChest, 0, r});
        shapes.push_back({ModelKind::DoubleChest, 0, r});
        shapes.push_back({ModelKind::DoubleChest, 1, r});
    }
    for (int f = 0; f < 6; ++f) shapes.push_back({ModelKind::ShulkerBox, 0, shulkerRotation(static_cast<Face>(f))});
    for (auto const& shape : shapes) {
        for (int c = 0; c < cuboidCount(shape.kind); ++c) {
            auto const bounds = cuboidBounds(shape, c);
            CHECK(bounds.has_value());
            int visible = 0;
            for (auto const& face : facesOf(*bounds)) {
                auto const quad = mapQuad(shape, c, face, 1e-3f);
                CHECK(quad.has_value());
                if (!quad) continue;
                visible += quad->visible;
                for (auto const& uv : quad->uv) CHECK(uv.u >= 0 && uv.u <= 1 && uv.v >= 0 && uv.v <= 1);
                // Same corners in another order and slightly off must give the same texture coordinates.
                std::array<Vec3f, 4> moved{face[2], face[3], face[0], face[1]};
                for (auto& p : moved) p.y += 0.004f;
                auto const again = mapQuad(shape, c, moved, 0.01f);
                CHECK(again && near(again->uv[0].u, quad->uv[2].u) && near(again->uv[0].v, quad->uv[2].v));
                CHECK(!mapQuad(shape, c, moved, 1e-3f));
            }
            CHECK(visible == (shape.kind == ModelKind::DoubleChest ? 4 : 5));
        }
    }
    auto const  south = chest(Horizontal::South);
    auto const  faces = facesOf(*cuboidBounds(south, 0));
    std::array  twisted{faces[0][0], faces[0][1], faces[1][0], faces[1][1]};
    CHECK(!mapQuad(south, 0, twisted, 1e-3f)); // a diagonal cut is not a face
    // Front of the base: 14..28 x 34..43 in a 64 px texture, lower left corner first.
    auto const front = mapQuad(south, 0, faces[3], 1e-3f);
    CHECK(near(front->uv[0].u * 64, 14) && near(front->uv[0].v * 64, 43));
    CHECK(near(front->uv[2].u * 64, 28) && near(front->uv[2].v * 64, 34));
}

struct World {
    BakeRegistry registry;
    int          made{};
    int          block{};

    bool visit(int& actor, Pos pos, bool animating, std::int64_t now, void const* paired = nullptr) {
        return registry.visit({&actor, pos, &block, paired, animating}, now, [&] {
            ++made;
            auto part   = std::make_shared<Part>();
            part->pos   = pos;
            part->block = &block;
            return std::vector<PartPtr>{part};
        });
    }

    // What the mesher does for one block.
    void mesh(Pos pos, std::int64_t now) {
        auto const part = registry.find(pos, &block);
        if (!part) return;
        std::int64_t none = 0;
        if (part->wanted) part->bakedAt.compare_exchange_strong(none, now);
        else part->bakedAt = 0;
    }
};

void testLifecycle() {
    World world;
    int   actor{};
    Pos   pos{-1, 64, 17};
    CHECK(!world.registry.mayContain(&world.block));
    CHECK(!world.visit(actor, pos, false, 1000)); // first sight: drawn by vanilla, bake requested
    CHECK(world.registry.mayContain(&world.block));
    auto rebuilds = world.registry.takeRebuilds(8);
    CHECK(rebuilds.size() == 1 && (rebuilds[0].subChunk == Pos{-1, 4, 1}) && !rebuilds[0].urgent);
    CHECK(!world.visit(actor, pos, false, 1100)); // not baked yet
    CHECK(world.registry.takeRebuilds(8).empty()); // and not asked for again right away
    world.mesh(pos, 1200);
    CHECK(!world.visit(actor, pos, false, 1300)); // hand-off: both drawn
    CHECK(world.visit(actor, pos, false, 1500));  // baked
    CHECK(world.made == 1);

    CHECK(!world.visit(actor, pos, true, 2000)); // lid opens: vanilla draws at once
    rebuilds = world.registry.takeRebuilds(8);
    CHECK(rebuilds.size() == 1 && rebuilds[0].urgent);
    world.mesh(pos, 2010);
    CHECK(!world.visit(actor, pos, true, 2100));
    CHECK(!world.visit(actor, pos, false, 3000)); // closed again
    CHECK(world.registry.takeRebuilds(8).size() == 1);
    CHECK(!world.visit(actor, pos, false, 9000)); // never hidden before the mesher confirms
    world.mesh(pos, 9010);
    CHECK(world.visit(actor, pos, false, 9500));

    int replacement{}; // a new chest at the same place must be drawn until it is baked itself
    CHECK(!world.visit(replacement, pos, false, 9600));
    CHECK(world.made == 2);
}

void testPairChangeRebakes() {
    World world;
    int   actor{}, other{};
    Pos   pos{0, 0, 0};
    world.visit(actor, pos, false, 1);
    world.mesh(pos, 2);
    CHECK(world.visit(actor, pos, false, 1000));
    (void)world.registry.takeRebuilds(8);
    CHECK(!world.visit(actor, pos, false, 1001, &other));
    CHECK(world.made == 2);
    CHECK(world.registry.takeRebuilds(8).size() == 1);
}

void testGivesUpAndLimits() {
    World world;
    int   actor{};
    for (std::int64_t t = 0; t < 100000; t += 100) world.visit(actor, {0, 0, 0}, false, t);
    CHECK(world.registry.counts().givenUp == 1);
    std::array<int, 40> actors{};
    for (int i = 0; i < 40; ++i) world.visit(actors[i], {i * 16, 0, 0}, false, 100000);
    CHECK(world.registry.takeRebuilds(16).size() == 16);
    CHECK(world.registry.takeRebuilds(100).size() == 24);
    world.registry.releaseAll();
    CHECK(world.registry.takeRebuilds(100).size() == 40);
    CHECK(!world.registry.find({0, 0, 0}, &world.block));
    world.visit(actor, {0, 0, 0}, false, 200000);
    world.registry.sweep(200001);
    CHECK(world.registry.counts().tracked == 1);
    world.registry.sweep(200000 + world.registry.settings.forgetMs);
    CHECK(world.registry.counts().tracked == 0);
    world.registry.clear();
    CHECK(!world.registry.mayContain(&world.block));
}

// Meshers racing with the main thread: a hidden chest must always be one the mesher has baked.
void testThreads() {
    World             world;
    std::atomic<bool> stop{false};
    std::vector<int>  actors(64);
    auto const        posOf = [](int i) { return Pos{i * 3, i % 5, -i}; };
    std::vector<std::thread> meshers;
    for (int t = 0; t < 4; ++t)
        meshers.emplace_back([&] {
            while (!stop)
                for (int i = 0; i < 64; ++i) world.mesh(posOf(i), 1);
        });
    int hidden = 0;
    for (std::int64_t frame = 0; frame < 3000; ++frame) {
        for (int i = 0; i < 64; ++i) hidden += world.visit(actors[i], posOf(i), (frame / 100 + i) % 7 == 0, 1000 + frame);
        (void)world.registry.takeRebuilds(16);
        if (frame % 1000 == 999) world.registry.releaseAll();
    }
    stop = true;
    for (auto& thread : meshers) thread.join();
    CHECK(hidden > 0);
}

// `--dump` prints every visible quad for the offline preview: shape, corners, texture coordinates.
void dump() {
    auto const print = [](char const* name, Shape const& shape, Pos offset) {
        for (int c = 0; c < cuboidCount(shape.kind); ++c)
            for (auto const& face : facesOf(*cuboidBounds(shape, c))) {
                auto const quad = mapQuad(shape, c, face, 1e-3f);
                if (!quad || !quad->visible) continue;
                std::printf("%s", name);
                for (int i = 0; i < 4; ++i)
                    std::printf(
                        " %g %g %g %g %g",
                        face[i].x + offset.x,
                        face[i].y + offset.y,
                        face[i].z + offset.z,
                        quad->uv[i].u,
                        quad->uv[i].v
                    );
                std::printf("\n");
            }
    };
    for (int f = 0; f < 4; ++f) {
        auto const facing = static_cast<Horizontal>(f);
        auto const r      = chestRotation(facing);
        auto const name   = std::to_string(f);
        print(("single" + name).c_str(), {ModelKind::SingleChest, 0, r}, {});
        print(("double" + name).c_str(), {ModelKind::DoubleChest, 0, r}, {});
        print(("double" + name).c_str(), {ModelKind::DoubleChest, 1, r}, secondHalfOffset(facing));
    }
    for (int f = 0; f < 6; ++f)
        print(("shulker" + std::to_string(f)).c_str(), {ModelKind::ShulkerBox, 0, shulkerRotation(static_cast<Face>(f))}, {});
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--dump") == 0) {
        dump();
        return 0;
    }
    testBounds();
    testRotationsAreProper();
    testPairing();
    testQuads();
    testLifecycle();
    testPairChangeRebakes();
    testGivesUpAndLimits();
    testThreads();
    std::printf("%d checks, %d failed\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
