// Plain executable, no framework: exit code 0 means every check passed.
#include "core/BakeRegistry.h"
#include "core/Banner.h"
#include "core/Model.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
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
    return {
        {
         {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}},
         {{{x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}}},
         {{{x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}}},
         {{{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}},
         {{{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}}},
         {{{x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}}},
         }
    };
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
    // The shulker lid (its closed part is 8 px tall) sits on the side it faces.
    auto const lid = [](Face f) { return *cuboidBounds({ModelKind::ShulkerBox, 0, shulkerRotation(f)}, 0); };
    CHECK(near(lid(Face::Up).min.y, 0.5f) && near(lid(Face::Up).max.y, 1));
    CHECK(near(lid(Face::Down).max.y, 0.5f));
    CHECK(near(lid(Face::North).max.z, 0.5f));
    CHECK(near(lid(Face::South).min.z, 0.5f));
    CHECK(near(lid(Face::West).max.x, 0.5f));
    CHECK(near(lid(Face::East).min.x, 0.5f));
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
    for (int f = 0; f < 6; ++f) {
        auto const face = static_cast<Face>(f);
        shapes.push_back({ModelKind::ShulkerBox, 0, shulkerRotation(face)});
        shapes.push_back(piston(ModelKind::PistonHead, face));
        shapes.push_back(piston(ModelKind::PistonArm, face));
    }
    for (int f = 0; f < 4; ++f) {
        shapes.push_back({ModelKind::Bed, 0, bedRotation(static_cast<Horizontal>(f))});
        shapes.push_back({ModelKind::Bed, 1, bedRotation(static_cast<Horizontal>(f))});
        for (auto const kind :
             {ModelKind::MobHead, ModelKind::PlayerHead, ModelKind::DragonHead, ModelKind::PiglinHead}) {
            shapes.push_back(wallHead(kind, static_cast<Horizontal>(f)));
            shapes.push_back(floorHead(kind, static_cast<float>(f) * 22.5f));
        }
    }
    shapes.push_back({ModelKind::Bell, 0, bellRotation()});
    shapes.push_back(banner(ModelKind::StandingBanner, 22.5f, nullptr));
    shapes.push_back(banner(ModelKind::WallBanner, 90, nullptr));
    for (int f = 0; f < 4; ++f) {
        auto const facing = static_cast<Horizontal>(f);
        for (auto const kind :
             {ModelKind::StandingSign,
              ModelKind::WallSign,
              ModelKind::WallHangingSign,
              ModelKind::CeilingHangingSign,
              ModelKind::AttachedHangingSign})
            shapes.push_back(sign(kind, degreesOf(facing) + (kind == ModelKind::StandingSign ? 22.5f : 0)));
        shapes.push_back(decoratedPot(facing));
        for (auto const kind :
             {ModelKind::StandingGolem, ModelKind::SittingGolem, ModelKind::RunningGolem, ModelKind::StarGolem})
            shapes.push_back(golem(kind, facing));
    }
    for (auto const& shape : shapes) {
        for (int c = 0; c < cuboidCount(shape); ++c) {
            auto const bounds = cuboidBounds(shape, c);
            if (shape.kind == ModelKind::Bed && !bounds) continue; // the legs of the other half
            CHECK(bounds.has_value());
            int visible = 0;
            for (auto const& face : facesOf(*bounds)) {
                auto const quad = mapQuad(shape, c, face, 1e-3f);
                CHECK(quad.has_value());
                if (!quad) continue;
                visible += quad->visible;
                for (auto const& uv : quad->uv)
                    CHECK(uv.u > -1e-5f && uv.u < 1.00001f && uv.v > -1e-5f && uv.v < 1.00001f);
                if (!isMoved(shape, c))
                    for (int i = 0; i < 4; ++i)
                        CHECK(near(quad->corners[i].x, face[i].x) && near(quad->corners[i].y, face[i].y));
                // Same corners in another order and slightly off must give the same texture coordinates.
                std::array<Vec3f, 4> moved{face[2], face[3], face[0], face[1]};
                for (auto& p : moved) p.y += 0.004f; // off the exact corners, as in far away places
                auto const again = mapQuad(shape, c, moved, 0.01f);
                CHECK(again && near(again->uv[0].u, quad->uv[2].u) && near(again->uv[0].v, quad->uv[2].v));
                CHECK(!mapQuad(shape, c, moved, 1e-3f));
            }
            // The mask for the game must name the same faces; facesOf() lists them in the order of Face.
            unsigned mask = 0;
            for (unsigned f = 0; f < 6; ++f)
                if (auto const quad = mapQuad(shape, c, facesOf(*bounds)[f], 1e-3f); quad && quad->visible)
                    mask |= 1u << f;
            CHECK(mask == visibleFaces(shape, c));
            if (shape.kind == ModelKind::SingleChest) CHECK(visible == 5);
            if (shape.kind == ModelKind::DoubleChest) CHECK(visible == 4);
        }
    }
    auto const south = chest(Horizontal::South);
    auto const faces = facesOf(*cuboidBounds(south, 0));
    std::array twisted{faces[0][0], faces[0][1], faces[1][0], faces[1][1]};
    CHECK(!mapQuad(south, 0, twisted, 1e-3f)); // a diagonal cut is not a face
    // Front of the base: 14..28 x 34..43 in a 64 px texture, lower left corner first.
    auto const front = mapQuad(south, 0, faces[3], 1e-3f);
    CHECK(near(front->uv[0].u * 64, 14) && near(front->uv[0].v * 64, 43));
    CHECK(near(front->uv[2].u * 64, 28) && near(front->uv[2].v * 64, 34));
}

// The space all final quads of a shape take up.
Box extentOf(Shape const& shape) {
    Box extent{
        {99,  99,  99 },
        {-99, -99, -99}
    };
    for (int c = 0; c < cuboidCount(shape); ++c)
        for (auto const& face : facesOf(*cuboidBounds(shape, c)))
            for (auto const& p : mapQuad(shape, c, face, 1e-3f)->corners)
                for (int axis = 0; axis < 3; ++axis) {
                    extent.min[axis] = std::min(extent.min[axis], p[axis]);
                    extent.max[axis] = std::max(extent.max[axis], p[axis]);
                }
    return extent;
}

