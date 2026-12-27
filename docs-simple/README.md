# monolith documentation

monolith is a map designer for 3D levels: you fly through a level, point at something, and type what should change; Claude Code makes the change in the map's plain-text file. You can also edit and paint the map yourself, and export it as plain C for your own raylib + R3D game.

These are the short pages: what each feature does and how to use it. Each page ends with a link to its full reference in [`docs/`](../docs/), which has every detail.

## Start here

1. [Getting started](getting-started.md): install, build, open a map, send your first request.
2. [User guide](user-guide.md): moving around, selecting, sending requests and following them, the panels and settings.

## Making levels

- [Editor tools](editor-tools.md): change the map yourself in edit mode (move, turn, add boxes, lights and models), and the extra ways of pointing at things in a request (snips, sketches, volumes).
- [Painting](painting.md): paint on walls, floors and models in draw mode.
- [Map format](map-format.md): the `.map` file and the `MAP.md` design brief, statement by statement.
- [Movable objects](movable-objects.md): doors, gates and other parts your game turns about a hinge.
- [Variations](variations.md): other looks of the same level (winter, night), switched while the game runs.
- [Model library](model-library.md): finding a model in the catalog, adding it to a map, licences.

## Using a level in your game

- [Map code](map-code.md): give a map movement and effects with a C file of its own.
- [Export](export.md): turn a map into a C program you can build and change, and load compiled maps from your own code.

## Reference

- [Other AI models](ai-programs.md): requests on OpenRouter, DeepSeek, OpenAI and others instead of Claude.
- [Command line](command-line.md): the flags you'll use most, and the settings file.
- [Troubleshooting](troubleshooting.md): when something doesn't build, start, render or answer.
- [How it works](how-it-works.md): the parts of monolith on one page.
- [Glossary](glossary.md): the terms these pages use.

Building and setting up: [README](../README.md). Rules for changing monolith: [CONTRIBUTING.md](../CONTRIBUTING.md).
