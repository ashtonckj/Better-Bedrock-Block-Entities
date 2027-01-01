#include "core/Model.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace bbbe::core {

namespace {

// Faces in model space; "Top" is y min because y points down.
enum ModelFace : std::uint8_t { XMax, XMin, Top, Bottom, Front, Back };

constexpr std::uint8_t bit(ModelFace face) { return static_cast<std::uint8_t>(1u << face); }

constexpr std::uint8_t allBut(std::initializer_list<ModelFace> faces) {
    std::uint8_t hidden = 0b111111;
    for (auto const face : faces) hidden = static_cast<std::uint8_t>(hidden & ~bit(face));
    return hidden;
}

struct Cuboid {
    Vec3f        min, max;       // the part that is drawn
    Vec3f        texMin, texDim; // the full box the texture was laid out for
    float        texU, texV;     // texture offset in pixels
    std::uint8_t hidden;         // faces inside the closed model
    bool         mirror{};
    float        tilt{}; // radians around an axis through the pivot, in model space
    int          tiltAxis{};
    Vec3f        pivot{};
    float        inflate{};     // the drawn box is this much larger on every side than the one the texture is for
    bool         flat{};        // no depth: both sides show the front texture
    bool         ownTextures{}; // the faces of the body of a pot, see potTexel()
    std::uint8_t texture{};
    Tint         tint{};
    bool         posed{}; // moved by `pose`, in model space, instead of the tilt
    float        pose[3][4]{};
};

struct Model {
    std::array<Cuboid, MaxCuboids> cuboids;
    int                            count;
    Vec2f                          texture;       // size in pixels
    int                            splitAxis{-1}; // the axis along which the model spans two blocks
    float                          scale{1};
    Vec3f                          centre{8, 8, 8}; // the model point in the middle of the block
};

// The lid covers the top pixel row of the base, so the base starts below it to avoid z-fighting.
constexpr Model chestModel(float width, float textureWidth, int splitAxis) {
    float const mid = width / 2;
    return {
        {{
            {{1, 7, 1}, {width - 1, 16, 15}, {1, 6, 1}, {width - 2, 10, 14}, 0, 19, bit(Top)},
            {{1, 2, 1}, {width - 1, 7, 15}, {1, 2, 1}, {width - 2, 5, 14}, 0, 0, bit(Bottom)},
            {{mid - 1, 5, 0}, {mid + 1, 9, 1}, {mid - 1, 5, 0}, {2, 4, 1}, 0, 0, bit(Back)},
        }},
        3,
        {textureWidth, 64},
        splitAxis,
    };
}

constexpr Model SingleChest = chestModel(16, 64, -1);
constexpr Model DoubleChest = chestModel(32, 128, 0);

// Between y 8 and 12 the walls of lid and base share a plane: the lid has only its corners there and the base only a
// tooth in the middle of each side. The mesher draws this layer without transparency, so just those parts are emitted.
constexpr Model shulkerModel() {
    constexpr Vec3f LidMin{0, 0, 0}, LidDim{16, 12, 16}, BaseMin{0, 8, 0}, BaseDim{16, 8, 16};
    constexpr auto  FrontBack = allBut({Front, Back});
    constexpr auto  Sides     = allBut({XMin, XMax});
    return {
        {{
            {{0, 0, 0}, {16, 8, 16}, LidMin, LidDim, 0, 0, bit(Bottom)},
            {{0, 8, 0}, {4, 12, 16}, LidMin, LidDim, 0, 0, FrontBack},
            {{12, 8, 0}, {16, 12, 16}, LidMin, LidDim, 0, 0, FrontBack},
            {{0, 8, 0}, {16, 12, 4}, LidMin, LidDim, 0, 0, Sides},
            {{0, 8, 12}, {16, 12, 16}, LidMin, LidDim, 0, 0, Sides},
            {{0, 12, 0}, {16, 16, 16}, BaseMin, BaseDim, 0, 28, bit(Top)},
            {{4, 8, 0}, {12, 12, 16}, BaseMin, BaseDim, 0, 28, FrontBack},
            {{0, 8, 4}, {16, 12, 12}, BaseMin, BaseDim, 0, 28, Sides},
        }},
        8,
        {64, 64},
    };
}

constexpr Model ShulkerBox = shulkerModel();

// The game's model also has rails between the legs, which are empty in the texture of every color.
// Modelled standing up: the pillow is at y = 0, the mattress faces the front. bedRotation() lays it down.
constexpr Model bedModel() {
    constexpr Vec3f Leg{3, 3, 3};
    constexpr auto  Hidden = bit(Front);
    return {
        {{
            {{0, 0, 7}, {16, 32, 13}, {0, 0, 7}, {16, 32, 6}, 0, 0, 0},
            {{0, 0, 13}, {3, 3, 16}, {0, 0, 13}, Leg, 0, 44, Hidden},
            {{13, 0, 13}, {16, 3, 16}, {13, 0, 13}, Leg, 12, 44, Hidden},
            {{0, 29, 13}, {3, 32, 16}, {0, 29, 13}, Leg, 0, 38, Hidden},
            {{13, 29, 13}, {16, 32, 16}, {13, 29, 13}, Leg, 12, 38, Hidden},
        }},
        5,
        {64, 64},
        1,
    };
}

constexpr Model Bed = bedModel();

// The only model with y pointing up, which bellRotation() makes up for. The posts are part of the terrain already.
constexpr Model Bell{
    {{
        {{5, 3, 5}, {11, 10, 11}, {5, 3, 5}, {6, 7, 6}, 0, 0, bit(Top)},
        {{4, 1, 4}, {12, 3, 12}, {4, 1, 4}, {8, 2, 8}, 0, 13, 0},
    }},
    2,
    {32, 32},
};

constexpr Cuboid whole(Vec3f min, Vec3f size, float u, float v, bool mirror = false) {
    return {
        min,
        {min.x + size.x, min.y + size.y, min.z + size.z},
        min,
        size,
        u,
        v,
        0,
        mirror
    };
}

constexpr Cuboid tilted(Cuboid cuboid, float radians, int axis, Vec3f pivot) {
    cuboid.tilt     = radians;
    cuboid.tiltAxis = axis;
    cuboid.pivot    = pivot;
    return cuboid;
}

// The heads are geometry.mob_head, player_head, dragon_head and piglin of the vanilla resource pack, seen from the
// neck: y = 0 is the joint, which is 24 in those files, and y points down.
constexpr Vec3f HeadCentre{0, -8, 0}; // heads stand on the ground

constexpr Model mobHead(float textureHeight) {
    return {
        {{whole({-4, -8, -4}, {8, 8, 8}, 0, 0)}},
        1,
        {64, textureHeight},
        -1,
        1,
        HeadCentre
    };
}

constexpr Model MobHead    = mobHead(32);
constexpr Model PlayerHead = mobHead(64);

// At three quarters of its size and raised so that the jaw rests on the ground. The jaw is slightly open.
constexpr Model DragonHead{
    {{
        whole({-8, -8, -10}, {16, 16, 16}, 112, 30),
        whole({-5, -12, -4}, {2, 4, 6}, 0, 0, true),
        whole({3, -12, -4}, {2, 4, 6}, 0, 0),
        whole({-6, -1, -24}, {12, 5, 16}, 176, 44),
        whole({-5, -3, -22}, {2, 2, 4}, 112, 0, true),
        whole({3, -3, -22}, {2, 2, 4}, 112, 0),
        tilted(whole({-6, 4, -24}, {12, 4, 16}, 176, 65), 0.2f, 0, {0, 4, -8}),
    }},
    7,
    {256, 256},
    -1,
    0.75f,
    {0, -2.68f, 0},
};

constexpr Model PiglinHead{
    {{
        whole({-5, -8, -4}, {10, 8, 8}, 0, 0),
        whole({-2, -4, -5}, {4, 4, 1}, 31, 1),
        whole({2, -2, -5}, {1, 2, 1}, 2, 4),
        whole({-3, -2, -5}, {1, 2, 1}, 2, 0),
        tilted(whole({4, -6, -2}, {1, 5, 4}, 51, 6), -0.7f, 2, {5, -6, 0}),
        tilted(whole({-5, -6, -2}, {1, 5, 4}, 39, 6), 0.7f, 2, {-5, -6, 0}),
    }},
    6,
    {64, 64},
    -1,
    1,
    HeadCentre,
};

// ---- signs ----

constexpr Vec3f SignCentre{0, 0, 0};
constexpr float SignScale = 0.645f; // measured in a recording, the top of a standing sign is at 1

constexpr Cuboid without(Cuboid cuboid, std::uint8_t hidden) {
    cuboid.hidden = hidden;
    return cuboid;
}

constexpr Cuboid SignBoard = whole({-12, -14, -1}, {24, 12, 2}, 0, 0);

constexpr Model StandingSign{
    {{SignBoard, without(whole({-1, -2, -1}, {2, 14, 2}, 0, 14), bit(Top))}},
    2,
    {64, 32},
    -1,
    SignScale,
    SignCentre,
};

constexpr Model WallSign{
    {{SignBoard}},
    1,
    {64, 32},
    -1,
    SignScale,
    SignCentre
};

// The chains of a hanging sign are flat textures with gaps, and the mesher draws them without transparency. So the
// links are built from their solid pixels, which are the same in the textures of all kinds of wood.
struct ModelBuilder {
    Model model;

