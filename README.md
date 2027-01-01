# Better Bedrock Block Entities

<img src="https://raw.githubusercontent.com/ashtonckj/Better-Bedrock-Block-Entities/main/assets/icon.png" alt="Icon" width="96" align="right">

More FPS around chests, signs, beds, pistons and other block entities.

Minecraft Bedrock draws each of these blocks one by one, every frame. This mod draws them together with the normal blocks
around them while they are not moving. They still open, ring and push like before.

![13 FPS without the mod, 144 FPS with it](https://raw.githubusercontent.com/ashtonckj/Better-Bedrock-Block-Entities/main/assets/comparison.jpg)

It is a **client-side** [LeviLamina](https://github.com/LiteLDev/LeviLamina) mod: only you need it, not the server, and it
never changes your world.

## Supported blocks

![All supported blocks](https://raw.githubusercontent.com/ashtonckj/Better-Bedrock-Block-Entities/main/assets/blocks.jpg)

- Chests, trapped chests, copper chests, ender chests and shulker boxes
- Signs, hanging signs and banners
- Beds, bells, decorated pots, heads and skulls
- Copper golem statues
- Pistons and sticky pistons

Blocks such as brewing stands, flower pots, torches and sculk sensors are fast in Bedrock already.

## Install

You need Minecraft Bedrock 1.26.60 for Windows with the LeviLamina 26.60 client, for example from LeviLauncher.

Download the zip from [Releases](https://github.com/ashtonckj/Better-Bedrock-Block-Entities/releases), put the
`BetterBedrockBlockEntities` folder into the `mods` folder of your instance and start the game.

## Commands

| Command                      | What it does                                         |
| ---------------------------- | ---------------------------------------------------- |
| `/bbbe on`, `/bbbe off`      | Switches the mod on or off                           |
| `/bbbe config list`          | Shows all settings                                   |
| `/bbbe config banners false` | Switches one kind of block off, `true` for on again  |
| `/bbbe status`               | Shows numbers that help with a bug report            |

## Known limits

- Banners do not wave. `/bbbe config banners false` brings that back.
- After placing thousands of blocks at once with `/fill`, they can take a few seconds to appear.

## Good to know

- Works together with [OptiPiston](https://github.com/wo55555/OptiPiston), which makes moving pistons faster.
- The idea comes from [Better Block Entities](https://modrinth.com/mod/better-block-entities) for Java Edition. This is a
  separate project and shares no code with it.
- Found a problem? Open an [issue](https://github.com/ashtonckj/Better-Bedrock-Block-Entities/issues) with a screenshot.

## Build

Needs Visual Studio 2022 with C++, [LLVM](https://github.com/llvm/llvm-project/releases) and [xmake](https://xmake.io).

```powershell
xmake f -y -p windows -a x64 -m release
xmake
```

## License

[MIT](https://github.com/ashtonckj/Better-Bedrock-Block-Entities/blob/main/LICENSE). Not an official Minecraft product, and not approved by or associated with Mojang or Microsoft.
