# Sandbox

The engine's test project: levels for the tests and CI, and examples of game code in `code/` (one game module, built with
Build > Build Game).

## The generator level (`res/levels/generator.desc`)

How a game asks a slow service for a picture and shows what came of it: waiting, the picture, a refusal, another try.
Build the module, open the level and press Play. The first picture is asked for at once; "Отказ" makes the service refuse.

The service is a test one: `sandbox::draw_test_picture` draws a pattern on this machine, without a network. To use a real one,
pass another `sandbox::picture_generator` to `register_generator_system` in `code/src/ui_scene_module.cpp`:

- it gets the request and gives RGBA8 pixels; it runs on a worker, so it touches neither the registry nor the engine;
- it checks `task.throw_if_stopped()` between its waits: Stop of Play waits until it returns;
- it reports `task.set_progress()`;
- an exception is the refusal, its text is shown to the player.

The rest stays as it is. The picture goes with Play (`gs::module_context::register_pixels`), and nothing is written to the
project or to the player's profile.

## 1000 cards with their own pictures (`res/levels/ui_scene_own_pictures.desc`)

The UI scene again, but every card has a 512 x 512 picture of its own (`code/src/card_pictures.cpp`), made when the card first comes
into view. It shows what a collection of that size takes: build the module, open the level, press Play, open View > Metrics and
scroll the list to its end. `ui_scene.desc` is the same list with 12 small shared pictures. The number of cards is `count` of the
node `cards`.

## The debug draw level (`res/levels/debug_draw.desc`)

What `scn::debug_draw` (`<snk/scene/scn_debug_draw.h>`) shows: the grid of a field, a walker on its round, an arrow of where it goes
and a label with its cell. The level holds a camera and nothing else; `code/src/field_debug.cpp` draws the rest every frame. Build the
module, open the level and press Play. Pause keeps the last picture; `Debug draw` in the toolbar of the viewport switches it off in
every view.

## The sound level (`res/levels/sound_check.desc`)

A tune (`sounds/tune.ogg`, music, decoded while it plays) and a blip every second (`sounds/blip.wav`, an effect, from memory). It
needs no module: open the level and press Play, there is nothing to see. As a game, where the sound also goes while the window has
no focus:

    game --project projects/sandbox --set game/start_level res://levels/sound_check.desc

All sounds of this project are computed by `tools/audio/make_sound_check.py` and hold nothing of anyone else: they have the licence of
the engine.

## The save level of code (`res/levels/save_check.desc`)

A number in a slot of `gs::saves` (`code/src/save_check.cpp`): Space adds one and saves it, the log says what was loaded and whether a
save was kept. The check of the browser build (`tools/web/check_saves.js`) plays it; the level shows nothing.

## The sound level of code (`res/levels/sound_desk.desc`)

What a game does with sound from its code (`code/src/sound_desk.cpp`): Space plays an effect, M changes the music with a crossfade, S
fades it out, Up and Down move the player's music volume, which is kept. Build the module, open the level and press Play. The guide is
`docs/guides/sound.md`.