    constexpr void add(Cuboid const& cuboid) { model.cuboids[static_cast<std::size_t>(model.count++)] = cuboid; }

    template <std::size_t Width>
    constexpr void addLinks(std::array<char const*, 6> const& pixels, float u, Vec3f corner, float turn, Vec3f pivot) {
        bool used[6][Width]{};
        for (std::size_t y = 0; y < 6; ++y)
            for (std::size_t x = 0; x < Width; ++x) {
                if (pixels[y][x] != '#' || used[y][x]) continue;
                std::size_t right = x + 1, bottom = y + 1;
                while (right < Width && pixels[y][right] == '#' && !used[y][right]) ++right;
                auto const solid = [&](std::size_t row) {
                    for (auto i = x; i < right; ++i)
                        if (pixels[row][i] != '#' || used[row][i]) return false;
                    return true;
                };
                while (bottom < 6 && solid(bottom)) ++bottom;
                for (auto r = y; r < bottom; ++r)
                    for (auto i = x; i < right; ++i) used[r][i] = true;

                Cuboid piece{};
                piece.texMin = corner;
                piece.texDim = {static_cast<float>(Width), 6, 0};
                piece.min    = {corner.x + static_cast<float>(x), corner.y + static_cast<float>(y), corner.z};
                piece.max    = {corner.x + static_cast<float>(right), corner.y + static_cast<float>(bottom), corner.z};
                piece.texU   = u;
                piece.texV   = 6;
                piece.hidden = allBut({Front, Back});
                piece.flat   = true;
                piece.tilt   = turn;
                piece.tiltAxis = 1;
                piece.pivot    = pivot;
                add(piece);
            }
    }
};

constexpr std::array<char const*, 6> LinkA{"#.#", "###", "...", "...", "###", "#.#"};
constexpr std::array<char const*, 6> LinkB{"...", "###", "#.#", "#.#", "###", "..."};
constexpr std::array<char const*, 6> NarrowChain{
    "....####....",
    "...#.##.#...",
    "..###..###..",
    ".#.#....#.#.",
    "###......###",
    "#.#......#.#",
};

constexpr Model hangingSign(ModelKind kind) {
    // The matrix of the game is for boxes that are one pixel lower than those of Java Edition.
    ModelBuilder b{
        {{}, 0, {64, 32}, -1, 1, {0, 3, 0}}
    };
    b.add(whole({-7, 1, -1}, {14, 10, 2}, 0, 12));
    if (kind == ModelKind::WallHangingSign) b.add(whole({-8, -5, -2}, {16, 2, 4}, 0, 0));
    if (kind == ModelKind::AttachedHangingSign) {
        b.addLinks<12>(NarrowChain, 14, {-6, -5, 0}, 0, {});
    } else {
        constexpr float Turn = 0.78539816f;
        for (float const x : {-5.0f, 5.0f}) {
            b.addLinks<3>(LinkA, 0, {x - 1.5f, -5, 0}, Turn, {x, 0, 0});
            b.addLinks<3>(LinkB, 6, {x - 1.5f, -5, 0}, -Turn, {x, 0, 0});
        }
    }
    return b.model;
}

constexpr Model WallHangingSign     = hangingSign(ModelKind::WallHangingSign);
constexpr Model CeilingHangingSign  = hangingSign(ModelKind::CeilingHangingSign);
constexpr Model AttachedHangingSign = hangingSign(ModelKind::AttachedHangingSign);

// ---- decorated pot ----

constexpr Cuboid inflated(Cuboid c, float by) {
    c.inflate = by;
    c.min     = {c.min.x - by, c.min.y - by, c.min.z - by};
    c.max     = {c.max.x + by, c.max.y + by, c.max.z + by};
    return c;
}

constexpr Cuboid potBody() {
    auto body        = whole({1, 0, 1}, {14, 16, 14}, 0, 0);
    body.ownTextures = true;
    return body;
}

constexpr Model DecoratedPot{
    {{
        potBody(),
        inflated(whole({4, -4, 4}, {8, 3, 8}, 0, 0), -0.1f),
        without(inflated(whole({5, -1, 5}, {6, 1, 6}, 0, 5), 0.2f), bit(Top) | bit(Bottom)),
    }},
    3,
    {32, 32},
};

// ---- banners ----

// The cloth hangs from its upper edge and leans away from the pole a little. Its two sides are made of flag pieces.
constexpr Vec3f FlagMin{-10, -32, -2}, FlagSize{20, 40, 1}, FlagPivot{0, -32, 0};
constexpr float FlagTilt = -0.0125f * 3.14159265f;

constexpr Cuboid BannerBar   = whole({-10, -32, -1}, {20, 2, 2}, 0, 42);
constexpr float  BannerScale = 0.643f; // measured in a recording, like the offsets in banner()

constexpr Model StandingBanner{
    {{BannerBar, whole({-1, -30, -1}, {2, 42, 2}, 44, 0)}},
    2,
    {64, 64},
    -1,
    BannerScale,
    {0, 0, 0},
};

constexpr Model WallBanner{
    {{BannerBar}},
    1,
    {64, 64},
    -1,
    BannerScale,
    {0, 0, 0}
};

Cuboid flagCuboid(FlagPiece const& piece, std::uint8_t texture) {
    Cuboid cloth = tilted(whole(FlagMin, FlagSize, 0, 0), FlagTilt, 0, FlagPivot);
    // Seen from behind, left is right.
    float const x = piece.side == FlagSide::Back ? FlagSize.x - piece.x - piece.width : piece.x;
    Vec3f const min{FlagMin.x + x, FlagMin.y + piece.y, FlagMin.z};
    // Where corners of one piece meet the side of another, rounding can leave a gap of a pixel on the screen through
    // which the sky shines. Pieces that overlap a little have no gaps.
    constexpr float Overlap = 0.05f;
    Vec3f const     limit   = cloth.max;
    cloth.min               = {std::max(min.x - Overlap, FlagMin.x), std::max(min.y - Overlap, FlagMin.y), min.z};
    cloth.max =
        {std::min(min.x + piece.width + Overlap, limit.x), std::min(min.y + piece.height + Overlap, limit.y), limit.z};
    constexpr ModelFace Faces[]{Front, Back, XMin, XMax, Top, Bottom};
    cloth.hidden  = allBut({Faces[static_cast<std::size_t>(piece.side)]});
    cloth.tint    = piece.tint;
    cloth.texture = texture;
    return cloth;
}

// ---- copper golem statues ----

// These are the four geometry files of the vanilla resource pack, in their own terms: y points up from the feet.
struct GolemCube {
    Vec3f origin, size;
    float u, v;
    float inflate{};
    Vec3f pivot{}, degrees{};
    Vec3f bonePivot{}, boneDegrees{};
};

struct Pose {
    float m[3][4]{
        {1, 0, 0, 0},
        {0, 1, 0, 0},
        {0, 0, 1, 0}
    };
};

// First `b`, then `a`.
Pose combined(Pose const& a, Pose const& b) {
    Pose out;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) {
            out.m[r][c] = c == 3 ? a.m[r][3] : 0;
            for (int k = 0; k < 3; ++k) out.m[r][c] += a.m[r][k] * b.m[k][c];
        }
    return out;
}

