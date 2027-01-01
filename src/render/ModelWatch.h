#pragma once

#include "core/Model.h"

#include <optional>

class BaseActorRenderContext;
class Block;
class Matrix;
class Model;
class ModelPart;
class Vec3;
struct BlockActorRenderData;

namespace bbbe::render {

// Ways to take part in the game's drawing of a model. All of this is for the main thread only.

// The game draws the board and the text of a sign in one go. While a HiddenBoard exists it draws only the text, so that
// the board can be part of the terrain.
class HiddenBoard {
public:
    explicit HiddenBoard(bool hangingSign);
    ~HiddenBoard();

    HiddenBoard(HiddenBoard const&)            = delete;
    HiddenBoard& operator=(HiddenBoard const&) = delete;

private:
    void*** mModel{}; // the model, seen as a pointer to its function table
    void**  mTable{};
};

// False if this does not work in this version of the game. Signs with text have to stay vanilla then.
[[nodiscard]] bool canHideBoards();

// The game decides where a model goes in code that cannot be read from here: its size, its height, and what happens for
// values of a block state that make no sense but can be set with /fill. So the first one of every kind of block is
// drawn by the game while its matrix is noted down, and all others are built with that.
enum class Measured { NotYet, Yes, Impossible };

[[nodiscard]] Measured               placementState(Block const& block);
[[nodiscard]] core::Placement const* placementOf(Block const& block);

// To be told about every model part the game places. Almost always there is nothing to do.
void notePart(ModelPart const& part, Matrix const& matrix, float scale);

// Blocks may be different ones in the next world.
void forgetPlacements();

// While this exists, the first draw of `model` is measured for the block being rendered, if that is still needed.
class Measurement {
public:
    // `part` is one whose boxes are given in the same coordinates as those of the whole model. Its matrix is preferred.
    Measurement(Model& model, ModelPart const* part, BaseActorRenderContext& context, BlockActorRenderData& data);
    // For a model that is drawn part by part.
    Measurement(ModelPart const* part, BaseActorRenderContext& context, Block const& block, Vec3 const& position);
    ~Measurement();

    Measurement(Measurement const&)            = delete;
    Measurement& operator=(Measurement const&) = delete;

private:
    bool start(ModelPart const* part, BaseActorRenderContext& context, Block const& block, Vec3 const& position);

    void***      mModel{};
    void**       mTable{};
    Block const* mBlock{};
    float        mInverseBase[16]{};
    float        mPosition[3]{};
};

} // namespace bbbe::render