void testBedsBellsAndHeads() {
    auto const bounds = [](Shape const& shape, int c) { return *cuboidBounds(shape, c); };
    for (int f = 0; f < 4; ++f) {
        auto const  direction = static_cast<Horizontal>(f);
        Shape const head{ModelKind::Bed, 0, bedRotation(direction)}, foot{ModelKind::Bed, 1, bedRotation(direction)};
        for (auto const& half : {head, foot}) {
            CHECK(near(bounds(half, 0).min.y, 3.0f / 16) && near(bounds(half, 0).max.y, 9.0f / 16));
            CHECK(near(bounds(half, 0).min.x, 0) && near(bounds(half, 0).max.z, 1));
            CHECK(visibleFaces(half, 0) != 0x3F); // the halves touch
        }
        // Two legs each, below the mattress and at the outer end.
        int headLegs = 0, footLegs = 0;
        for (int c = 1; c < 5; ++c) {
            if (auto const leg = cuboidBounds(head, c)) {
                ++headLegs;
                CHECK(near(leg->min.y, 0) && near(leg->max.y, 3.0f / 16));
                Vec3f const middle{(leg->min.x + leg->max.x) / 2 - 0.5f, 0, (leg->min.z + leg->max.z) / 2 - 0.5f};
                auto const  ahead = secondHalfOffset(static_cast<Horizontal>((f + 1) % 4)); // = the direction itself
                CHECK(middle.x * static_cast<float>(ahead.x) + middle.z * static_cast<float>(ahead.z) > 0.3f);
            }
            footLegs += cuboidBounds(foot, c).has_value();
        }
        CHECK(headLegs == 2 && footLegs == 2);

        // The face of a head on a wall looks away from the wall, which is behind it.
        auto const  shape = wallHead(ModelKind::MobHead, direction);
        auto const  box   = extentOf(shape);
        Vec3f const c{(box.min.x + box.max.x) / 2, (box.min.y + box.max.y) / 2, (box.min.z + box.max.z) / 2};
        auto const  front = movedDirection(shape, 0, {0, 0, -1});
        auto const  south = chestRotation(direction).apply({0, 0, 1});
        CHECK(near(front.x, south.x) && near(front.z, south.z));
        CHECK(near(c.x, 0.5f - 0.24f * south.x) && near(c.y, 0.5f) && near(c.z, 0.5f - 0.24f * south.z));
    }
    auto const floor = extentOf(floorHead(ModelKind::MobHead, 0));
    CHECK(near(floor.min.y, 0) && near(floor.max.y, 0.5f) && near(floor.min.x, 0.25f));
    auto const east =
        movedDirection(floorHead(ModelKind::MobHead, 90), 0, {0, 0, -1}); // placed by a player looking west
    CHECK(near(east.x, 1) && near(east.z, 0));
    // A dragon head stands on the ground and reaches far out of its block; what the game tessellates does not.
    auto const dragon = extentOf(floorHead(ModelKind::DragonHead, 0));
    CHECK(dragon.min.y > -0.16f && dragon.min.y < 0.01f); // the tip of the open jaw dips a little
    CHECK(dragon.min.z < -0.6f && dragon.max.z < 1);
    for (int c = 0; c < cuboidCount(ModelKind::DragonHead); ++c) {
        auto const box = bounds(floorHead(ModelKind::DragonHead, 45), c);
        for (int axis = 0; axis < 3; ++axis) CHECK(box.min[axis] > -0.002f && box.max[axis] < 1.002f);
        CHECK(isMoved(floorHead(ModelKind::DragonHead, 45), c));
    }
    CHECK(!isMoved(chest(Horizontal::West), 0) && !isMoved(floorHead(ModelKind::MobHead, 0), 0));
    CHECK(near(extentOf(floorHead(ModelKind::PiglinHead, 0)).min.y, 0));
    // Measured in a screenshot of the vanilla bell: the beam it hangs from is at 10 to 12.
    CHECK(near(bounds({ModelKind::Bell, 0, bellRotation()}, 0).max.y, 10.0f / 16));
    CHECK(near(bounds({ModelKind::Bell, 0, bellRotation()}, 1).min.y, 1.0f / 16));
    // The posts of all other bells end at 13, and the bell has to reach them.
    CHECK(near(bounds(bell(true), 0).max.y, 10.0f / 16));
    CHECK(std::abs(bounds(bell(false), 0).max.y - 13.0f / 16) < 0.002f);
    auto const hanging = extentOf(bell(false)), swinging = extentOf(ringing(bell(false), Horizontal::East, 0));
    for (int axis = 0; axis < 3; ++axis) CHECK(near(hanging.max[axis], swinging.max[axis]));
}

void testSignsAndPots() {
    auto const standing = extentOf(sign(ModelKind::StandingSign, 0));
    // Measured in a recording of the vanilla sign; its foot is a little below the ground.
    CHECK(standing.min.y < 0 && standing.min.y > -0.1f && std::abs(standing.max.y - 1) < 0.003f);

    // The same sign by way of a matrix, as the game reports it.
    auto      shape = sign(ModelKind::StandingSign, 90);
    Placement west; // x of the model to z, z to x, y upside down
    west.m[0][2] = 0.645f / 16, west.m[0][3] = 0.5f;
    west.m[1][1] = -0.645f / 16, west.m[1][3] = 0.4367f;
    west.m[2][0] = -0.645f / 16, west.m[2][3] = 0.5f;
    auto const computed = extentOf(shape);
    shape.placement     = west;
    auto const placed   = extentOf(shape);
    for (int axis = 0; axis < 3; ++axis)
        CHECK(near(placed.min[axis], computed.min[axis]) && near(placed.max[axis], computed.max[axis]));
    CHECK(isMoved(shape, 0) && near(movedDirection(shape, 0, {0, 1, 0}).y, 1));
    for (int f = 0; f < 4; ++f) {
        auto const facing = static_cast<Horizontal>(f);
        auto const south  = chestRotation(facing).apply({0, 0, 1});
        auto const shape  = sign(ModelKind::WallSign, degreesOf(facing));
        auto const front  = movedDirection(shape, 0, {0, 0, 1});
        CHECK(near(front.x, south.x) && near(front.z, south.z));
        auto const  box = extentOf(shape);
        Vec3f const middle{(box.min.x + box.max.x) / 2 - 0.5f, 0, (box.min.z + box.max.z) / 2 - 0.5f};
        CHECK(near(middle.x, -0.4375f * south.x) && near(middle.z, -0.4375f * south.z)); // at the wall behind it
        for (auto const kind :
             {ModelKind::WallHangingSign, ModelKind::CeilingHangingSign, ModelKind::AttachedHangingSign}) {
            auto const hanging = extentOf(sign(kind, degreesOf(facing)));
            CHECK(near(hanging.min.y, 0) && near(hanging.max.y, 1)); // from the ceiling to the floor
        }
    }
    CHECK(
        cuboidCount(ModelKind::WallHangingSign) <= MaxCuboids
        && cuboidCount(ModelKind::AttachedHangingSign) <= MaxCuboids
    );

    // The front of a pot carries the fourth design, and its left side, seen from the front, the second.
    auto const pot     = decoratedPot(Horizontal::South);
    auto const texture = [&](int side) {
        return mapQuad(pot, 0, facesOf(*cuboidBounds(pot, 0))[side], 1e-3f)->texture;
    };
    CHECK(texture(3) == 4 && texture(2) == 1 && texture(4) == 2 && texture(5) == 3 && texture(1) == 0);
    CHECK(near(extentOf(pot).max.y, 20.0f / 16 - 0.1f / 16));
}