Pose turnAround(Vec3f pivot, Vec3f degrees) {
    Pose result;
    for (int axis = 0; axis < 3; ++axis) { // x first
        float const radians = degrees[axis] * 3.14159265f / 180, s = std::sin(radians), k = std::cos(radians);
        int const   a = (axis + 1) % 3, b = (axis + 2) % 3;
        Pose        turn;
        turn.m[a][a] = k, turn.m[a][b] = -s, turn.m[b][a] = s, turn.m[b][b] = k;
        result = combined(turn, result);
    }
    for (int r = 0; r < 3; ++r)
        result.m[r][3] = pivot[r] - result.m[r][0] * pivot.x - result.m[r][1] * pivot.y - result.m[r][2] * pivot.z;
    return result;
}

Model golemModel(std::initializer_list<GolemCube> cubes) {
    Model model{
        {},
        0,
        {64, 64},
        -1,
        1,
        {0, 16, 0}
    };
    auto const flipped = [](Vec3f const& p) { return Vec3f{p.x, 24 - p.y, p.z}; };
    auto const isSet   = [](Vec3f const& v) { return v.x != 0 || v.y != 0 || v.z != 0; };
    for (auto const& cube : cubes) {
        Vec3f const min{cube.origin.x, 24 - cube.origin.y - cube.size.y, cube.origin.z};
        auto        c    = inflated(whole(min, cube.size, cube.u, cube.v), cube.inflate);
        auto const  pose = combined(
            turnAround(flipped(cube.bonePivot), cube.boneDegrees),
            turnAround(flipped(cube.pivot), cube.degrees)
        );
        c.posed = isSet(cube.degrees) || isSet(cube.boneDegrees);
        for (int r = 0; r < 3; ++r) std::copy_n(pose.m[r], 4, c.pose[r]);
        model.cuboids[static_cast<std::size_t>(model.count++)] = c;
    }
    return model;
}

Model const StandingGolem = golemModel({
    {{-4, 5, -3}, {8, 6, 6}, 0, 15},
    {{-4, 11, -5}, {8, 5, 10}, 0, 0},
    {{-1, 10, -6}, {2, 3, 2}, 56, 0},
    {{-1, 16, -1}, {2, 4, 2}, 37, 8, -0.01f},
    {{-2, 20, -2}, {4, 4, 4}, 37, 0, -0.01f},
    {{-7, 2, -2}, {3, 10, 4}, 36, 16},
    {{4, 2, -2}, {3, 10, 4}, 50, 16},
    {{-3.9f, 0, -1.99f}, {4, 5, 4}, 0, 27},
    {{-0.1f, 0, -2}, {4, 5, 4}, 16, 27},
});

