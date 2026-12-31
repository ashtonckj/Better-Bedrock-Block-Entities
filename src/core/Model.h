#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

// Geometry of the block entity models this mod bakes into terrain. No game headers in here.
//
// Model space is the one the vanilla box models use: pixels, y pointing down, front at z = 0.
// Block space is 0..1 inside one block, y pointing up.

namespace bbbe::core {

struct Vec2f {
    float u{}, v{};
};

struct Vec3f {
    float x{}, y{}, z{};

    [[nodiscard]] float operator[](int axis) const { return axis == 0 ? x : axis == 1 ? y : z; }
    float&              operator[](int axis) { return axis == 0 ? x : axis == 1 ? y : z; }
};

struct Pos {
    int x{}, y{}, z{};

    bool operator==(Pos const&) const = default;
};

struct Box {
    Vec3f min, max;
};

enum class ModelKind : std::uint8_t { SingleChest, DoubleChest, ShulkerBox, Bed, Bell, Head };

// Horizontal directions in the order of the game's Direction::Type.
enum class Horizontal : std::uint8_t { South = 0, West = 1, North = 2, East = 3 };

// The game's block face ids.
enum class Face : std::uint8_t { Down = 0, Up = 1, North = 2, South = 3, West = 4, East = 5 };

// A proper rotation about the block centre whose entries are only -1, 0 and 1.
struct Rotation {
    std::array<std::array<std::int8_t, 3>, 3> m{};

    [[nodiscard]] Vec3f apply(Vec3f const& v) const;
    [[nodiscard]] Vec3f applyInverse(Vec3f const& v) const;
};

[[nodiscard]] Rotation chestRotation(Horizontal facing);
[[nodiscard]] Rotation shulkerRotation(Face facing);

// `direction` points from the foot of the bed to its head.
[[nodiscard]] Rotation bedRotation(Horizontal direction);
[[nodiscard]] Rotation bellRotation();
[[nodiscard]] Rotation headRotation();

// Offset from the first half of a double chest to its second half.
[[nodiscard]] Pos secondHalfOffset(Horizontal facing);

// Which half of the pair `self` is (0 or 1), or nullopt if the two blocks do not form a pair for this facing.
[[nodiscard]] std::optional<int> halfOf(Pos const& self, Pos const& other, Horizontal facing);

// What one block contributes to the terrain mesh.
struct Shape {
    ModelKind kind{ModelKind::SingleChest};
    int       half{0}; // DoubleChest: see halfOf(); Bed: 0 is the head end
    Rotation  rotation{};
    Vec3f     offset{};               // moves the model, in blocks
    float     yawSin{0}, yawCos{1};   // turns the finished model around the vertical axis of the block, see turned()

    [[nodiscard]] bool isTurned() const { return yawSin != 0 || yawCos != 1; }
};

// A head facing north, turned clockwise as seen from above.
[[nodiscard]] Shape floorHead(float degrees);
[[nodiscard]] Shape wallHead(Horizontal facing);

// Applies the yaw of a shape to a point in block space, or to a direction.
[[nodiscard]] Vec3f turned(Shape const& shape, Vec3f const& point);
[[nodiscard]] Vec3f turnedDirection(Shape const& shape, Vec3f const& direction);

inline constexpr int MaxCuboids = 8;

[[nodiscard]] int cuboidCount(ModelKind kind);

// Bounds of one cuboid in block space before the yaw, or nullopt if this half does not contain it.
[[nodiscard]] std::optional<Box> cuboidBounds(Shape const& shape, int cuboid);

// Faces of cuboidBounds() that can be seen from outside the closed model: bit n is Face n.
[[nodiscard]] std::uint8_t visibleFaces(Shape const& shape, int cuboid);

struct MappedQuad {
    bool                 visible{}; // false: an interior face that must not be drawn
    std::array<Vec2f, 4> uv{};      // 0..1 across the model's own texture
};

// Maps one face of cuboidBounds() to its texture. Every corner must sit on a corner of the bounds within `tolerance`;
// the order of the corners does not matter. Returns nullopt for anything that is not such a face.
[[nodiscard]] std::optional<MappedQuad>
mapQuad(Shape const& shape, int cuboid, std::span<Vec3f const, 4> corners, float tolerance);

} // namespace bbbe::core
