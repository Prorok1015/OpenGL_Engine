# The project's game code

`code/src/game_module.cpp` is the game module (what Play runs), `code/src/game_editor.cpp` the editor module (panels and
inspectors, never shipped). Build both with Build > Build Game.

## What is in the start scene

`res/levels/main.desc` has a camera ("Game Camera"), a light, a sky ("Sky"), a floor ("Floor") and a cube ("Spinner") above it with the material
`res/materials/cube.mat.desc`; the cube's shadow falls on the floor. The sky lights the scene with its own colours (its `ambient`), so shadows are bluish. The light shines along its `direction` field, taken in the node's space (turning the node or its parents turns the light), and only a
material with `LIGHTS_ENABLED` in `defines` is lit. The cube is drawn before the module is
built; after Build > Build Game, Play turns it. To start your own scene, delete the cube (keep a camera, or Play shows
nothing) and add your nodes in the Hierarchy, or give "Spinner" your own mesh.

Three more nodes show what else a scene can have:

- **"Sparks"** on the cube is an effect of the engine (`+ New Entity > Effects` adds more). Play runs it; while you edit, an
  effect runs only when its node, or one above it, is selected. Its settings are in the Inspector.
- **"Unlit Ball"** has the cube's colour in `res/materials/ball.mat.desc`, whose parent is the engine's unlit material: no
  light and no shadow changes it, which is what a lamp or a marker wants.
- **"Metal Ball"** has `res/materials/metal_ball.mat.desc`, whose parent is the engine's metal / rough material. Open it and
  try `metallic` (0 is plastic, 1 is metal) and `roughness` (0 is a mirror, 1 is dull). What the ball mirrors is the sky:
  the strength is the sky's `reflection`. It does not mirror the cube or the floor.

The project adds light as light adds up: `default_pipeline` of `project.snkproj` is the engine's linear one, and `bloom` lets
what is brighter than white glow. Both are in View > Project Settings ("Linear light", Bloom).

## A component and its system

The node "Spinner" of `res/levels/main.desc` carries `game.spin_desc`. The module assembles it into `game::spin`, and the
system `game::spin`, listed in the world's `systems`, turns the node while Play runs. Select the node to edit its speed.

To add a type of your own, follow `spin` in `game_module.cpp`:

1. the struct the world holds and the desc a file holds;
2. `register_component_desc` and `register_desc_spawner`;
3. `catalog().add` and `components().add`, so Play's snapshot and the runtime inspection see it;
4. `register_system`, and the system's name in the `systems` of a world;
5. optionally an inspector in `game_editor.cpp` (without one the editor draws the desc's fields itself).

## Game config as a data document

`code/src/game_module.cpp` declares `game_config` (player speed, goal) and marks it as a data document with
`layer.descs().register_document<game_config>("game.config")`. `res/config/game.desc` is a file of that type.

- **Edit it:** build the game (Build > Build Game), then double click `config/game.desc` in the Asset Browser. The
  inspector shows the fields; save with Ctrl+S. More documents of the type: right click a folder > Create Document...
- **Read it:** the system `game::read_config` (`game_config_reader`, holding the layer's resource system it was given at
  registration) asks for `game_config` by the tag every frame (a hit of the cache while the file is unchanged) and keeps the
  value in `game_config_state`. List `game::read_config` in the `systems` of a world in `res/levels/main.desc` to run it.
  To use the value, take `game_config_state&` as a parameter of another system of that world: the world creates it in its
  registry the first time a system asks (`ecs_invoker.hpp`, `extract`), and the reader fills it each frame.
- **Play sees a change after the save,** not while it is edited: a save makes the next request load the file again, so the
  value changes within a frame or two and the library is not rebuilt.
- **More fields:** add them to `game_config` (the names in `BOOST_DESCRIBE_CLASS`) and rebuild the library once; a file that
  lacks a field gets its default.