void testPistons() {
    Vec3f const directions[]{
        {0,  -1, 0 },
        {0,  1,  0 },
        {0,  0,  -1},
        {0,  0,  1 },
        {-1, 0,  0 },
        {1,  0,  0 }
    };
    for (int f = 0; f < 6; ++f) {
        auto const face = static_cast<Face>(f);
        auto const head = piston(ModelKind::PistonHead, face);
        CHECK(!isMoved(head, 0)); // the game lights its sides like those of the body
        auto const box = extentOf(head), arm = extentOf(piston(ModelKind::PistonArm, face));
        for (int axis = 0; axis < 3; ++axis) {
            float const d = directions[f][axis];
            // The head covers the outermost quarter of the block, and the arm reaches a quarter into the body.
            CHECK(near(box.min[axis], d > 0 ? 0.75f : 0) && near(box.max[axis], d < 0 ? 0.25f : 1));
            CHECK(near(arm.min[axis], d > 0 ? -0.25f : 0) && near(arm.max[axis], d < 0 ? 1.25f : 1));
        }
        CHECK(!(visibleFaces(head, 0) & 1u << (f ^ 1))); // the side that lies on the body
        CHECK(visibleFaces(piston(ModelKind::PistonArm, face), 0) == 0x3F);
        if (f < 2) continue;
        // On its side a piston has the same edge of the model at the top, whichever way it faces.
        auto const top = pistonRotation(face).apply({0, 0, -1}), front = pistonRotation(face).apply({0, 1, 0});
        CHECK(near(top.x, 0) && near(top.y, 1) && near(top.z, 0));
        for (int axis = 0; axis < 3; ++axis) CHECK(near(front[axis], directions[f][axis]));
    }
}

void testMotion() {
    auto const moving = [](Shape shape, float motion) {
        shape.moving = true;
        shape.motion = motion;
        return shape;
    };
    for (int f = 0; f < 4; ++f) {
        auto const facing = static_cast<Horizontal>(f);
        auto const front  = chestRotation(facing).apply({0, 0, 1});
        auto const shut   = extentOf(moving(chest(facing), 0));
        CHECK(near(shut.max.y, 14.0f / 16) && near(shut.min.y, 0));
        // Wide open the lid stands upright at the back, 5 pixels thick.
        auto const open = moving(chest(facing), 1);
        CHECK(near(extentOf(open).max.y, 24.0f / 16)); // the latch; the lid ends a pixel lower
        for (auto const& face : facesOf(*cuboidBounds(open, 1)))
            for (auto const& p : mapQuad(open, 1, face, 1e-3f)->corners) {
                float const towardsFront = (p.x - 0.5f) * front.x + (p.z - 0.5f) * front.z;
                CHECK(p.y > 8.99f / 16 && p.y < 23.01f / 16);
                CHECK(towardsFront < -1.99f / 16 && towardsFront > -12.01f / 16);
            }
        // Halves of a double chest fit together in every position.
        for (int half = 0; half < 2; ++half) {
            auto const box = extentOf(moving({ModelKind::DoubleChest, half, chestRotation(facing)}, 0.4f));
            CHECK(box.max.y > 1);
        }
    }
    for (int f = 0; f < 6; ++f) {
        Shape const box{ModelKind::ShulkerBox, 0, shulkerRotation(static_cast<Face>(f))};
        auto const  shut = extentOf(moving(box, 0)), open = extentOf(moving(box, 1));
        int const   axis = f < 2 ? 1 : f < 4 ? 2 : 0;
        CHECK(std::abs(shut.max[axis] - shut.min[axis] - 1) < 0.01f);
        CHECK(std::abs(open.max[axis] - open.min[axis] - 1.5f) < 0.01f);
        // Nothing lies in the same plane as a neighbor, whose faces would flicker through.
        for (int a = 0; a < 3; ++a) CHECK(shut.min[a] > 0.001f && shut.max[a] < 0.999f);
        auto const& attached = f % 2 == 1 ? open.min[axis] : open.max[axis];
        CHECK(attached > 0.001f && attached < 0.999f);
    }
    // As in the game the lid of a shulker box does most of its way early and turns once around.
    Shape const box{ModelKind::ShulkerBox, 0, shulkerRotation(Face::Up)};
    CHECK(std::abs(extentOf(moving(box, 0.5f)).max.y - (1 + 0.875f / 2)) < 0.01f);
    for (float const motion : {0.0f, 1.0f})
        CHECK(near(movedDirection(moving(box, motion), 0, {0, 0, 1}).z, movedDirection(box, 0, {0, 0, 1}).z));
    // Heads at the start of their motion look as they do at rest.
    for (auto const kind : {ModelKind::DragonHead, ModelKind::PiglinHead}) {
        auto const head = floorHead(kind, 30);
        auto const a = extentOf(head), b = extentOf(moving(head, 0)), c = extentOf(moving(head, 2));
        for (int axis = 0; axis < 3; ++axis) CHECK(std::abs(a.min[axis] - b.min[axis]) < 1e-3f);
        CHECK(std::abs(a.min.y - c.min.y) + std::abs(a.max.x - c.max.x) + std::abs(a.min.x - c.min.x) > 1e-3f);
    }
    Shape const bell{ModelKind::Bell, 0, bellRotation()};
    auto const  still = extentOf(bell), before = extentOf(ringing(bell, Horizontal::East, 0));
    for (int axis = 0; axis < 3; ++axis) CHECK(near(still.min[axis], before.min[axis]));
    auto const hit = extentOf(ringing(bell, Horizontal::East, 4));
    CHECK(near(extentOf(ringing(bell, Horizontal::East, 29.9f)).max.x, still.max.x)); // no jump at the end
    // Away from the side that was hit.
    CHECK(hit.min.x < still.min.x - 0.05f && near(hit.min.z, still.min.z));
    CHECK(extentOf(ringing(bell, Horizontal::West, 4)).max.x > still.max.x + 0.05f);
    CHECK(extentOf(ringing(bell, Horizontal::South, 4)).min.z < still.min.z - 0.05f);
    CHECK(extentOf(ringing(bell, Horizontal::North, 4)).max.z > still.max.z + 0.05f);
    auto const pot = decoratedPot(Horizontal::South);
    CHECK(near(extentOf(wobbling(pot, true, 1)).max.y, extentOf(pot).max.y));
    CHECK(extentOf(wobbling(pot, false, 0.15f)).max.x > extentOf(pot).max.x + 0.01f);
}

