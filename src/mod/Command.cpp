#include "mod/Command.h"

#include "mod/BetterBlockEntities.h"
#include "render/Renderer.h"

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"

namespace bbbe {

void registerCommand() {
    auto& command =
        ll::command::CommandRegistrar::getClientInstance().getOrCreateCommand("bbbe", "Better Bedrock Block Entities");
    command.overload().text("on").execute([](CommandOrigin const&, CommandOutput& output) {
        BetterBlockEntities::getInstance().setEnabled(true);
        output.success("Better Bedrock Block Entities: on");
    });
    command.overload().text("off").execute([](CommandOrigin const&, CommandOutput& output) {
        BetterBlockEntities::getInstance().setEnabled(false);
        output.success("Better Bedrock Block Entities: off, everything is drawn the vanilla way");
    });
    command.overload().text("shade").text("terrain").execute([](CommandOrigin const&, CommandOutput& output) {
        BetterBlockEntities::getInstance().setTerrainShade(true);
        output.success("Moving lids, bells and heads are shaded like terrain");
    });
    command.overload().text("shade").text("vanilla").execute([](CommandOrigin const&, CommandOutput& output) {
        BetterBlockEntities::getInstance().setTerrainShade(false);
        output.success("Moving lids, bells and heads are drawn by the game");
    });
    command.overload().text("status").execute([](CommandOrigin const&, CommandOutput& output) {
        output.success(render::statusText());
    });
}

} // namespace bbbe
