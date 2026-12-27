# Glossary

The terms the short pages use, in alphabetical order.

### Barrier
An invisible wall: it stops the player like a box but is never drawn and casts no shadow. Spectator mode shows barriers as a red overlay (**O**). See [map format](map-format.md).
### Brief
A map's `MAP.md`: its style, scale, materials, lighting and rules for new content. Every request on the map is carried out in that style. See [map format](map-format.md).
### Bundle
The folder the editor writes for one request, `requests/<id>/`: your prompt, screenshots, the camera, what you pointed at, and later the result. See [how it works](how-it-works.md).
### Catalog
`library/library.db`, a database of free 3D models (links, licences, hashes, descriptions) you search by meaning. It holds no model files. See [model library](model-library.md).
### Compiled map
A map's text compiled to a binary `<name>.mapb` that games load without a parser. The `.map` text stays the source; compile again after editing. See [export](export.md).
### Coordinator
The one Claude Code session the editor opens in its own terminal. It takes requests from the queue and hands each to a helper agent. See [how it works](how-it-works.md).
### Draw mode
**B** in spectator mode: paint on boxes and models with a brush. Strokes are undoable and saved with **Ctrl+S**. See [painting](painting.md).
### Edit mode
**M** in spectator mode: move, turn, add, remove and duplicate objects yourself. Each edit is a small change to the map text, with undo, and no request is sent. See [editor tools](editor-tools.md).
### Entity id
The id of every box, model, light, barrier and shape in a loaded map: the line's `id n` (or a key from the line's text) plus the object's index on the line. It survives reloads. See [map format](map-format.md).
### Export
`monolith --export` writes a folder with your map (compiled), the scene runtime, a small viewer and build files, to build as plain C for Linux or Windows. See [export](export.md).
### Fog bank
A soft patch of mist with a place and a shape, written as a `fogbank` line; the air around it stays clear. See [map format](map-format.md).
### Group
A named set of objects in a map, started by a `group "name"` line. Requests, the HUD and the groups panel (**F6**) refer to things by group. See [map format](map-format.md).
### Group id
A number on a group line (`id 40 group "door"`) that game code finds the group by, so renaming never breaks it. See [movable objects](movable-objects.md).
### HUD
The text over the 3D view: the mode, the effects, what the crosshair points at, the selection, unsaved edits and the request list. **F1** hides it. See [user guide](user-guide.md).
### Hot reload
The editor watches the package's files and reloads the map when one changes; if the new version has errors, the old one stays loaded. See [map format](map-format.md).
### Import
A `.map` file can read other `.map` files (parts) in place of an `import "parts/x.map"` line, to split a big map. See [map format](map-format.md).
### Map package
A folder `maps/<name>/` holding the `.map` file, `MAP.md`, `ASSETS.md` and the map's shaders, models and textures, with relative paths so it can be copied or exported whole. See [map format](map-format.md).
### Movable
A line marked `movable`, or a group, that game code moves and turns at run time about its pivot. See [movable objects](movable-objects.md).
### Note
A `note "text" x y z` line: text for whoever edits the map, shown at that point only in the editor (**U**), never in the game. See [map format](map-format.md).
### Paint atlas
One PNG per material (`textures/paint/<material>.png`) that holds what you painted; each painted face or model part has its own rectangle of texels (texture pixels) in it. See [painting](painting.md).
### Pivot
The point an object or group turns about: a world point or a point of its own box, such as a door's hinge edge. See [movable objects](movable-objects.md).
### Reflection probe
A picture of its surroundings, written as a `probe` line. Shiny surfaces inside its box reflect it, also what is off the screen. See [map format](map-format.md).
### Request
A change you ask for in words: you point at a spot in spectator mode, type what you want and send it. The editor queues it, and Claude edits the map. See [user guide](user-guide.md).
### Shape
An untextured primitive written in the map: `cube`, `sphere`, `cylinder`, `cone`, `capsule` or `plane`; added with **I** in edit mode. See [editor tools](editor-tools.md#shapes).
### Sketch
Freehand lines, arrows and circles drawn over the frozen view in snip mode (**C**), sent with a request. See [editor tools](editor-tools.md).
### Snip
A rectangle dragged over the screen (**C**) to point at an area instead of an object. See [editor tools](editor-tools.md).
### Spectator mode
**Tab** from walk mode: a free camera for pointing, selecting, editing and sending requests. Press **Tab** again to walk. See [user guide](user-guide.md).
### Variation
Another look of the same map (winter, night), written in the same `.map` file and switched while the game runs, for the whole map, one group or one object. See [variations](variations.md).
### View-only build
The build on systems other than Linux (such as `monolith.exe` on Windows): it opens a map to look at, benchmark and debug, with no editing or requests. See [user guide](user-guide.md).
### Viewpoint
A named camera position in the map (`viewpoint "Name" …`). The arrow keys fly between them; `--view` and `--bench` use them. See [map format](map-format.md).
### Volume
A box marked in world space (**V**) to point at a space, such as a room behind a wall; sent with requests, never saved into the map. See [editor tools](editor-tools.md).
### Walk mode
The editor starts here: you walk the map from its spawn point as a player would; barriers are not shown. See [user guide](user-guide.md).

Full reference: [docs/glossary.md](../docs/glossary.md)
