Snake - OpenGL Engine editor and SDK

Requirements: Windows 10 (1903 or later) or 11, x64, a GPU with OpenGL 4.5+ drivers. The Microsoft C++ runtime
is included (bin/), nothing else needs to be installed.

Run from this folder:
    bin\editor.exe --project projects\sandbox

The editor reads config\editor.cfg next to bin\ by itself, from any working directory; pass
--config <file> to use another configuration.

Keep the folders side by side: the config refers to the engine's base resources as
../res_core/ and to the editor's own icons and templates as ../data/, relative to the
config file. projects\sandbox is the test project; open another one with --project <folder>.
Keep your own projects outside this folder: they would be deleted with this version of the editor.
File > New Project proposes Documents\Snake Projects, then the folder of the last project you made.
Logs are written to .cache\logs\ in the project folder, without a project to %LOCALAPPDATA%\Snake\logs\.

Help > Documentation opens the user guide (in Russian). It is data\help, plain HTML without scripts: open
data\help\index.html in any browser, or start with data\help\guides\first-project.html.

The SDK (include/, lib/, lib/cmake/snake_sdk) builds game modules: the editor finds it next to
itself. find_package(snake_sdk) gives snk::engine (snk_engine.dll, the editor and game.dll) and
snk::engine_static (one executable, Shipping). The Debug engine is a separate archive
(Snake-<version>-windows-x64-debug.zip): unpack it over this folder.

docs\desc-types.md lists what a level, a prefab or a data document may hold: every component and document type
of the engine with its fields.

Compiler: Visual Studio 2022 17.14 or newer (MSVC toolset 14.44, _MSC_VER 1944, or newer). The
engine is built with MSVC 14.44; a game module must be built with the same MSVC or a newer one and
with the DLL runtime (/MD). find_package(snake_sdk) refuses an older MSVC or a static runtime, and
the editor refuses to load a module built with an older MSVC than the engine's. The project
template's DebugGame configuration (/Od, /MD) links the Release engine; a Debug (/MDd) build
needs the Debug archive above.
