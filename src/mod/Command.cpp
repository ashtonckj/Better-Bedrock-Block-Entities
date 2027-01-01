#include "mod/Command.h"

#include "mod/BetterBlockEntities.h"
#include "render/Renderer.h"

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"

#include <format>
#include <string>

namespace bbbe {

struct OptionValue {
    bool value;
};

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
    command.overload().text("config").text("list").execute([](CommandOrigin const&, CommandOutput& output) {
        auto const& config = BetterBlockEntities::getInstance().getConfig();
        std::string text   = "Change one with /bbbe config <name> <true|false>";
        for (auto const& option : Options) text += std::format("\n{}: {}", option.name, config.*option.value);
        output.success(text);
    });
    for (auto const& option : Options) {
        command.overload<OptionValue>()
            .text("config")
            .text(option.name)
            .required("value")
            .execute([&option](CommandOrigin const&, CommandOutput& output, OptionValue const& parameters) {
                BetterBlockEntities::getInstance().setOption(option, parameters.value);
                output.success(std::format("{}: {}", option.name, parameters.value));
            });
    }
    command.overload().text("status").execute([](CommandOrigin const&, CommandOutput& output) {
        output.success(render::statusText());
    });
}

} // namespace bbbe