void testGolems() {
    for (auto const kind :
         {ModelKind::StandingGolem, ModelKind::SittingGolem, ModelKind::RunningGolem, ModelKind::StarGolem}) {
        auto const box = extentOf(golem(kind, Horizontal::South));
        CHECK(box.min.y > -0.05f && box.min.y < 0.12f); // stands or sits on the ground
        CHECK(box.max.y > 1.2f && box.max.y < 1.51f);
    }
    auto const sitting = extentOf(golem(ModelKind::SittingGolem, Horizontal::South));
    auto const star    = extentOf(golem(ModelKind::StarGolem, Horizontal::South));
    auto const upright = extentOf(golem(ModelKind::StandingGolem, Horizontal::South));
    CHECK(sitting.max.y < upright.max.y - 0.2f);                           // lower
    CHECK(star.max.x - star.min.x > upright.max.x - upright.min.x + 0.1f); // arms stretched out
    CHECK(near(movedDirection(golem(ModelKind::StandingGolem, Horizontal::West), 1, {0, 0, -1}).x, -1));
}

void testBanners() {
    // Plain cloth is one piece per side and edge, whatever is painted on with no cover at all.
    FlagPattern const nothing;
    Tint const        red{0.7f, 0.2f, 0.1f}, white{1, 1, 1};
    FlagLayer const   invisible{&nothing, red};
    CHECK(cutFlag(white, {}).size() == 6 && cutFlag(white, {&invisible, 1}).size() == 6);

    // A stripe on the left as seen from the front, and with it on the right as seen from behind.
    FlagPattern stripe;
    for (int y = 0; y < FlagHeight; ++y)
        for (int x = 0; x < 6; ++x) {
            stripe.cover[static_cast<std::size_t>(y * FlagWidth * 2 + x)]                     = 255;
            stripe.cover[static_cast<std::size_t>(y * FlagWidth * 2 + FlagWidth * 2 - 1 - x)] = 255;
        }
    FlagLayer const layer{&stripe, red};
    auto            flag = std::make_shared<Flag>();
    flag->pieces         = cutFlag(white, {&layer, 1});
    CHECK(flag->pieces.size() == 4 + 2 + 2 * 2);
    auto const shape = banner(ModelKind::StandingBanner, 0, flag);
    CHECK(cuboidCount(shape) == cuboidCount(ModelKind::StandingBanner) + 10);
    float redLeft = 9, redRight = -9, area[2]{};
    int   index = 0;
    for (int c = cuboidCount(ModelKind::StandingBanner); c < cuboidCount(shape); ++c) {
        int        visible = 0;
        auto const side    = flag->pieces[static_cast<std::size_t>(index++)].side;
        for (auto const& face : facesOf(*cuboidBounds(shape, c))) {
            auto const quad = mapQuad(shape, c, face, 1e-3f);
            CHECK(quad.has_value());
            if (!quad || !quad->visible) continue;
            ++visible;
            float low = 9, high = -9, top = 9, bottom = -9;
            for (int i = 0; i < 4; ++i) {
                low = std::min(low, quad->uv[i].u), high = std::max(high, quad->uv[i].u);
                top = std::min(top, quad->uv[i].v), bottom = std::max(bottom, quad->uv[i].v);
                if (quad->tint.g > 0.5f) continue;
                redLeft = std::min(redLeft, quad->corners[i].x), redRight = std::max(redRight, quad->corners[i].x);
            }
            if (side == FlagSide::Front || side == FlagSide::Back)
                area[side == FlagSide::Back] += (high - low) * (bottom - top) * 64 * 64;
        }
        CHECK(visible == 1);
    }
    float const pixel = 0.643f / 16;
    CHECK(near(redLeft, 0.5f - 10 * pixel) && near(redRight, 0.5f - 3.95f * pixel)); // the same place from both sides
    // All of both sides, with just enough overlap to hide rounding.
    for (float const a : area) CHECK(a > 800.5f && a < 806);

    // Something as busy as a gradient is simplified rather than cut into single pixels.
    FlagPattern noise;
    for (std::size_t i = 0; i < noise.cover.size(); ++i) noise.cover[i] = static_cast<std::uint8_t>(i * 7919 % 256);
    FlagLayer const busy{&noise, red};
    CHECK(cutFlag(white, {&busy, 1}).size() < 1700);
}

// The visible faces of a closed shulker box must tile its six sides exactly: any overlap is z-fighting.
void testShulkerHasNoOverlap() {
    for (int f = 0; f < 6; ++f) {
        Shape const                       shape{ModelKind::ShulkerBox, 0, shulkerRotation(static_cast<Face>(f))};
        std::map<std::array<int, 3>, int> cover; // side, then pixel on that side
        for (int c = 0; c < cuboidCount(shape); ++c) {
            auto const bounds = *cuboidBounds(shape, c);
            for (int side = 0; side < 6; ++side) {
                auto const quad = mapQuad(shape, c, facesOf(bounds)[side], 1e-3f);
                if (!quad->visible) continue;
                int const axis = side < 2 ? 1 : side < 4 ? 2 : 0, a = (axis + 1) % 3, b = (axis + 2) % 3;
                CHECK(near(side % 2 ? bounds.max[axis] : bounds.min[axis], side % 2 ? 1.0f : 0.0f));
                for (int x = std::lround(bounds.min[a] * 16); x < std::lround(bounds.max[a] * 16); ++x)
                    for (int y = std::lround(bounds.min[b] * 16); y < std::lround(bounds.max[b] * 16); ++y)
                        ++cover[{side, x, y}];
            }
        }
        CHECK(cover.size() == 6 * 16 * 16);
        for (auto const& [pixel, count] : cover) CHECK(count == 1);
    }
}

struct World {
    BakeRegistry registry;
    int          made{};
    int          block{};
    int          geometries[16]{};
    int          nextGeometry{};

    PartPtr part(Pos pos) {
        auto part   = std::make_shared<Part>();
        part->pos   = pos;
        part->block = &block;
        return part;
    }

    bool visit(int& actor, Pos pos, bool animating, std::int64_t now) {
        return registry.visit({&actor, pos, &block, nullptr, animating}, now, [&] {
            ++made;
            return std::vector<PartPtr>{part(pos)};
        });
    }

    bool visitPair(int& actor, Pos pos, int& other, Pos otherPos, std::int64_t now) {
        return registry.visit({&actor, pos, &block, &other, false}, now, [&] {
            ++made;
            return std::vector<PartPtr>{part(pos), part(otherPos)};
        });
    }

    // What the mesher does for a sub-chunk; the result is not on screen yet.
    void const* build(Pos subChunk, std::vector<Pos> const& blocks, std::int64_t now) {
        std::vector<PartPtr> emitted;
        for (auto const& pos : blocks) {
            auto const part = registry.find(pos, &block);
            if (!part) continue;
            std::int64_t none = 0;
            if (part->wanted) {
                part->bakedAt.compare_exchange_strong(none, now);
                emitted.push_back(part);
            } else part->bakedAt = 0;
        }
        void const* const geometry = &geometries[nextGeometry++ % 16];
        registry.built(subChunk, geometry, std::move(emitted));
        return geometry;
    }

    void rebuildAndShow(Pos pos, std::int64_t now) {
        registry.shown(subChunkOf(pos), build(subChunkOf(pos), {pos}, now));
    }
};

