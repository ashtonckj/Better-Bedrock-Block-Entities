# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Closed chests, trapped chests, copper chests, ender chests and shulker boxes are drawn as part of the terrain mesh
- Beds, bells and skeleton, wither skeleton, zombie and creeper heads
- `/bbbe on`, `/bbbe off` and `/bbbe status`
- `/bbbe status` shows the time spent on block entities per frame

### Changed

- Block entities at rest are neither collected nor queued for drawing any more
- Shut chests skip most of their client-side updates
- New containers are baked as they appear instead of when they are first drawn, which shortens the lag after `/fill`

### Fixed

- Z-fighting on the sides of shulker boxes
- Brief z-fighting when a container is placed, opened or closed
- Two latches for a moment when a single chest becomes a double chest
