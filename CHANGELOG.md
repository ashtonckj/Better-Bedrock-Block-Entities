# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2027-01-02

First release, for Minecraft Bedrock 1.26.60 with the LeviLamina 26.60 client.

### Added

- These are drawn as part of the terrain while they are at rest:
  - Chests, trapped chests, copper chests, ender chests and shulker boxes
  - Beds, bells, decorated pots and all heads and skulls
  - Signs and hanging signs
  - Banners with their patterns; baked ones do not wave
  - Copper golem statues in all poses and oxidation stages
  - Pistons and sticky pistons, pulled in or stretched out; moving ones are left to the game or to OptiPiston
- Lids, bells, pots and heads that move keep the shade of the terrain
- Block entities at rest skip most of their client-side updates
- `/bbbe on`, `/bbbe off` and `/bbbe status`
- `/bbbe config` switches every kind of block on or off in the game