void testLifecycle() {
    World     world;
    int       actor{};
    Pos const pos{-1, 64, 17};
    int       elsewhere{};
    world.visit(elsewhere, {500, 0, 0}, false, 0);
    world.rebuildAndShow({500, 0, 0}, 1); // the game does report what is on screen
    (void)world.registry.takeRebuilds(8);
    CHECK(!world.visit(actor, pos, false, 1000)); // first sight: drawn by vanilla, bake requested
    CHECK(world.registry.mayContain(&world.block));
    auto rebuilds = world.registry.takeRebuilds(8);
    CHECK(rebuilds.size() == 1 && (rebuilds[0].subChunk == Pos{-1, 4, 1}) && !rebuilds[0].urgent);
    CHECK(!world.visit(actor, pos, false, 1100));
    CHECK(world.registry.takeRebuilds(8).empty()); // not asked for again right away
    auto const* mesh = world.build(subChunkOf(pos), {pos}, 1200);
    CHECK(
        !world.visit(actor, pos, false, 5000)
    ); // built but not on screen: vanilla keeps drawing, however long it takes
    world.registry.shown(subChunkOf(pos), mesh);
    CHECK(world.visit(actor, pos, false, 5001)); // on screen: swapped at once
    CHECK(world.made == 2);

    CHECK(world.visit(actor, pos, true, 6000)); // lid opens: the mesh still shows it closed, so do not draw both
    rebuilds = world.registry.takeRebuilds(0);
    CHECK(rebuilds.size() == 1 && rebuilds[0].urgent);
    mesh = world.build(subChunkOf(pos), {pos}, 6010);
    CHECK(world.visit(actor, pos, true, 6020));
    world.registry.shown(subChunkOf(pos), mesh);
    CHECK(!world.visit(actor, pos, true, 6030));  // gone from the mesh: vanilla draws the moving lid
    CHECK(!world.visit(actor, pos, false, 7000)); // closed again
    CHECK(world.registry.takeRebuilds(8).size() == 1);
    CHECK(!world.visit(actor, pos, false, 7100));
    world.rebuildAndShow(pos, 7200);
    CHECK(world.visit(actor, pos, false, 7201));

    // A mesh that never arrives must not freeze the lid.
    CHECK(world.visit(actor, pos, true, 8000));
    CHECK(!world.visit(actor, pos, true, 8000 + world.registry.settings.holdMs));
    CHECK(!world.visit(actor, pos, true, 9999));
}

// The recording that showed two latches: a second chest is placed next to a baked one.
void testSingleBecomesDouble() {
    World     world;
    int       left{}, right{};
    Pos const l{3, 0, 3}, r{4, 0, 3}, chunk{0, 0, 0};
    world.visit(left, l, false, 0);
    world.rebuildAndShow(l, 1);
    CHECK(world.visit(left, l, false, 2));

    // Pairing is noticed before the game rebuilds the terrain.
    world.visitPair(left, l, right, r, 100);
    CHECK(world.visitPair(left, l, right, r, 101)); // the old single chest is still on screen: draw no double over it
    auto const* mesh = world.build(chunk, {l, r}, 110);
    CHECK(world.visitPair(left, l, right, r, 120));
    world.registry.shown(chunk, mesh);
    CHECK(world.visitPair(left, l, right, r, 130)); // one rebuild was enough
    CHECK(world.registry.find(l, &world.block)->onScreen != 0 && world.registry.find(r, &world.block)->onScreen != 0);

    // Breaking the right half leaves a single chest again.
    CHECK(world.visit(left, l, false, 200)); // still covered by the old double
    world.registry.shown(chunk, world.build(chunk, {l}, 210));
    CHECK(world.visit(left, l, false, 220));
    CHECK(world.made == 3);
}

void testScreenReports() {
    World     world;
    int       actor{};
    Pos const pos{0, 0, 0};
    world.visit(actor, pos, false, 0);
    auto const* first = world.build(pos, {pos}, 1);
    world.visit(actor, pos, true, 2);
    auto const* second = world.build(pos, {pos}, 3); // without the chest
    world.registry.shown(pos, second);
    world.registry.shown(pos, first); // another camera catching up must not bring the old mesh back
    CHECK(!world.visit(actor, pos, true, 4));
    int const unrelated{};
    world.registry.shown({9, 9, 9}, &unrelated); // terrain without containers
    CHECK(!world.visit(actor, pos, true, 5));

    // Without any reports from the game the time since the build decides.
    World silent;
    silent.visit(actor, pos, false, 0);
    (void)silent.build(pos, {pos}, 10);
    CHECK(!silent.visit(actor, pos, false, 500));
    CHECK(silent.visit(actor, pos, false, 10 + silent.registry.settings.fallbackMs));
}

void testQueueFilter() {
    World              world;
    std::array<int, 3> actors{};
    auto const         posOf = [](int i) { return Pos{i, 0, 0}; };
    for (int i = 0; i < 3; ++i) world.visit(actors[i], posOf(i), false, 0);
    auto const filter = [&](int animating) {
        std::vector<int> queue{0, 1, 2, 7};
        auto const       removed = world.registry.removeBaked(queue, 1, [&](int i) -> std::optional<ActorState> {
            if (i == 7) return std::nullopt; // a sign
            return ActorState{&actors[i], posOf(i), nullptr, nullptr, i == animating};
        });
        CHECK(removed + queue.size() == 4);
        return queue;
    };
    CHECK((filter(-1) == std::vector<int>{0, 1, 2, 7})); // nothing is on screen yet
    world.registry.shown({0, 0, 0}, world.build({0, 0, 0}, {posOf(0), posOf(1), posOf(2)}, 1));
    CHECK((filter(-1) == std::vector<int>{7}));
    CHECK((filter(-1) == std::vector<int>{7}));
    CHECK((filter(1) == std::vector<int>{1, 7})); // an opening chest has to reach the dispatcher
    world.visit(actors[1], posOf(1), true, 2);
    CHECK((filter(-1) == std::vector<int>{1, 7})); // closed again, but no longer part of the wanted mesh
    world.visit(actors[1], posOf(1), false, 3);
    CHECK((filter(-1) == std::vector<int>{7}));
    world.registry.shown({0, 0, 0}, world.build({0, 0, 0}, {posOf(0)}, 4)); // two are gone from the mesh on screen
    CHECK((filter(-1) == std::vector<int>{1, 2, 7}));
    // Only seen by the filter, which has to be enough not to be forgotten.
    auto const       later = world.registry.settings.forgetMs + 5000;
    std::vector<int> queue{0};
    (void)world.registry.removeBaked(queue, later, [&](int i) -> std::optional<ActorState> {
        return ActorState{&actors[i], posOf(i), nullptr, nullptr, false};
    });
    CHECK(queue.empty());
    world.registry.sweep(later + 1000);
    CHECK(world.registry.counts().tracked == 1);
}