Model const SittingGolem = golemModel({
    {{-3, 6, -2.2f}, {6, 1, 6}, 3, 19},
    {{-4, 0, -1.2f}, {8, 6, 6}, 0, 15},
    {{-4, 1, -4.2f}, {8, 6, 3}, 3, 18, 0, {0, 4, -2}, {0, 0, -180}},
    {{-1, 12, -1.175f}, {2, 4, 2}, 37, 8},
    {{-2, 16, -2.175f}, {4, 4, 4}, 37, 0},
    {{-4, 7, -5.2f}, {8, 5, 10}, 0, 0},
    {{-1, 6, -6.2f}, {2, 3, 2}, 56, 0},
    {{-7.075f, -0.516f, -1.3518f},
     {3, 10, 4},
     36, 16,
     0, {-4, 8.51073f, 0.6448f},
     {-60, 0, 0},
     {-4, 8.6f, 0.525f},
     {25, 0, 0}},
    {{4.075f, -0.35426f, -1.35548f},
     {3, 10, 4},
     50, 16,
     0, {4, 8.60145f, 0.54417f},
     {-60, 0, 0},
     {4, 8.6f, 0.625f},
     {25, 0, 0}},
    {{-4.05f, -1.975f, -1}, {4, 5, 4}, 0, 27, 0, {-2.05f, 4, -1}, {-90, 0, 0}},
    {{0.05f, -1.975f, -1}, {4, 5, 4}, 16, 27, 0, {2.05f, 4, -1}, {-90, 0, 0}},
});

Model const RunningGolem = golemModel({
    {{-4, 4.8f, -3}, {8, 6, 6}, 0, 15, 0, {0, 4.8f, 0.5f}, {6.92217f, 4.59656f, -3.86389f}},
    {{-4.3f, 10.6f, -7}, {8, 5, 10}, 0, 0},
    {{-1.3f, 9.6f, -8}, {2, 3, 2}, 56, 0},
    {{-1.3f, 15.6f, -3}, {2, 4, 2}, 37, 8, -0.01f},
    {{-2.3f, 19.6f, -4}, {4, 4, 4}, 37, 0, -0.01f},
    {{-7.4f, 2, -3}, {3, 10, 4}, 36, 16, 0, {-4.4f, 11, -1}, {57.5f, 0, 0}},
    {{3.6f, 2, -2}, {3, 10, 4}, 50, 16, 0, {3.6f, 11, 0}, {-50, 0, 0}},
    {{-3.9f, 0, -1.99f}, {4, 5, 4}, 0, 27, 0, {-2, 5, -0.9f}, {-50, 0, 0}},
    {{-0.1f, 0, -2}, {4, 5, 4}, 16, 27, 0, {2, 5, 0}, {45, 0, 0}},
});

Model const StarGolem = golemModel({
    {{-4, 5, -3}, {8, 6, 6}, 0, 15},
    {{-4, 11, -5}, {8, 5, 10}, 0, 0},
    {{-1, 10, -6}, {2, 3, 2}, 56, 0},
    {{-1, 16, -1}, {2, 4, 2}, 37, 8, -0.01f},
    {{-2, 20, -2}, {4, 4, 4}, 37, 0, -0.01f},
    {{-4.5f, 5, -2}, {3, 10, 4}, 36, 16, 0, {-3, 10, 0}, {0, 0, 110}},
    {{1.5f, 5, -2}, {3, 10, 4}, 50, 16, 0, {3, 10, 0}, {0, 0, -110}},
    {{-4.65f, 0.5f, -1.99f}, {4, 5, 4}, 0, 27, 0, {-2.65f, 3, 0.01f}, {0, 0, 15}},
    {{0.65f, 0.5f, -2}, {4, 5, 4}, 16, 27, 0, {2.65f, 3, 0}, {0, 0, -15}},
});

// ---- pistons ----

// The game's model of the arm, with the head at the top. The shaft consists of two parts that slide into each other, of
// which the thick one ends in the body, 4 pixels into the next block.
constexpr Model PistonHead{
    {{without(whole({0, 0, 0}, {16, 4, 16}, 0, 0), bit(Bottom))}},
    1,
    {128, 32}
};

constexpr Model PistonArm{
    {{
        whole({0, 0, 0}, {16, 4, 16}, 0, 0),
        without(whole({6, 4, 6}, {4, 8, 4}, 64, 0), bit(Top) | bit(Bottom)),
        without(whole({5, 12, 5}, {6, 8, 6}, 64, 18), bit(Bottom)),
    }},
    3,
    {128, 32},
};

Model const& modelOf(ModelKind kind) {
    switch (kind) {
    case ModelKind::PistonHead:
        return PistonHead;
    case ModelKind::PistonArm:
        return PistonArm;
    case ModelKind::StandingGolem:
        return StandingGolem;
    case ModelKind::SittingGolem:
        return SittingGolem;
    case ModelKind::RunningGolem:
        return RunningGolem;
    case ModelKind::StarGolem:
        return StarGolem;
    case ModelKind::StandingBanner:
        return StandingBanner;
    case ModelKind::WallBanner:
        return WallBanner;
    case ModelKind::StandingSign:
        return StandingSign;
    case ModelKind::WallSign:
        return WallSign;
    case ModelKind::WallHangingSign:
        return WallHangingSign;
    case ModelKind::CeilingHangingSign:
        return CeilingHangingSign;
    case ModelKind::AttachedHangingSign:
        return AttachedHangingSign;
    case ModelKind::DecoratedPot:
        return DecoratedPot;
    case ModelKind::Bed:
        return Bed;
    case ModelKind::Bell:
        return Bell;
    case ModelKind::MobHead:
        return MobHead;
    case ModelKind::PlayerHead:
        return PlayerHead;
    case ModelKind::DragonHead:
        return DragonHead;
    case ModelKind::PiglinHead:
        return PiglinHead;
    case ModelKind::DoubleChest:
        return DoubleChest;
    case ModelKind::ShulkerBox:
        return ShulkerBox;
    case ModelKind::SingleChest:
        break;
    }
    return SingleChest;
}

