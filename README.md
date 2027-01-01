# Better Bedrock Block Entities

A client-side [LeviLamina](https://github.com/LiteLDev/LeviLamina) mod for Minecraft Bedrock on Windows that makes
large storage rooms cheaper to draw.

Bedrock draws every chest, ender chest and shulker box as a separate model, every frame. This mod builds closed ones
into the terrain mesh, next to ordinary blocks, and goes back to the normal model only while a lid is moving. It brings
the idea of [Better Block Entities](https://modrinth.com/mod/better-block-entities) for Java Edition to Bedrock; no code
is shared with that mod.

> [!WARNING]
> Early version. Try it on a world you have a backup of. It only changes rendering and never touches world data.

## Supported blocks

| Block                                             | Built into terrain |
| ------------------------------------------------- | ------------------ |
| Chest, trapped chest (single and double)          | Yes                |
| Copper chests, all oxidation stages, waxed or not | Yes                |
| Ender chest                                       | Yes                |
| Shulker boxes, all colors and directions          | Yes                |
| Bells                                             | Yes                |
| Heads and skulls of all kinds                     | Yes                |
| Signs and hanging signs, with text                | Yes                |
| Decorated pots with their designs                 | Yes                |
| Beds, all colors                                  | Yes                |
| Banners with all patterns                         | Yes                |
| Copper golem statues in all poses                 | Yes                |
| Pistons and sticky pistons at rest                | Yes                |
| Enchanting tables, lecterns, campfires, ...       | No, vanilla        |

Other redstone components, such as repeaters, comparators, observers, hoppers and dispensers, are ordinary terrain in
Bedrock already, so there is nothing to gain from baking them.

## Requirements

- Minecraft Bedrock 1.26.60 for Windows with the LeviLamina 26.60 **client**, for example installed with LeviLauncher

The mod hooks internal game functions, so it needs a new build for every Minecraft release line.

## Install

1. Close the game.
2. Copy the `BetterBedrockBlockEntities` folder into the `mods` folder of your instance. It must look like this:

   ```
   mods/BetterBedrockBlockEntities/BetterBedrockBlockEntities.dll
   mods/BetterBedrockBlockEntities/manifest.json
   mods/BetterBedrockBlockEntities/resource_packs/BetterBedrockBlockEntities/...
   ```

3. Start the game. The bundled resource pack is loaded automatically; there is nothing to activate.

## Commands

| Command        | What it does                                                     |
| -------------- | ---------------------------------------------------------------- |
| `/bbbe status` | Shows how many block entities are baked and what they cost per frame |
| `/bbbe off`    | Back to vanilla rendering, for comparing                         |
| `/bbbe on`     | Turns it on again                                                |
| `/bbbe shade terrain` | Moving lids, bells, pots and heads are shaded like terrain |
| `/bbbe shade vanilla` | The game draws them, which makes them brighter while they move |

## Configuration

`mods/BetterBedrockBlockEntities/config/config.json`, read when the game starts:

| Option               | Default | Meaning                                                                               |
| -------------------- | ------- | ------------------------------------------------------------------------------------- |
| `enabled`            | `true`  | The same switch as `/bbbe on` and `/bbbe off`                                         |
| `chests`             | `true`  | Normal, trapped and copper chests                                                     |
| `enderChests`        | `true`  | Ender chests                                                                          |
| `shulkerBoxes`       | `true`  | Shulker boxes                                                                         |
| `beds`               | `true`  | Beds                                                                                  |
| `bells`              | `true`  | Bells                                                                                 |
| `heads`              | `true`  | Heads and skulls of all kinds                                                         |
| `signs`              | `true`  | Signs and hanging signs; text is still drawn by the game                              |
| `decoratedPots`      | `true`  | Decorated pots                                                                        |
| `banners`            | `true`  | Banners                                                                               |
| `copperGolemStatues` | `true`  | Copper golem statues                                                                  |
| `pistons`            | `true`  | Pistons and sticky pistons at rest                                                    |
| `terrainShade`       | `true`  | The same switch as `/bbbe shade terrain` and `/bbbe shade vanilla`                    |
| `animations`         | `true`  | `false` keeps lids shut and saves the mesh rebuilds when containers open and close    |
| `skipIdleTicks`      | `true`  | Skips most client-side updates of baked block entities, which only move lids and such |
| `rebuildsPerTick`    | `16`    | Limit on sub-chunks rebuilt per game tick, except for containers that open or close   |

## Known limits

- After placing thousands of containers at once, for example with `/fill`, they appear when the terrain around them is
  meshed, which can take a few seconds.
- A lid starts to move, and a second chest joins the first, once the terrain around it is rebuilt. The more containers
  share a 16x16x16 area, the longer that takes.
- Baked banners do not wave. Set `banners` to `false` if you would rather have them move.
- If more than 64 lids, bells and heads move at once, the game draws the rest with its own, brighter lighting.
- A piston returns to the terrain a fifth of a second after it stops. One that moves over and over stays out for a
  second, so fast running machines cost what they do in vanilla.
- Things that move cannot be part of the terrain mesh. They are drawn one by one with the materials and light of terrain.
- Baked containers use terrain lighting, so their shading differs slightly from the vanilla model.

## Build

Needs Visual Studio 2022 with the C++ workload, [LLVM](https://github.com/llvm/llvm-project/releases) (`clang-cl`) and
[xmake](https://xmake.io).

```powershell
xmake f -y -p windows -a x64 -m release
xmake
```

The first run compiles LeviLamina itself, which takes a while. Two things can stop it:

- `Filename too long`: run `xmake g --pkg_cachedir=C:\xc` and `git config --global core.longpaths true` once.
- `The paging file is too small`: too many compilers at once for the memory. Install the packages with fewer jobs first:

  ```powershell
  xmake f -y --require=n -p windows -a x64 -m release
  xmake require -y -j3
  ```

The mod ends up in `bin/BetterBedrockBlockEntities`. The tests need no game:

```powershell
xmake build core-tests
xmake run core-tests
```

### How it works

- `src/core/Model` holds the chest and shulker box models and maps their faces to the vanilla textures.
- `src/core/BakeRegistry` decides what is baked. The two renderers swap when the game puts the new mesh on screen, so a
  container is never drawn twice, and if anything fails the vanilla renderer simply keeps drawing it.
- `src/render/Subject` knows the block types: their textures, their models and when they move.
- `src/render/Renderer` hooks the chunk mesher, the block entity dispatcher and the camera's block entity queues, from
  which it removes containers at rest.
- `src/render/ModelWatch` takes part in the game's own drawing: it notes where the game puts the first sign of every
  kind, so that all others can be built exactly there, and hides the board when only the text is left to draw.
- `src/render/MovingParts` draws what moves with the light and the material of terrain.
- `src/core/Banner` and `src/render/BannerArt` mix the patterns of a banner from the images of the active resource packs
  and cut the cloth into pieces of one color.
- `src/render/Emitter` lets the game tessellate a box and replaces its texture coordinates.
- `resource_packs` adds the vanilla container textures to the terrain atlas by path, so texture packs keep working.

## License

[CC0-1.0](LICENSE)