// Containers that the game announces are in its own first mesh, so they are never drawn one by one.
void testAnnounced() {
    World      world;
    int        actor{};
    Pos const  pos{5, 5, 5};
    auto const announce = [&](std::int64_t now) {
        world.registry.announce({&actor, pos, &world.block, nullptr, false}, now, [&] {
            ++world.made;
            return std::vector<PartPtr>{world.part(pos)};
        });
    };
    announce(10000);
    announce(10001);
    CHECK(world.made == 1);
    CHECK(world.registry.takeRebuilds(8).empty()); // the game rebuilds by itself
    auto const* mesh = world.build(subChunkOf(pos), {pos}, 10050);
    CHECK(world.registry.shown(subChunkOf(pos), mesh));
    CHECK(world.visit(actor, pos, false, 10100));
    CHECK(world.registry.takeRebuilds(8).empty());

    World late; // the mesh was already under way and does not contain it
    int   other{};
    late.registry.announce({&other, pos, &late.block, nullptr, false}, 10000, [&] {
        return std::vector<PartPtr>{late.part(pos)};
    });
    CHECK(!late.visit(other, pos, false, 10100));
    CHECK(late.registry.takeRebuilds(8).empty());
    CHECK(!late.visit(other, pos, false, 10000 + late.registry.settings.graceMs));
    CHECK(late.registry.takeRebuilds(8).size() == 1);
}

void testCrowd() {
    World            world;
    std::vector<int> actors(2000);
    auto const       draw = [&](int count, std::int64_t now) {
        int drawn = 0;
        for (int i = 0; i < count; ++i) drawn += !world.visit(actors[i], {i, 0, 0}, false, now);
        world.registry.nextFrame();
        return drawn;
    };
    CHECK(draw(2000, 0) == 2000); // nobody knows yet that there are so many
    CHECK(draw(2000, 100) == 0);
    CHECK(draw(2000, 200) == 0); // steady, no flicker between the two
    CHECK(draw(2000, world.registry.settings.crowdMs) == 2000);
    World few;
    for (std::int64_t t = 0; t < 1000; t += 100) {
        CHECK(!few.visit(actors[0], {0, 0, 0}, false, t));
        few.registry.nextFrame();
    }
}

void testPartition() {
    World              world;
    std::array<int, 5> actors{};
    auto const         posOf = [](int i) { return Pos{i, 0, 0}; };
    for (int i = 0; i < 5; ++i) world.visit(actors[i], posOf(i), false, 0);
    world.registry.shown({0, 0, 0}, world.build({0, 0, 0}, {posOf(0), posOf(2), posOf(3)}, 1));
    std::vector<int> list{0, 1, 2, 3, 4, 9};
    auto const       active = world.registry.partitionResting(list, [&](int i) -> std::optional<ActorState> {
        if (i == 9) return std::nullopt;
        return ActorState{&actors[i], posOf(i), nullptr, nullptr, i == 2};
    });
    std::sort(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(active));
    CHECK(active == 4 && (std::vector<int>(list.begin(), list.begin() + 4) == std::vector<int>{1, 2, 4, 9}));
    auto const describe = [&](int i) -> std::optional<ActorState> {
        if (i == 9) return std::nullopt;
        return ActorState{&actors[i], posOf(i), nullptr, nullptr, false};
    };
    auto const never = [](int) { return false; };
    CHECK(world.registry.allResting(std::vector<int>{0, 2, 3}, describe, never));
    CHECK(!world.registry.allResting(std::vector<int>{0, 1}, describe, never)); // not baked
    CHECK(!world.registry.allResting(std::vector<int>{0, 9}, describe, never)); // something else, say a furnace
    CHECK(world.registry.allResting(std::vector<int>{0, 1}, describe, [](int i) { return i == 1; })); // an idle piston
    // At rest on screen counts as in use, however long nobody asks for it.
    world.registry.sweep(world.registry.settings.forgetMs + 1);
    CHECK(world.registry.counts().tracked == 3);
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
    CHECK(world.registry.takeRebuilds(0).size() == 40); // urgent ones ignore the limit
    CHECK(!world.registry.find({0, 0, 0}, &world.block));
    world.visit(actor, {0, 0, 0}, false, 200000);
    world.registry.sweep(200001);
    CHECK(world.registry.counts().tracked == 1);
    world.registry.sweep(200000 + world.registry.settings.forgetMs);
    CHECK(world.registry.counts().tracked == 0);
    world.registry.clear();
    CHECK(!world.registry.mayContain(&world.block));
}

// Something that could not be baked at first sight gets another chance.
void testReconsiders() {
    BakeRegistry registry;
    int          actor{}, block{}, made{};
    auto const   none = [&] {
        ++made;
        return std::vector<PartPtr>{};
    };
    ActorState const state{&actor, {}, &block, nullptr, false};
    for (std::int64_t t = 0; t < registry.settings.reconsiderMs; t += 100) CHECK(!registry.visit(state, t, none));
    CHECK(made == 1);
    registry.visit(state, registry.settings.reconsiderMs, none);
    CHECK(made == 2);
}

// Some blocks can only be baked once the game has drawn one of them.
void testRetry() {
    BakeRegistry registry;
    int          actor{}, block{}, made{};
    bool         measured = false;
    auto const   visit    = [&](std::int64_t now) {
        return registry.visit({&actor, {}, &block, nullptr, false, 0, measured}, now, [&] {
            ++made;
            std::vector<PartPtr> parts;
            if (!measured) return parts;
            parts.push_back(std::make_shared<Part>());
            parts.back()->block = &block;
            return parts;
        });
    };
    CHECK(!visit(0) && !visit(1) && made == 1);
    measured = true;
    CHECK(!visit(2) && made == 2 && registry.takeRebuilds(8).size() == 1);
    visit(3);
    CHECK(made == 2);
}

// The color of a bed arrives after the bed itself.
void testVariant() {
    World      world;
    int        actor{};
    auto const visit = [&](std::uint64_t variant, std::int64_t now) {
        return world.registry.visit({&actor, {}, &world.block, nullptr, false, variant}, now, [&] {
            ++world.made;
            return std::vector<PartPtr>{world.part({})};
        });
    };
    visit(14, 0);
    world.rebuildAndShow({}, 1);
    CHECK(visit(14, 2) && world.made == 1 && world.registry.isShown([](Part const&) { return true; }));
    CHECK(!world.registry.rests({&actor, {}, nullptr, nullptr, false, 3}));
    CHECK(visit(3, 3) && world.made == 2); // covered by the old color until the new mesh is there
    CHECK(world.registry.takeRebuilds(0).size() == 1);
    world.registry.settings.gentle = true;
    world.registry.releaseAll();
    CHECK(world.registry.takeRebuilds(0).empty() && world.registry.takeRebuilds(1).size() == 1);
}

