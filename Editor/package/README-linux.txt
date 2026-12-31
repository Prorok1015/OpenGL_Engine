Snake - OpenGL Engine editor and SDK

Requirements: Linux x64 with the glibc and libstdc++ of Ubuntu 24.04 or newer, OpenGL 4.5+ drivers. Without a GPU
Mesa's software renderer is enough (libgl1-mesa-dri), and with --headless no display is needed.

Run from this folder:
    bin/editor --project projects/sandbox

The editor reads config/editor.cfg next to bin/ by itself, from any working directory; pass
--config <file> to use another configuration.

Keep the folders side by side: the config refers to the engine's base resources as
../res_core/ and to the editor's own icons and templates as ../data/, relative to the
config file. projects/sandbox is the test project; open another one with --project <folder>.
Keep your own projects outside this folder: they would be deleted with this version of the editor.
File > New Project proposes ~/Snake Projects, then the folder of the last project you made.
Logs are written to .cache/logs/ in the project folder, without a project to ~/.local/state/snake/logs/
(or $XDG_STATE_HOME/snake/logs/).

Help > Documentation opens the user guide (in Russian). It is data/help, plain HTML without scripts: start with
data/help/guides/first-project.html; data/help/guides/linux.html is about work on Linux, also on a machine without a
display.

The SDK (include/, lib/, lib/cmake/snake_sdk) builds game modules: the editor finds it next to
itself. find_package(snake_sdk) gives snk::engine (libsnk_engine.so, the editor and the game module) and
snk::engine_static (one executable, Shipping).

docs/desc-types.md lists what a level, a prefab or a data document may hold: every component and document type
of the engine with its fields.

Compiler: GCC 13. The editor refuses to load a module built with another major version of GCC or with Clang.
COMMIT names the commit this package is built from.