// The four sides of a pot have a texture of 16 pixels each, of which the outermost columns are not used. Top and bottom
// are next to each other in the texture of the pot.
std::uint8_t potTexture(ModelFace face) {
    switch (face) {
    case Back:
        return 1;
    case XMin:
        return 2;
    case XMax:
        return 3;
    case Front:
        return 4;
    default:
        return 0;
    }
}

Vec2f potTexel(ModelFace face, Vec3f const& p) {
    float const v = p.y / 16;
    switch (face) {
    case Front:
        return {p.x / 16, v};
    case Back:
        return {1 - p.x / 16, v};
    case XMax:
        return {p.z / 16, v};
    case XMin:
        return {1 - p.z / 16, v};
    case Top:
        return {(p.x - 1) / 32, (28 - p.z) / 32};
    case Bottom:
        return {(p.x + 13) / 32, (28 - p.z) / 32};
    }
    return {};
}

// ---- motion ----

constexpr float Pi = 3.14159265f;

// How far a lid is in its movement: the game lets it start fast and slow down towards the end.
float eased(float openness) {
    float const closed = 1 - openness;
    return 1 - closed * closed * closed;
}

// Changes a cuboid from how it looks at rest to how it looks while the model moves.
void animate(Cuboid& c, Shape const& shape, int index) {
    switch (shape.kind) {
    case ModelKind::SingleChest:
    case ModelKind::DoubleChest: {
        if (index == 0) { // the lid does not cover the topmost row any more
            c.min.y  = c.texMin.y;
            c.hidden = 0;
            break;
        }
        c = tilted(c, -eased(shape.motion) * Pi / 2, 0, {0, 7, 15});
        if (index == 1) c.hidden = 0;
        break;
    }
    case ModelKind::ShulkerBox: {
        // The edges where lid and base meet: below the corners of the lid and on the teeth of the base.
        if (index == 1 || index == 2) c.hidden = static_cast<std::uint8_t>(c.hidden & ~bit(Bottom));
        if (index >= 6) c.hidden = static_cast<std::uint8_t>(c.hidden & ~bit(Top));
        if (index >= 5) break;
        // Half a block up and once around.
        float const open = eased(shape.motion), angle = -open * 2 * Pi, sin = std::sin(angle), cos = std::cos(angle);
        float const pose[3][4]{
            {cos,  0, sin, 8 - 8 * (cos + sin)},
            {0,    1, 0,   -8 * open          },
            {-sin, 0, cos, 8 - 8 * (cos - sin)}
        };
        c.posed = true;
        for (int r = 0; r < 3; ++r) std::copy_n(pose[r], 4, c.pose[r]);
        break;
    }
    case ModelKind::DragonHead:
        if (index == 6) c.tilt = (std::sin(shape.motion * Pi * 0.2f) + 1) * 0.2f;
        break;
    case ModelKind::PiglinHead:
        if (index == 4) c.tilt = -(std::cos(shape.motion * Pi * 0.24f * 1.2f) + 2.5f) * 0.2f;
        if (index == 5) c.tilt = (std::cos(shape.motion * Pi * 0.24f) + 2.5f) * 0.2f;
        break;
    default:
        break;
    }
}

std::optional<Cuboid> cuboidOf(Shape const& shape, int index) {
    auto const& model = modelOf(shape.kind);
    if (index < 0) return std::nullopt;
    if (index < model.count) {
        auto cuboid = model.cuboids[static_cast<std::size_t>(index)];
        if (shape.moving) animate(cuboid, shape, index);
        return cuboid;
    }
    auto const piece = static_cast<std::size_t>(index - model.count);
    if (!shape.flag || piece >= shape.flag->pieces.size()) return std::nullopt;
    return flagCuboid(shape.flag->pieces[piece], shape.flag->texture);
}

struct Piece {
    Vec3f        min, max;
    std::uint8_t hidden;
};

// The part of a cuboid that lies in this shape's block, still in whole-model coordinates.
std::optional<Piece> pieceOf(Shape const& shape, Cuboid const& cuboid) {
    Piece     piece{cuboid.min, cuboid.max, cuboid.hidden};
    int const axis = modelOf(shape.kind).splitAxis;
    if (axis < 0) return piece;
    float const low  = shape.half == 0 ? 0.0f : 16.0f;
    float const high = low + 16.0f;
    if (piece.min[axis] < low) {
        piece.min[axis] = low;
        piece.hidden    = static_cast<std::uint8_t>(piece.hidden | bit(axis == 0 ? XMin : Top));
    }
    if (piece.max[axis] > high) {
        piece.max[axis] = high;
        piece.hidden    = static_cast<std::uint8_t>(piece.hidden | bit(axis == 0 ? XMax : Bottom));
    }
    if (piece.min[axis] >= piece.max[axis]) return std::nullopt;
    return piece;
}

// Where this shape's block starts in the whole model.
Vec3f blockOrigin(Shape const& shape) {
    Vec3f     origin;
    int const axis = modelOf(shape.kind).splitAxis;
    if (axis >= 0 && shape.half == 1) origin[axis] = 16;
    return origin;
}

Vec3f toBlock(Shape const& shape, Vec3f const& model) {
    auto const  origin = blockOrigin(shape);
    auto const& c      = modelOf(shape.kind).centre;
    float const unit   = modelOf(shape.kind).scale / 16;
    Vec3f const centred{
        (model.x - origin.x - c.x) * unit,
        (c.y - model.y + origin.y) * unit,
        (c.z - model.z + origin.z) * unit
    };
    auto const p = shape.rotation.apply(centred);
    return {p.x + 0.5f + shape.offset.x, p.y + 0.5f + shape.offset.y, p.z + 0.5f + shape.offset.z};
}

Vec3f toModel(Shape const& shape, Vec3f const& block) {
    auto const origin  = blockOrigin(shape);
    auto const centred = shape.rotation.applyInverse(
        {block.x - 0.5f - shape.offset.x, block.y - 0.5f - shape.offset.y, block.z - 0.5f - shape.offset.z}
    );
    auto const& c    = modelOf(shape.kind).centre;
    float const unit = modelOf(shape.kind).scale / 16;
    return {centred.x / unit + c.x + origin.x, c.y - centred.y / unit + origin.y, c.z - centred.z / unit + origin.z};
}

