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

// False if the mod or this kind of block is switched off.
[[nodiscard]] bool isSwitchedOn(core::Part const& part);

[[nodiscard]] std::optional<Subject> subjectOf(BlockActor& actor);

// Cheap and callable from any thread, unlike everything else here.
[[nodiscard]] bool canBeSubject(BlockActor const& actor);

// True while the lid of a chest or shulker box is not shut.
[[nodiscard]] bool isLidMoving(ChestBlockActor const& actor);

// Empty if this one has to stay vanilla.
[[nodiscard]] std::vector<core::PartPtr> makeParts(BlockSource& region, BlockActor& actor, Block const& block);

// The same for the moment `alpha` between two ticks, with lids and the like where they are then. Empty for everything
// that does not move on its own, or if the game has to draw it.
[[nodiscard]] std::vector<core::PartPtr>
makeMovingParts(BlockSource& region, BlockActor& actor, Block const& block, float alpha);

// Pistons count as moving until some ticks after they stopped, so the time has to be known.
void setSubjectTime(int ticks);

// Identifies what a piston is doing, 0 for everything else.
[[nodiscard]] unsigned pistonActivity(BlockActor const& actor);

// The server told that this piston is about to move.
void wakePiston(BlockActor const& actor);

// A piston that has nothing to do in a tick, whether it is drawn as terrain or not.
[[nodiscard]] bool isPistonIdle(BlockActor const& actor);

// Some blocks are measured when the game draws them, and have no parts before that. True once this is settled.
[[nodiscard]] bool isReadyToBake(BlockActor const& actor, Block const& block);

// The model whose drawing tells where the game puts a head or statue, or nullptr.
[[nodiscard]] Model* modelToMeasure(BlockActor const& actor, Block const& block);

// The terrain atlas was rebuilt, so every texture may have moved.
void forgetTextures();

// The resource pack of this mod is not loaded.
[[nodiscard]] bool isPackMissing();

} // namespace bbbe::render
