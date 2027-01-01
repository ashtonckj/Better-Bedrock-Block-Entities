#pragma once

#include "core/BakeRegistry.h"
#include "mod/Config.h"

#include <optional>
#include <vector>

class Block;
class BlockActor;
class BlockSource;
class ChestBlockActor;
class Model;
class ModelPart;

namespace bbbe::render {

// A block entity this mod can bake.
struct Subject {
    BlockActor*      actor{};
    core::ActorState state;       // without the block
    bool             trailing{};  // the half of a double chest that draws nothing; the state is that of the other half
    bool             textOnTop{}; // a sign: the game still has to draw its text, see HiddenBoard
    bool             signalsChange{true}; // false if only looking at it every frame tells that it started to move
};

void configureSubjects(Config const& config);

[[nodiscard]] std::optional<Subject> subjectOf(BlockActor& actor);

// Cheap and callable from any thread, unlike everything else here.
[[nodiscard]] bool canBeSubject(BlockActor const& actor);

// True while the lid of a chest or shulker box is not shut.
[[nodiscard]] bool isLidMoving(ChestBlockActor const& actor);

// Empty if this one has to stay vanilla.
[[nodiscard]] std::vector<core::PartPtr> makeParts(BlockSource& region, BlockActor& actor, Block const& block);

// Some blocks are measured when the game draws them, and have no parts before that. True once this is settled.
[[nodiscard]] bool isReadyToBake(BlockActor const& actor, Block const& block);

// The model whose drawing tells where the game puts a head, or nullptr.
[[nodiscard]] Model* modelToMeasure(BlockActor const& actor, Block const& block);

// For those drawn part by part: a part whose place tells that of the whole.
[[nodiscard]] ModelPart const* partToMeasure(BlockActor const& actor);

// The terrain atlas was rebuilt, so every texture may have moved.
void forgetTextures();

// The resource pack of this mod is not loaded.
[[nodiscard]] bool isPackMissing();

} // namespace bbbe::render
