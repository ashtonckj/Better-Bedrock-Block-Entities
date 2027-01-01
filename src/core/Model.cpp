#include "core/Model.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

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
    float        tilt{};     // radians around an axis through the pivot, in model space
    int          tiltAxis{}; // 0 for x, 2 for z
    Vec3f        pivot{};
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

// Modelled standing up: the pillow is at y = 0, the mattress faces the front. bedRotation() lays it down.
constexpr Model bedModel() {
    constexpr Vec3f Leg{3, 3, 3};
    constexpr auto  Hidden = bit(Front);
    return {
        {{
            {{0, 0, 7}, {16, 32, 13}, {0, 0, 7}, {16, 32, 6}, 0, 0, 0},
            {{0, 0, 13}, {3, 3, 16}, {0, 0, 13}, Leg, 0, 38, Hidden},
            {{13, 0, 13}, {16, 3, 16}, {13, 0, 13}, Leg, 12, 38, Hidden},
            {{0, 29, 13}, {3, 32, 16}, {0, 29, 13}, Leg, 0, 44, Hidden},
            {{13, 29, 13}, {16, 32, 16}, {13, 29, 13}, Leg, 12, 44, Hidden},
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
        {{5, 6, 5}, {11, 13, 11}, {5, 6, 5}, {6, 7, 6}, 0, 0, bit(Top)},
        {{4, 4, 4}, {12, 6, 12}, {4, 4, 4}, {8, 2, 8}, 0, 13, 0},
    }},
    2,
    {32, 32},
};

constexpr Cuboid whole(Vec3f min, Vec3f size, float u, float v, bool mirror = false) {
    return {min, {min.x + size.x, min.y + size.y, min.z + size.z}, min, size, u, v, 0, mirror};
}

constexpr Cuboid tilted(Cuboid cuboid, float radians, int axis, Vec3f pivot) {
    cuboid.tilt     = radians;
    cuboid.tiltAxis = axis;
    cuboid.pivot    = pivot;
    return cuboid;
}

// The heads are geometry.mob_head, player_head, dragon_head and piglin of the vanilla resource pack, seen from the neck:
// y = 0 is the joint, which is 24 in those files, and y points down.
constexpr Vec3f HeadCentre{0, -8, 0}; // heads stand on the ground

constexpr Model mobHead(float textureHeight) {
    return {{{whole({-4, -8, -4}, {8, 8, 8}, 0, 0)}}, 1, {64, textureHeight}, -1, 1, HeadCentre};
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

constexpr Model const& modelOf(ModelKind kind) {
    switch (kind) {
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
    if (c.tilt == 0) return d;
    float const s = std::sin(c.tilt), k = std::cos(c.tilt);
    if (c.tiltAxis == 0) return {d.x, d.y * k - d.z * s, d.y * s + d.z * k};
    return {d.x * k - d.y * s, d.x * s + d.y * k, d.z};
}

Vec3f yawed(Shape const& shape, Vec3f const& d) {
    return {d.x * shape.yawCos - d.z * shape.yawSin, d.y, d.x * shape.yawSin + d.z * shape.yawCos};
}

bool needsStandIn(Cuboid const& c, Box const& box) {
    if (c.tilt != 0) return true;
    for (int axis = 0; axis < 3; ++axis)
        if (box.min[axis] < -0.001f || box.max[axis] > 1.001f) return true;
    return false;
}

// The final place of a model point.
Vec3f place(Shape const& shape, Cuboid const& c, Vec3f const& model) {
    auto const t = tiltedDirection(c, {model.x - c.pivot.x, model.y - c.pivot.y, model.z - c.pivot.z});
    auto const b = toBlock(shape, {t.x + c.pivot.x, t.y + c.pivot.y, t.z + c.pivot.z});
    auto const p = yawed(shape, {b.x - 0.5f, b.y, b.z - 0.5f});
    return {p.x + 0.5f, p.y, p.z + 0.5f};
}

Vec2f texel(Cuboid const& c, ModelFace face, Vec3f const& p) {
    if (c.mirror) {
        if (face == XMax) face = XMin;
        else if (face == XMin) face = XMax;
    }
    float const x = c.mirror ? c.texMin.x + c.texDim.x - p.x : p.x - c.texMin.x, y = p.y - c.texMin.y, z = p.z - c.texMin.z;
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

Vec3f Rotation::apply(Vec3f const& v) const {
    Vec3f out;
    for (int r = 0; r < 3; ++r)
        out[r] = static_cast<float>(m[r][0]) * v.x + static_cast<float>(m[r][1]) * v.y
               + static_cast<float>(m[r][2]) * v.z;
    return out;
}

Vec3f Rotation::applyInverse(Vec3f const& v) const {
    Vec3f out;
    for (int c = 0; c < 3; ++c)
        out[c] = static_cast<float>(m[0][c]) * v.x + static_cast<float>(m[1][c]) * v.y
               + static_cast<float>(m[2][c]) * v.z;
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

Rotation bedRotation(Horizontal direction) {
    // Tipping the model over makes its y = 0 end point north; from there on it is a turn like that of a chest.
    auto const tip      = shulkerRotation(Face::North);
    auto const opposite = static_cast<Horizontal>((static_cast<int>(direction) + 2) % 4);
    auto const turn     = chestRotation(opposite);
    Rotation   result;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            int sum = 0;
            for (int k = 0; k < 3; ++k) sum += turn.m[r][k] * tip.m[k][c];
            result.m[r][c] = static_cast<std::int8_t>(sum);
        }
    return result;
}

Rotation bellRotation() { return shulkerRotation(Face::Down); }

Rotation headRotation() { return chestRotation(Horizontal::North); }

Shape floorHead(ModelKind kind, float degrees) {
    Shape shape{kind, 0, headRotation()};
    float const radians = degrees * 3.14159265f / 180;
    shape.yawSin        = std::sin(radians);
    shape.yawCos        = std::cos(radians);
    return shape;
}

Shape wallHead(ModelKind kind, Horizontal facing) {
    Shape shape{kind, 0, headRotation(), {0, 0.25f, 0.24f}};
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

std::optional<Box> cuboidBounds(Shape const& shape, int cuboid) {
    auto const& model = modelOf(shape.kind);
    if (cuboid < 0 || cuboid >= model.count) return std::nullopt;
    auto const piece = pieceOf(shape, model.cuboids[cuboid]);
    if (!piece) return std::nullopt;
    auto const box = boxOf(shape, *piece);
    return needsStandIn(model.cuboids[cuboid], box) ? standIn(box) : box;
}

bool isMoved(Shape const& shape, int cuboid) {
    auto const& model = modelOf(shape.kind);
    if (cuboid < 0 || cuboid >= model.count) return false;
    auto const piece = pieceOf(shape, model.cuboids[cuboid]);
    return piece
        && (shape.yawSin != 0 || shape.yawCos != 1 || needsStandIn(model.cuboids[cuboid], boxOf(shape, *piece)));
}

Vec3f movedDirection(Shape const& shape, int cuboid, Vec3f const& direction) {
    auto const inModel = shape.rotation.applyInverse(direction);
    // Model space has y and z the other way round.
    auto const t = tiltedDirection(modelOf(shape.kind).cuboids[cuboid], {inModel.x, -inModel.y, -inModel.z});
    return yawed(shape, shape.rotation.apply({t.x, -t.y, -t.z}));
}

std::uint8_t visibleFaces(Shape const& shape, int cuboid) {
    auto const& model = modelOf(shape.kind);
    if (cuboid < 0 || cuboid >= model.count) return 0;
    auto const piece = pieceOf(shape, model.cuboids[cuboid]);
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

std::optional<MappedQuad>
mapQuad(Shape const& shape, int cuboid, std::span<Vec3f const, 4> corners, float tolerance) {
    auto const bounds = cuboidBounds(shape, cuboid);
    if (!bounds) return std::nullopt;
    auto const& model = modelOf(shape.kind);
    auto const& box   = model.cuboids[cuboid];
    auto const  piece = *pieceOf(shape, box);
    auto const  real  = boxOf(shape, piece);

    // Snap to the exact corner so float error in large coordinates cannot shift the texture.
    std::array<Vec3f, 4> snapped{};
    unsigned             seen = 0;
    for (int i = 0; i < 4; ++i) {
        Vec3f exact;
        for (int axis = 0; axis < 3; ++axis) {
            float const low = bounds->min[axis], high = bounds->max[axis], value = corners[i][axis];
            bool const  isLow = std::abs(value - low) <= std::abs(value - high);
            if (!(std::abs(value - (isLow ? low : high)) <= tolerance)) return std::nullopt;
            exact[axis] = isLow ? real.min[axis] : real.max[axis];
        }
        snapped[i]       = toModel(shape, exact);
        auto const upper = [&](int axis) {
            return snapped[i][axis] * 2 > piece.min[axis] + piece.max[axis] ? 1u : 0u;
        };
        seen |= 1u << (upper(0) | upper(1) << 1 | upper(2) << 2);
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
    for (int i = 0; i < 4; ++i) {
        auto const t = texel(box, face, snapped[i]);
        quad.uv[i]      = {t.u / model.texture.u, t.v / model.texture.v};
        quad.corners[i] = place(shape, box, snapped[i]);
    }
    return quad;
}

} // namespace bbbe::core