// Meshers racing with the main thread: whatever is left out of drawing at rest must be on screen.
void testRunningPiston() {
    World      world;
    int        actor{};
    auto const visit = [&](bool moving, std::uint64_t variant, std::int64_t now) {
        return world.registry.visit({&actor, {}, &world.block, nullptr, moving, variant, false, 50}, now, [&] {
            ++world.made;
            return std::vector<PartPtr>{world.part({})};
        });
    };
    visit(false, 0, 0);
    world.rebuildAndShow({}, 1);
    (void)world.registry.takeRebuilds(99);
    CHECK(visit(false, 0, 2));
    // It leaves the terrain with its first step, and the game does not wait long to draw it.
    CHECK(visit(true, 0, 10) && world.registry.takeRebuilds(0).size() == 1);
    CHECK(visit(true, 1, 59) && !visit(true, 1, 60));
    world.rebuildAndShow({}, 70);
    // Running on costs no more rebuilds.
    for (int step = 0; step < 20; ++step) CHECK(!visit(true, static_cast<std::uint64_t>(step % 2), 100 + step * 100));
    CHECK(world.made == 1 && world.registry.takeRebuilds(99).empty());
    // It comes to rest with another look than before.
    CHECK(!visit(false, 1, 9000) && world.made == 2);
    CHECK(!world.registry.takeRebuilds(99).empty());
    world.rebuildAndShow({}, 9001);
    CHECK(visit(false, 1, 9002) && world.registry.rests({&actor, {}, nullptr, nullptr, false, 1}));
    // While the mod is being switched off, everything waits for its chunk.
    world.registry.settings.gentle = true;
    CHECK(visit(true, 1, 9010) && visit(true, 1, 9500));
}

// One kind of block is switched off in the game while another one stays.
void testSwitchingOneKindOff() {
    World     world;
    int       chest{}, banner{};
    Pos const chestPos{0, 0, 0}, bannerPos{40, 0, 0}, bannerChunk{2, 0, 0};
    for (auto [actor, pos] : {
             std::pair{&chest,  chestPos },
             {&banner, bannerPos}
    }) {
        world.visit(*actor, pos, false, 0);
        world.rebuildAndShow(pos, 1);
        CHECK(world.visit(*actor, pos, false, 2));
    }
    (void)world.registry.takeRebuilds(99);
    auto const isBanner            = [&](Part const& part) { return part.pos == bannerPos; };
    world.registry.settings.gentle = true;
    world.registry.settings.holdMs = 120000;
    world.registry.releaseGradually(isBanner);
    auto const rebuilds = world.registry.takeRebuilds(99);
    CHECK(rebuilds.size() == 1 && !rebuilds.front().urgent && rebuilds.front().subChunk == bannerChunk);
    // It keeps its look until its chunk is done, and the chest does not notice.
    CHECK(world.visit(banner, bannerPos, true, 9000) && world.registry.isShown(isBanner));
    CHECK(world.visit(chest, chestPos, false, 9000));
    world.rebuildAndShow(bannerPos, 9001);
    CHECK(!world.visit(banner, bannerPos, true, 9002) && !world.registry.isShown(isBanner));
    // Switched on again it starts anew, without waiting and without an urgent rebuild.
    int const made = world.made;
    world.registry.forgetReleased();
    CHECK(world.registry.counts().tracked == 1);
    world.visit(banner, bannerPos, false, 9003);
    CHECK(world.made == made + 1 && world.registry.takeRebuilds(0).empty());
    CHECK(world.registry.takeRebuilds(9).size() == 1);
    CHECK(world.visit(chest, chestPos, false, 9003));
}

void testThreads() {
    World                                    world;
    std::atomic<bool>                        stop{false};
    std::vector<int>                         actors(64);
    auto const                               posOf = [](int i) { return Pos{(i % 4) * 16, i / 4, 0}; };
    std::vector<std::thread>                 meshers;
    std::mutex                               readyMutex;
    std::vector<std::pair<Pos, void const*>> ready;
    std::vector<int>                         memory(4096);
    for (int t = 0; t < 4; ++t)
        meshers.emplace_back([&, t] {
            for (int n = 0; !stop; ++n) {
                std::vector<PartPtr> emitted;
                Pos const            chunk{t, 0, 0};
                for (int i = t; i < 64; i += 4) {
                    auto const part = world.registry.find(posOf(i), &world.block);
                    if (!part) continue;
                    if (part->wanted) {
                        part->bakedAt = 1;
                        emitted.push_back(part);
                    } else part->bakedAt = 0;
                }
                void const* const geometry = &memory[t * 1024 + n % 1024];
                world.registry.built(chunk, geometry, std::move(emitted));
                std::lock_guard const guard(readyMutex);
                if (ready.size() < 64) ready.emplace_back(chunk, geometry);
            }
        });
    int hidden = 0;
    for (std::int64_t frame = 0; frame < 3000; ++frame) {
        {
            std::lock_guard const guard(readyMutex);
            for (auto const& [chunk, geometry] : ready) world.registry.shown(chunk, geometry);
            ready.clear();
        }
        for (int i = 0; i < 64; ++i)
            hidden += world.visit(actors[i], posOf(i), (frame / 100 + i) % 7 == 0, 1000 + frame);
        (void)world.registry.takeRebuilds(16);
        if (frame % 1000 == 999) world.registry.releaseAll();
    }
    stop = true;
    for (auto& thread : meshers) thread.join();
    CHECK(hidden > 0);
}

// 30,000 containers in view: `--bench` prints what the filter costs per frame.
void bench() {
    World                                          world;
    constexpr int                                  Count = 30000;
    std::vector<int>                               actors(Count), queue(Count);
    auto const                                     posOf = [](int i) { return Pos{i % 31, i / 961, i / 31 % 31}; };
    std::map<std::array<int, 3>, std::vector<Pos>> chunks;
    for (int i = 0; i < Count; ++i) {
        world.visit(actors[i], posOf(i), false, 0);
        auto const c = subChunkOf(posOf(i));
        chunks[{c.x, c.y, c.z}].push_back(posOf(i));
    }
    for (auto const& [c, blocks] : chunks) {
        Pos const chunk{c[0], c[1], c[2]};
        world.registry.shown(chunk, world.build(chunk, blocks, 1));
    }
    auto const  start   = std::chrono::steady_clock::now();
    std::size_t removed = 0;
    for (int frame = 0; frame < 200; ++frame) {
        for (int i = 0; i < Count; ++i) queue[i] = i;
        auto q   = queue;
        removed += world.registry.removeBaked(q, 1, [&](int i) -> std::optional<ActorState> {
            return ActorState{&actors[i], posOf(i), nullptr, nullptr, false};
        });
    }
    auto const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 200;
    std::printf("filtering %zu containers: %.2f ms per frame\n", removed / 200, ms);
}

