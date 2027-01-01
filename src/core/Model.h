#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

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

enum class ModelKind : std::uint8_t {
    SingleChest,
    DoubleChest,
    ShulkerBox,
    Bed,
    Bell,
    MobHead,
    PlayerHead,
    DragonHead,
    PiglinHead,
    StandingSign,
    WallSign,
    WallHangingSign,     // on a plank
    CeilingHangingSign,  // on two chains
    AttachedHangingSign, // on a chain that narrows towards the top
    DecoratedPot,
    StandingBanner,
    WallBanner,
    StandingGolem,
    SittingGolem,
    RunningGolem,
    StarGolem,
    PistonHead, // in front of the body, in the same block
    PistonArm,  // stretched out, in the block in front of the body
};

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

// For a piston arm modelled with its head up.
[[nodiscard]] Rotation pistonRotation(Face facing);
[[nodiscard]] Rotation bellRotation();
[[nodiscard]] Rotation headRotation();

// Offset from the first half of a double chest to its second half.
[[nodiscard]] Pos secondHalfOffset(Horizontal facing);

// Which half of the pair `self` is (0 or 1), or nullopt if the two blocks do not form a pair for this facing.
[[nodiscard]] std::optional<int> halfOf(Pos const& self, Pos const& other, Horizontal facing);

// Maps a point of a model, in its pixels, to block space: the last column is where the origin of the model goes.
struct Placement {
    float m[3][4]{};

    [[nodiscard]] Vec3f point(Vec3f const& p) const;
    [[nodiscard]] Vec3f direction(Vec3f const& d) const; // normalized
    [[nodiscard]] float scale() const;                   // 1 if 16 pixels are one block

    void resize(float factor);
};

struct Tint {
    float r{1}, g{1}, b{1};

    bool operator==(Tint const&) const = default;
};

// A rectangle of one color on the cloth of a banner, in pixels from its top left corner as seen from that side. Pieces
// of the edges are given by the pixels of the front they are next to.
enum class FlagSide : std::uint8_t { Front, Back, Left, Right, Top, Bottom };

struct FlagPiece {
    std::uint8_t x{}, y{}, width{}, height{};
    FlagSide     side{};
    Tint         tint;
};

struct Flag {
    std::vector<FlagPiece> pieces;
    std::uint8_t           texture{};
};

// What one block contributes to the terrain mesh.
struct Shape {
    ModelKind                   kind{ModelKind::SingleChest};
    int                         half{0}; // DoubleChest: see halfOf(); Bed: 0 is the head end
    Rotation                    rotation{};
    Vec3f                       offset{};             // moves the model, in blocks
    float                       yawSin{0}, yawCos{1}; // turns the finished model around the vertical axis of the block
    std::shared_ptr<Flag const> flag{};               // only for banners
    bool                        moving{};             // drawn on its own instead of being part of the terrain
    float                       motion{}; // how far a lid is open, 0..1, or for how many ticks a head has been moving
    std::optional<Placement>    placement{}; // overrides all of the above, except that it still has to be about right
};

// One between two posts on the floor is lower than those that hang from a ceiling or from walls.
[[nodiscard]] Shape bell(bool standing);

// A head facing north, turned clockwise as seen from above.
[[nodiscard]] Shape floorHead(ModelKind kind, float degrees);
[[nodiscard]] Shape wallHead(ModelKind kind, Horizontal facing);

inline constexpr int MaxCuboids  = 24;
inline constexpr int MaxTextures = 5; // of one model, see MappedQuad::texture

// Without the pieces of a flag.
[[nodiscard]] int cuboidCount(ModelKind kind);
[[nodiscard]] int cuboidCount(Shape const& shape);

// `degrees` turns clockwise as seen from above, starting from south. Works for all sign kinds.
[[nodiscard]] Shape sign(ModelKind kind, float degrees);
[[nodiscard]] float degreesOf(Horizontal facing);
[[nodiscard]] Shape banner(ModelKind kind, float degrees, std::shared_ptr<Flag const> flag);

// A copper golem statue.
[[nodiscard]] Shape golem(ModelKind kind, Horizontal facing);

// `facing` is where the head points.
[[nodiscard]] Shape piston(ModelKind kind, Face facing);

// Turns the whole model around a point, both in block space: first around x, then y, then z.
[[nodiscard]] Shape turned(Shape shape, Vec3f pivot, Vec3f radians);

// A bell `ticks` after it was hit. It first swings towards `direction`.
[[nodiscard]] Shape ringing(Shape bell, Horizontal direction, float ticks);

// A decorated pot after something was put in, or was refused; `progress` is 0..1.
[[nodiscard]] Shape wobbling(Shape pot, bool success, float progress);

// Texture 0 is the clay of the pot, 1 to 4 are its sides in the game's order: back, left, right, front.
[[nodiscard]] Shape decoratedPot(Horizontal front);

// The box in block space to tessellate for one cuboid, or nullopt if this half does not contain it. Usually that is the
// cuboid itself. Parts that are tilted or stick out of the block get a stand-in with the same faces inside the block,
// because the game computes light and ambient occlusion from it; see isMoved().
[[nodiscard]] std::optional<Box> cuboidBounds(Shape const& shape, int cuboid);

// Faces of cuboidBounds() that can be seen from outside the closed model: bit n is Face n.
[[nodiscard]] std::uint8_t visibleFaces(Shape const& shape, int cuboid);

// True if the quads of this cuboid have to be moved to MappedQuad::corners.
[[nodiscard]] bool isMoved(Shape const& shape, int cuboid);

// Where a normal of the tessellated box points to after the move.
[[nodiscard]] Vec3f movedDirection(Shape const& shape, int cuboid, Vec3f const& direction);

struct MappedQuad {
    bool                 visible{}; // false: an interior face that must not be drawn
    std::uint8_t         texture{}; // which of the model's textures
    Tint                 tint;
    std::array<Vec2f, 4> uv{};      // 0..1 across that texture
    std::array<Vec3f, 4> corners{}; // the final positions in block space
};

// Maps one face of cuboidBounds() to its texture. Every corner must sit on a corner of the bounds within `tolerance`;
// the order of the corners does not matter. Returns nullopt for anything that is not such a face.
[[nodiscard]] std::optional<MappedQuad>
mapQuad(Shape const& shape, int cuboid, std::span<Vec3f const, 4> corners, float tolerance);

} // namespace bbbe::core
