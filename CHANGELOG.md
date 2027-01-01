# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Closed chests, trapped chests, copper chests, ender chests and shulker boxes are drawn as part of the terrain mesh
- Beds, bells and all heads
- Banners with their patterns; baked ones do not wave
- Copper golem statues in all poses and oxidation stages
- Pistons and sticky pistons at rest, pulled in or stretched out; moving ones are left to the game or to OptiPiston
- Lids, bells, pots and heads that move are shaded like terrain, with the materials of Vibrant Visuals, so they do not
  light up any more; `/bbbe shade vanilla` goes back to the look of the game
- Signs and hanging signs of all kinds of wood, and decorated pots with their designs
- `/bbbe on`, `/bbbe off` and `/bbbe status`
- `/bbbe status` shows the time spent on block entities per frame

### Changed

- Block entities at rest are neither collected nor queued for drawing any more
- Baked block entities at rest skip most of their client-side updates, and so do all pistons at rest, seen or not
- New containers are baked as they appear instead of when they are first drawn, which shortens the lag after `/fill`
- `/bbbe off` returns to vanilla a few chunks at a time instead of all at once

### Fixed

- Bells hung three pixels too high, and signs were a little too large and too high
- Bells swung towards the side they were hit from and jumped back at the end
- Signs, hanging signs and heads stayed vanilla if `/fill` gave them a direction that does not exist
- The turn of a head and the designs of a pot could stay wrong if they arrived after the block
- Z-fighting on the sides of shulker boxes
- Brief z-fighting when a container is placed, opened or closed
- Two latches for a moment when a single chest becomes a double chest