Box boxOf(Shape const& shape, Piece const& piece) {
    auto const a = toBlock(shape, piece.min), b = toBlock(shape, piece.max);
    return {
        {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
        {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}
    };
}

// Same faces, but inside the block and clear of its borders.
Box standIn(Box box) {
    for (int axis = 0; axis < 3; ++axis) {
        box.min[axis] = std::clamp(box.min[axis], 0.1f, 0.7f);
        box.max[axis] = std::clamp(box.max[axis], box.min[axis] + 0.2f, 0.9f);
    }
    return box;
}

Vec3f tiltedDirection(Cuboid const& c, Vec3f const& d) {
    if (c.posed) {
        Vec3f out;
        for (int r = 0; r < 3; ++r) out[r] = c.pose[r][0] * d.x + c.pose[r][1] * d.y + c.pose[r][2] * d.z;
        return out;
    }
    if (c.tilt == 0) return d;
    float const s = std::sin(c.tilt), k = std::cos(c.tilt);
    if (c.tiltAxis == 0) return {d.x, d.y * k - d.z * s, d.y * s + d.z * k};
    if (c.tiltAxis == 1) return {d.x * k + d.z * s, d.y, d.z * k - d.x * s};
    return {d.x * k - d.y * s, d.x * s + d.y * k, d.z};
}

Vec3f yawed(Shape const& shape, Vec3f const& d) {
    return {d.x * shape.yawCos - d.z * shape.yawSin, d.y, d.x * shape.yawSin + d.z * shape.yawCos};
}

bool needsStandIn(Cuboid const& c, Box const& box) {
    if (c.tilt != 0 || c.posed) return true;
    for (int axis = 0; axis < 3; ++axis)
        if (box.min[axis] < -0.001f || box.max[axis] > 1.001f || box.max[axis] - box.min[axis] < 0.001f) return true;
    return false;
}

// The final place of a model point.
Vec3f place(Shape const& shape, Cuboid const& c, Vec3f const& model) {
    Vec3f m;
    if (c.posed) {
        auto const t = tiltedDirection(c, model);
        m            = {t.x + c.pose[0][3], t.y + c.pose[1][3], t.z + c.pose[2][3]};
    } else {
        auto const t = tiltedDirection(c, {model.x - c.pivot.x, model.y - c.pivot.y, model.z - c.pivot.z});
        m            = {t.x + c.pivot.x, t.y + c.pivot.y, t.z + c.pivot.z};
    }
    if (shape.placement) return shape.placement->point(m);
    auto const b = toBlock(shape, m);
    auto const p = yawed(shape, {b.x - 0.5f, b.y, b.z - 0.5f});
    return {p.x + 0.5f, p.y, p.z + 0.5f};
}

Vec2f texel(Cuboid const& c, ModelFace face, Vec3f const& p) {
    if (c.mirror) {
        if (face == XMax) face = XMin;
        else if (face == XMin) face = XMax;
    }
    if (c.flat && face == Back) face = Front;
    auto const along = [&](int axis) {
        float const g = c.inflate, size = c.texDim[axis];
        return size == 0 ? 0 : (p[axis] - c.texMin[axis] + g) * size / (size + 2 * g);
    };
    float const x = c.mirror ? c.texDim.x - along(0) : along(0), y = along(1), z = along(2);
    float const w = c.texDim.x, d = c.texDim.z;
    float const u = c.texU, v = c.texV;
    switch (face) {
    case XMax:
        return {u + d + w + z, v + d + y};
    case XMin:
        return {u + d - z, v + d + y};
    case Top:
        return {u + d + x, v + d - z};
    case Bottom:
        return {u + d + w + x, v + d - z};
    case Front:
        return {u + d + x, v + d + y};
    case Back:
        return {u + d + w + d + w - x, v + d + y};
    }
    return {};
}

} // namespace

Vec3f Placement::point(Vec3f const& p) const {
    Vec3f out;
    for (int r = 0; r < 3; ++r) out[r] = m[r][0] * p.x + m[r][1] * p.y + m[r][2] * p.z + m[r][3];
    return out;
}

Vec3f Placement::direction(Vec3f const& d) const {
    Vec3f out;
    for (int r = 0; r < 3; ++r) out[r] = m[r][0] * d.x + m[r][1] * d.y + m[r][2] * d.z;
    float const length = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return {out.x / length, out.y / length, out.z / length};
}

float Placement::scale() const { return 16 * std::sqrt(m[0][0] * m[0][0] + m[1][0] * m[1][0] + m[2][0] * m[2][0]); }

void Placement::resize(float factor) {
    for (auto& row : m)
        for (int c = 0; c < 3; ++c) row[c] *= factor;
}

Vec3f Rotation::apply(Vec3f const& v) const {
    Vec3f out;
    for (int r = 0; r < 3; ++r)
        out[r] =
            static_cast<float>(m[r][0]) * v.x + static_cast<float>(m[r][1]) * v.y + static_cast<float>(m[r][2]) * v.z;
    return out;
}

Vec3f Rotation::applyInverse(Vec3f const& v) const {
    Vec3f out;
    for (int c = 0; c < 3; ++c)
        out[c] =
            static_cast<float>(m[0][c]) * v.x + static_cast<float>(m[1][c]) * v.y + static_cast<float>(m[2][c]) * v.z;
    return out;
}