// `--dump` prints every visible quad for the offline preview: shape, corners, texture coordinates.
void dump() {
    auto const print = [](char const* name, Shape const& shape, Pos offset) {
        for (int c = 0; c < cuboidCount(shape); ++c)
            for (auto const& face : facesOf(cuboidBounds(shape, c).value_or(Box{}))) {
                if (!cuboidBounds(shape, c)) continue;
                auto const quad = mapQuad(shape, c, face, 1e-3f);
                if (!quad || !quad->visible) continue;
                std::printf("%s", name);
                if (shape.kind == ModelKind::DecoratedPot) std::printf("#%d", quad->texture);
                for (int i = 0; i < 4; ++i) {
                    auto const& p = quad->corners[i];
                    std::printf(
                        " %g %g %g %g %g",
                        p.x + offset.x,
                        p.y + offset.y,
                        p.z + offset.z,
                        quad->uv[i].u,
                        quad->uv[i].v
                    );
                }
                std::printf(" %g %g %g\n", quad->tint.r, quad->tint.g, quad->tint.b);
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
    for (int f = 0; f < 4; ++f) {
        auto const direction = static_cast<Horizontal>(f);
        auto const r         = bedRotation(direction);
        auto const ahead     = secondHalfOffset(static_cast<Horizontal>((f + 1) % 4));
        print(("bed" + std::to_string(f)).c_str(), {ModelKind::Bed, 0, r}, ahead);
        print(("bed" + std::to_string(f)).c_str(), {ModelKind::Bed, 1, r}, {});
        print(("wall" + std::to_string(f)).c_str(), wallHead(ModelKind::MobHead, direction), {});
        print(("head" + std::to_string(f)).c_str(), floorHead(ModelKind::MobHead, static_cast<float>(f) * 22.5f), {});
        print(
            ("dragon" + std::to_string(f)).c_str(),
            floorHead(ModelKind::DragonHead, static_cast<float>(f) * 22.5f),
            {}
        );
        print(
            ("piglin" + std::to_string(f)).c_str(),
            floorHead(ModelKind::PiglinHead, static_cast<float>(f) * 22.5f),
            {}
        );
        print(("steve" + std::to_string(f)).c_str(), wallHead(ModelKind::PlayerHead, direction), {});
    }
    for (int f = 0; f < 4; ++f) {
        auto const facing = static_cast<Horizontal>(f);
        auto const name   = std::to_string(f);
        print(("sign" + name).c_str(), sign(ModelKind::StandingSign, static_cast<float>(f) * 22.5f), {});
        print(("sign" + std::to_string(f + 4)).c_str(), sign(ModelKind::WallSign, degreesOf(facing)), {});
        print(("hang" + name).c_str(), sign(ModelKind::WallHangingSign, degreesOf(facing)), {});
        print(("hang" + std::to_string(f + 4)).c_str(), sign(ModelKind::CeilingHangingSign, degreesOf(facing)), {});
        print(("hangv" + name).c_str(), sign(ModelKind::AttachedHangingSign, static_cast<float>(f) * 22.5f), {});
        print(("pot" + name).c_str(), decoratedPot(facing), {});
        print(
            ("golem" + name).c_str(),
            golem(static_cast<ModelKind>(static_cast<int>(ModelKind::StandingGolem) + f), Horizontal::South),
            {}
        );
    }
    // Banners from a file written by the preview script: name, kind, degrees, base, layers with color and cover.
    if (auto* const file = std::fopen("banners.bin", "rb")) {
        int count = 0;
        (void)std::fread(&count, 4, 1, file);
        for (int b = 0; b < count; ++b) {
            int                      head[2]{};
            float                    degrees{};
            auto                     flag = std::make_shared<Flag>();
            std::vector<FlagPattern> patterns;
            std::vector<FlagLayer>   layers;
            (void)std::fread(head, 4, 2, file), (void)std::fread(&degrees, 4, 1, file);
            Tint base;
            (void)std::fread(&base, 4, 3, file);
            patterns.resize(static_cast<std::size_t>(head[1]));
            for (auto& pattern : patterns) {
                FlagLayer layer{&pattern, {}};
                (void)std::fread(&layer.color, 4, 3, file), (void)std::fread(&pattern.brightness, 4, 1, file);
                (void)std::fread(pattern.cover.data(), 1, pattern.cover.size(), file);
                layers.push_back(layer);
            }
            flag->pieces = cutFlag(base, layers);
            std::fprintf(stderr, "banner %d: %zu pieces\n", b, flag->pieces.size());
            print(
                ("flag" + std::to_string(b)).c_str(),
                banner(head[0] ? ModelKind::WallBanner : ModelKind::StandingBanner, degrees, flag),
                {}
            );
        }
        std::fclose(file);
    }
    print("bell0", {ModelKind::Bell, 0, bellRotation()}, {});
    for (int f = 0; f < 6; ++f)
        print(
            ("shulker" + std::to_string(f)).c_str(),
            {ModelKind::ShulkerBox, 0, shulkerRotation(static_cast<Face>(f))},
            {}
        );
    for (int f = 0; f < 6; ++f) {
        auto const name = std::to_string(f);
        print(("pistonhead" + name).c_str(), piston(ModelKind::PistonHead, static_cast<Face>(f)), {});
        print(("pistonarm" + name).c_str(), piston(ModelKind::PistonArm, static_cast<Face>(f)), {});
    }
    auto const moving = [](Shape shape, float motion) {
        shape.moving = true;
        shape.motion = motion;
        return shape;
    };
    auto const south = chestRotation(Horizontal::South);
    print("movechest", moving({ModelKind::SingleChest, 0, south}, 0.5f), {});
    print("movedouble", moving({ModelKind::DoubleChest, 0, south}, 1), {});
    print("movedouble", moving({ModelKind::DoubleChest, 1, south}, 1), secondHalfOffset(Horizontal::South));
    print("moveshulker", moving({ModelKind::ShulkerBox, 0, shulkerRotation(Face::Up)}, 0.6f), {});
    for (int i = 1; i < 10; ++i)
        print(
            ("lid" + std::to_string(i)).c_str(),
            moving({ModelKind::ShulkerBox, 0, shulkerRotation(Face::Up)}, static_cast<float>(10 - i) / 10),
            {}
        );
    print("movebell", ringing({ModelKind::Bell, 0, bellRotation()}, Horizontal::East, 4), {});
    print("movedragon", moving(floorHead(ModelKind::DragonHead, 22.5f), 3), {});
    print("movepiglin", moving(floorHead(ModelKind::PiglinHead, 180), 2), {});
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--dump") == 0) {
        dump();
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) {
        bench();
        return 0;
    }
    testBounds();
    testRotationsAreProper();
    testPairing();
    testQuads();
    testBedsBellsAndHeads();
    testSignsAndPots();
    testBanners();
    testGolems();
    testPistons();
    testMotion();
    testShulkerHasNoOverlap();
    testVariant();
    testRunningPiston();
    testSwitchingOneKindOff();
    testRetry();
    testLifecycle();
    testSingleBecomesDouble();
    testScreenReports();
    testQueueFilter();
    testReconsiders();
    testAnnounced();
    testCrowd();
    testPartition();
    testGivesUpAndLimits();
    testThreads();
    std::printf("%d checks, %d failed\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