Rotation chestRotation(Horizontal facing) {
    switch (facing) {
    case Horizontal::West:
        return {{{{0, 0, -1}, {0, 1, 0}, {1, 0, 0}}}};
    case Horizontal::North:
        return {{{{-1, 0, 0}, {0, 1, 0}, {0, 0, -1}}}};
    case Horizontal::East:
        return {{{{0, 0, 1}, {0, 1, 0}, {-1, 0, 0}}}};
    case Horizontal::South:
        break;
    }
    return {{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
}

Rotation shulkerRotation(Face facing) {
    switch (facing) {
    case Face::Down:
        return {{{{1, 0, 0}, {0, -1, 0}, {0, 0, -1}}}};
    case Face::North:
        return {{{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}}}};
    case Face::South:
        return {{{{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}}};
    case Face::West:
        return {{{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}}};
    case Face::East:
        return {{{{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}}}};
    case Face::Up:
        break;
    }
    return {{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}};
}

// First one, then the other.
static Rotation combined(Rotation const& first, Rotation const& second) {
    Rotation result;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            int sum = 0;
            for (int k = 0; k < 3; ++k) sum += second.m[r][k] * first.m[k][c];
            result.m[r][c] = static_cast<std::int8_t>(sum);
        }
    return result;
}

Rotation bedRotation(Horizontal direction) {
    // Tipping the model over makes its y = 0 end point north; from there on it is a turn like that of a chest.
    auto const opposite = static_cast<Horizontal>((static_cast<int>(direction) + 2) % 4);
    return combined(shulkerRotation(Face::North), chestRotation(opposite));
}

Rotation pistonRotation(Face facing) {
    // Unlike a shulker box, a piston on its side has the same edge at the top in all four directions.
    auto const sideways = [](Horizontal direction) {
        return combined(shulkerRotation(Face::South), chestRotation(direction));
    };
    switch (facing) {
    case Face::North:
        return sideways(Horizontal::North);
    case Face::South:
        return sideways(Horizontal::South);
    case Face::West:
        return sideways(Horizontal::West);
    case Face::East:
        return sideways(Horizontal::East);
    default:
        return shulkerRotation(facing);
    }
}

Rotation bellRotation() { return shulkerRotation(Face::Down); }

Rotation headRotation() { return chestRotation(Horizontal::North); }

Shape floorHead(ModelKind kind, float degrees) {
    Shape       shape{kind, 0, headRotation()};
    float const radians = degrees * 3.14159265f / 180;
    shape.yawSin        = std::sin(radians);
    shape.yawCos        = std::cos(radians);
    return shape;
}

Shape wallHead(ModelKind kind, Horizontal facing) {
    Shape shape{
        kind,
        0,
        headRotation(),
        {0, 0.25f, 0.24f}
    };
    switch (facing) {
    case Horizontal::South:
        shape.yawSin = 0;
        shape.yawCos = -1;
        break;
    case Horizontal::West:
        shape.yawSin = -1;
        shape.yawCos = 0;
        break;
    case Horizontal::East:
        shape.yawSin = 1;
        shape.yawCos = 0;
        break;
    case Horizontal::North:
        break;
    }
    return shape;
}

float degreesOf(Horizontal facing) { return static_cast<float>(facing) * 90; }

Shape sign(ModelKind kind, float degrees) {
    Shape shape{kind, 0, chestRotation(Horizontal::South)};
    if (kind == ModelKind::StandingSign) shape.offset = {0, -0.0633f, 0};
    if (kind == ModelKind::WallSign) shape.offset = {0, -0.3125f, -0.4375f};
    float const radians = degrees * 3.14159265f / 180;
    shape.yawSin        = std::sin(radians);
    shape.yawCos        = std::cos(radians);
    return shape;
}

Shape banner(ModelKind kind, float degrees, std::shared_ptr<Flag const> flag) {
    auto shape = sign(kind, degrees);
    // The one on a wall reaches far into the block below.
    shape.offset = kind == ModelKind::WallBanner ? Vec3f{0, -0.981f, -0.4375f} : Vec3f{0, -0.033f, 0};
    shape.flag   = std::move(flag);
    return shape;
}

Shape golem(ModelKind kind, Horizontal facing) {
    Shape       shape{kind, 0, headRotation()};
    float const radians = (degreesOf(facing) + 180) * 3.14159265f / 180; // the model looks north
    shape.yawSin        = std::sin(radians);
    shape.yawCos        = std::cos(radians);
    return shape;
}

Shape bell(bool standing) {
    Shape shape{ModelKind::Bell, 0, bellRotation()};
    if (!standing) shape.offset.y = 0.186f; // the game draws them at 1.5 instead of 1.314
    return shape;
}

Shape piston(ModelKind kind, Face facing) { return {kind, 0, pistonRotation(facing)}; }

Shape turned(Shape shape, Vec3f pivot, Vec3f radians) {
    // Where the origin and the axes of the model go without the turn.
    Vec3f const origin = place(shape, Cuboid{}, {});
    Vec3f const axes[]{
        place(shape, Cuboid{}, {1, 0, 0}),
        place(shape, Cuboid{}, {0, 1, 0}),
        place(shape, Cuboid{}, {0, 0, 1})
    };
    auto const turn = [&](Vec3f p) {
        for (int axis = 0; axis < 3; ++axis) {
            int const   a = (axis + 1) % 3, b = (axis + 2) % 3;
            float const s = std::sin(radians[axis]), k = std::cos(radians[axis]), pa = p[a], pb = p[b];
            p[a] = pa * k - pb * s;
            p[b] = pa * s + pb * k;
        }
        return p;
    };
    Placement   result;
    Vec3f const moved = turn({origin.x - pivot.x, origin.y - pivot.y, origin.z - pivot.z});
    for (int column = 0; column < 3; ++column) {
        auto const& axis = axes[column];
        auto const  d    = turn({axis.x - origin.x, axis.y - origin.y, axis.z - origin.z});
        for (int row = 0; row < 3; ++row) result.m[row][column] = d[row];
    }
    for (int row = 0; row < 3; ++row) result.m[row][3] = moved[row] + pivot[row];
    shape.placement = result;
    return shape;
}

Shape ringing(Shape bell, Horizontal direction, float ticks) {
    // The game stops a bell wherever it is, after about 30 ticks. Here it comes to rest by then, so nothing jumps.
    float const fade  = std::clamp((30 - ticks) / 12, 0.0f, 1.0f);
    float const swing = std::sin(ticks / Pi) / (4 + ticks / 3) * fade;
    Vec3f       radians;
    switch (direction) { // the side that was hit, from which the bell swings away first
    case Horizontal::South:
        radians.x = swing;
        break;
    case Horizontal::North:
        radians.x = -swing;
        break;
    case Horizontal::West:
        radians.z = swing;
        break;
    case Horizontal::East:
        radians.z = -swing;
        break;
    }
    float const pivot = 0.75f + bell.offset.y;
    return turned(std::move(bell), {0.5f, pivot, 0.5f}, radians);
}

Shape wobbling(Shape pot, bool success, float progress) {
    Vec3f radians;
    if (success) {
        float const t = progress * 2 * Pi;
        radians.x     = -1.5f * (std::cos(t) + 0.5f) * std::sin(t / 2) / 64;
        radians.z     = std::sin(t) / 64;
    } else {
        radians.y = std::sin(-progress * 3 * Pi) * 0.125f * (1 - progress);
    }
    return turned(std::move(pot), {0.5f, 0, 0.5f}, radians);
}

Shape decoratedPot(Horizontal front) { return {ModelKind::DecoratedPot, 0, chestRotation(front)}; }

Pos secondHalfOffset(Horizontal facing) {
    auto const step = chestRotation(facing).apply({1, 0, 0});
    return {static_cast<int>(step.x), static_cast<int>(step.y), static_cast<int>(step.z)};
}

std::optional<int> halfOf(Pos const& self, Pos const& other, Horizontal facing) {
    auto const step = secondHalfOffset(facing);
    if (Pos{self.x + step.x, self.y + step.y, self.z + step.z} == other) return 0;
    if (Pos{other.x + step.x, other.y + step.y, other.z + step.z} == self) return 1;
    return std::nullopt;
}

int cuboidCount(ModelKind kind) { return modelOf(kind).count; }

int cuboidCount(Shape const& shape) {
    return modelOf(shape.kind).count + (shape.flag ? static_cast<int>(shape.flag->pieces.size()) : 0);
}

std::optional<Box> cuboidBounds(Shape const& shape, int cuboid) {
    auto const source = cuboidOf(shape, cuboid);
    if (!source) return std::nullopt;
    auto const piece = pieceOf(shape, *source);
    if (!piece) return std::nullopt;
    auto const box = boxOf(shape, *piece);
    return needsStandIn(*source, box) ? standIn(box) : box;
}

bool isMoved(Shape const& shape, int cuboid) {
    auto const source = cuboidOf(shape, cuboid);
    if (!source) return false;
    auto const piece = pieceOf(shape, *source);
    return piece
        && (shape.placement || shape.yawSin != 0 || shape.yawCos != 1 || needsStandIn(*source, boxOf(shape, *piece)));
}

Vec3f movedDirection(Shape const& shape, int cuboid, Vec3f const& direction) {
    auto const inModel = shape.rotation.applyInverse(direction);
    // Model space has y and z the other way round.
    auto const t = tiltedDirection(cuboidOf(shape, cuboid).value_or(Cuboid{}), {inModel.x, -inModel.y, -inModel.z});
    if (shape.placement) return shape.placement->direction(t);
    return yawed(shape, shape.rotation.apply({t.x, -t.y, -t.z}));
}

std::uint8_t visibleFaces(Shape const& shape, int cuboid) {
    auto const source = cuboidOf(shape, cuboid);
    if (!source) return 0;
    auto const piece = pieceOf(shape, *source);
    if (!piece) return 0;
    // Outward normals of the model faces, in block space before the shape's rotation.
    constexpr std::array<Vec3f, 6> Normals{
        {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}
    };
    std::uint8_t faces = 0;
    for (std::uint8_t f = XMax; f <= Back; ++f) {
        if (piece->hidden & bit(static_cast<ModelFace>(f))) continue;
        auto const n    = shape.rotation.apply(Normals[f]);
        Face       face = Face::Up;
        if (n.y < -0.5f) face = Face::Down;
        else if (n.z < -0.5f) face = Face::North;
        else if (n.z > 0.5f) face = Face::South;
        else if (n.x < -0.5f) face = Face::West;
        else if (n.x > 0.5f) face = Face::East;
        faces = static_cast<std::uint8_t>(faces | 1u << static_cast<unsigned>(face));
    }
    return faces;
}

std::optional<MappedQuad> mapQuad(Shape const& shape, int cuboid, std::span<Vec3f const, 4> corners, float tolerance) {
    auto const bounds = cuboidBounds(shape, cuboid);
    if (!bounds) return std::nullopt;
    auto const& model = modelOf(shape.kind);
    auto const  box   = *cuboidOf(shape, cuboid);
    auto const  piece = *pieceOf(shape, box);
    auto const  real  = boxOf(shape, piece);

    // Seen from the model, to tell its faces apart.
    auto const  a = toModel(shape, bounds->min), b = toModel(shape, bounds->max);
    Vec3f const middle{(a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2};

    // Snap to the exact corner so float error in large coordinates cannot shift the texture.
    std::array<Vec3f, 4> snapped{};
    unsigned             seen = 0;
    for (int i = 0; i < 4; ++i) {
        Vec3f exact, tessellated;
        for (int axis = 0; axis < 3; ++axis) {
            float const low = bounds->min[axis], high = bounds->max[axis], value = corners[i][axis];
            bool const  isLow = std::abs(value - low) <= std::abs(value - high);
            if (!(std::abs(value - (isLow ? low : high)) <= tolerance)) return std::nullopt;
            exact[axis]       = isLow ? real.min[axis] : real.max[axis];
            tessellated[axis] = isLow ? low : high;
        }
        snapped[i]          = toModel(shape, exact);
        auto const inModel  = toModel(shape, tessellated);
        auto const upper    = [&](int axis) { return inModel[axis] > middle[axis] ? 1u : 0u; };
        seen               |= 1u << (upper(0) | upper(1) << 1 | upper(2) << 2);
    }

    ModelFace face;
    switch (seen) { // which of the 8 corners were used
    case 0b10101010:
        face = XMax;
        break;
    case 0b01010101:
        face = XMin;
        break;
    case 0b11001100:
        face = Bottom;
        break;
    case 0b00110011:
        face = Top;
        break;
    case 0b11110000:
        face = Back;
        break;
    case 0b00001111:
        face = Front;
        break;
    default:
        return std::nullopt;
    }

    MappedQuad quad;
    quad.visible = (piece.hidden & bit(face)) == 0;
    quad.texture = box.texture;
    quad.tint    = box.tint;
    for (int i = 0; i < 4; ++i) {
        quad.corners[i] = place(shape, box, snapped[i]);
        // The inside of an open shulker box would flicker with the blocks that touch it from outside. The game makes
        // its model a little smaller as well.
        if (shape.moving && shape.kind == ModelKind::ShulkerBox)
            for (int axis = 0; axis < 3; ++axis) quad.corners[i][axis] += (0.5f - quad.corners[i][axis]) * 0.004f;
        if (box.ownTextures) {
            quad.texture = potTexture(face);
            quad.uv[i]   = potTexel(face, snapped[i]);
            continue;
        }
        auto const t = texel(box, face, snapped[i]);
        quad.uv[i]   = {t.u / model.texture.u, t.v / model.texture.v};
    }
    return quad;
}

} // namespace bbbe::core
