# Сохранения и настройки игрока

У игры есть две вещи, которые живут дольше запуска: **сохранения** (прогресс) и **настройки** (громкость, скорость мыши). Для обеих движок сам пишет файлы, держит копию и переживает обрыв записи. Что внутри сохранения, решает игра.

Примеры ниже — части одной игры, собранной из шаблона нового проекта.

## Что класть в сохранение

Только то, что нельзя вычислить заново: уровень, монеты, инвентарь. Ассеты называйте тегом (`res://...`). Сущности и указатели сохранять нельзя: в следующем запуске они другие.

Переводите прогресс в текст обычными функциями, без движка. Тогда их легко [проверить тестом](#тесты-кода-игры).

```cpp
// rules.h
namespace game
{
	struct progress
	{
		int level = 1;
		int coins = 0;

		bool operator==(const progress&) const = default;
	};

	inline constexpr std::uint32_t k_progress_version = 2;

	std::string write_progress(const progress& from);
	std::optional<progress> read_progress(std::string_view text, std::uint32_t version);
}
```

```cpp
// rules.cpp
#include <boost/json.hpp>

std::string game::write_progress(const progress& from)
{
	return json::serialize(json::object{ { "level", from.level }, { "coins", from.coins } });
}

std::optional<game::progress> game::read_progress(std::string_view text, std::uint32_t version)
{
	if (version == 0 || version > k_progress_version) return std::nullopt;
	try {
		const json::value saved = json::parse(text);
		progress out;
		out.level = saved.at("level").to_number<int>();
		// Version 1 had no coins.
		if (version >= 2) out.coins = saved.at("coins").to_number<int>();
		return out;
	} catch (const std::exception&) {
		return std::nullopt;
	}
}
```

Здесь `json` — это `namespace json = boost::json;`. Boost.JSON уже есть в SDK.

## Сохранить и загрузить

`gs::saves` работает с диском в фоне. Вызов сразу возвращает билет, а результат вы спрашиваете каждый кадр. Кадр при этом не ждёт.

```cpp
#include <snk/game/gs_saves.h>

class progress_system final : public ecs::system_interface
{
public:
	explicit progress_system(gs::saves& saves) : m_saves(saves) {}
	~progress_system() override { m_saves.drop(m_loading); m_saves.drop(m_saving); }

	void run(game::progress& now, const inp::action_state& keys)
	{
		// Not in the constructor: see below.
		const bool asked = !std::exchange(m_started, true) || keys.pressed("Load");
		if (asked && !m_loading.valid()) m_loading = m_saves.load("slot1");
		if (keys.pressed("Save") && !m_saving.valid()) save(now);
		finish_saving();
		finish_loading(now);
	}

private:
	void save(const game::progress& now)
	{
		const std::string text = game::write_progress(now);
		m_saving = m_saves.save("slot1", text.data(), text.size(), game::k_progress_version);
	}

	void finish_saving()
	{
		gs::save_outcome done;
		if (!m_saves.poll_save(m_saving, done)) return;
		m_saving = {};
		if (done.status == gs::save_state::ok) egLOG_INFO("game", "saved");
		else egLOG_ERROR("game", "not saved: {}", done.error);
	}

	void finish_loading(game::progress& now)
	{
		gs::load_outcome done;
		if (!m_saves.poll_load(m_loading, done)) return;
		const gs::save_ticket ticket = std::exchange(m_loading, {});
		if (done.status == gs::load_state::missing) {
			egLOG_INFO("game", "no save yet: a new game");
			return;
		}
		std::string text(done.size, '\0');
		text.resize(m_saves.take_loaded(ticket, text.data(), text.size()));
		const auto saved = game::read_progress(text, done.format_version);
		if (!saved) {
			egLOG_ERROR("game", "the save cannot be used: {}", done.error);
			return;
		}
		if (done.used_backup != 0) egLOG_WARN("game", "the last save is damaged, the one before it is loaded");
		now = *saved;
	}

	gs::saves& m_saves;
	gs::save_ticket m_loading;
	gs::save_ticket m_saving;
	bool m_started = false;
};
```

Систему заводят в `register_content` модуля и дописывают в `systems` мира:

```cpp
layer.systems().register_system<&progress_system::run, progress_system>(
	"game::progress", {}, std::ref(data.require<gs::saves>()));
```

Действия `Save` и `Load` добавьте в [файл действий](input.md#действия-и-клавиши).

**Не вызывайте `load` и `save` в конструкторе системы.** В редакторе Play сначала создаёт системы, а потом открывает пустую папку игрока и сбрасывает все билеты. Билет из конструктора ответа не дождётся, и в логе об этом ничего не будет. В готовой игре такой код работает, поэтому ошибку легко не заметить. Просите загрузку в первом вызове системы, как в примере.

`game::progress` мир создаёт сам, когда его впервые просит система. Другие системы мира берут его так же, параметром.

- Имя слота: строчные латинские буквы, цифры, пробел, `_`, `-`, `.` и `/` (`profiles/anna/slot1`).
- Пишите «сохранено» только после `ok`: до этого файла может не быть.
- Сохранение — до 64 МБ, незабранных билетов — до 64 сразу.
- Одинаковый слот пишется строго по порядку вызовов.

### Чем кончилась загрузка

| `status` | Что произошло | Что сделать |
|---|---|---|
| `ok` | файл целый | загрузить |
| `ok_from_backup` | файл пропал или испорчен, взято предыдущее сохранение | загрузить и сказать игроку |
| `missing` | сохранения нет | новая игра |
| `corrupt` | целого файла нет; испорченный отложен рядом как `.corrupt` | сказать игроку, предложить новую игру |
| `unsupported_version` | файл записала более новая версия движка | не трогать; если `backup_readable`, предложить `load_backup` |
| `io_error`, `refused` | диск не читается или имя слота не годится | показать `error` |

## Обрыв во время записи

Свет погас, игра упала — на диске останется либо старое сохранение, либо новое, но не половина. Новый файл сначала пишется рядом и только целиком занимает место старого, а старый становится `.sav.bak`.

Проверить свою игру просто: закройте её, испортите несколько байт в `.sav` и запустите снова. Должно загрузиться предыдущее сохранение.

## Версии сохранений

Последний аргумент `save` — ваш номер формата. Он вернётся в `format_version` при загрузке.

- Добавили или поменяли поле — увеличьте `k_progress_version` и научите `read_progress` читать старый номер.
- Номер больше вашего значит, что сохранение от более новой игры. Не загружайте его и не пишите поверх: движок об этом номере ничего не знает и запись не остановит.
- Не меняйте смысл старого номера после выпуска. Положите по одному сохранению каждой версии в тесты.

## Настройки игрока

Настройку объявляют один раз, в `register_content`:

```cpp
auto& settings = data.require<gs::game_settings>();
const gs::setting_float speed = settings.declare_float("mouse_speed", 1.f,
	{ .label = "Mouse speed", .min = 0.1, .max = 3.0, .step = 0.1 });
```

Дальше её читают и меняют из игры:

```cpp
const float now = speed.get();
settings.set(speed, now + 0.5f);
settings.save();
```

- Есть `declare_bool`, `declare_int`, `declare_float` и `declare_text`. Число само прижимается к границам.
- Без `save()` значение запишется при обычном выходе, но пропадёт, если игра упадёт.
- Меню может пройти по всем настройкам: `count()` и `describe()`.
- Громкость движок объявляет сам: [Звук в игре](sound.md#громкость). Клавиши хранятся отдельно: [Ввод](input.md#переназначить-клавишу).

## Где лежат файлы

Папка игрока упакованной игры: `%LOCALAPPDATA%\<имя проекта>` на Windows, `~/.local/share/<имя проекта>` на Linux.

| Файл | Что это |
|---|---|
| `saves/slot1.sav`, `.sav.bak` | последнее и предыдущее сохранение |
| `saves/slot1.sav.corrupt` | испорченный файл, отложенный движком |
| `settings/user_settings.json` | настройки |
| `settings/input_bindings/` | клавиши игрока |

В редакторе каждый Play начинается с пустой папки игрока: сохранения прошлого запуска не видны. Загрузку внутри одного Play он проверит, а загрузку после перезапуска проверяйте в [упакованной игре](package-game.md).

## Тесты кода игры

Правила игры можно проверять без редактора и окна: отдельной программой, которая берёт ваши функции из `code/src`.

`code/tests/rules_tests.cpp`:

```cpp
#include "rules.h"
#include <entt/entity/registry.hpp>
#include <iostream>

namespace
{
	int failed = 0;

	void check(bool holds, const char* what)
	{
		if (holds) return;
		++failed;
		std::cerr << "FAILED: " << what << '\n';
	}
}

int main()
{
	const game::progress seen{ .level = 3, .coins = 40 };
	check(game::read_progress(game::write_progress(seen), game::k_progress_version) == seen, "a save comes back as it was");
	check(game::read_progress(R"({"level":2})", 1) == game::progress{ .level = 2 }, "version 1 had no coins");
	check(!game::read_progress("{", 2), "half a save is refused");

	entt::registry world;
	world.emplace<game::coin>(world.create(), 5);
	world.emplace<game::coin>(world.create(), 7);
	check(game::take_coins(world) == 12, "every coin is counted");
	return failed == 0 ? 0 : 1;
}
```

Мир — это обычный `entt::registry`, поэтому функции, которые принимают его, проверяются так же. `coin` и `take_coins` — тоже из `rules.h` и `rules.cpp`:

```cpp
// rules.h, внутри namespace game: struct coin { int worth = 1; };  int take_coins(entt::registry& world);
int game::take_coins(entt::registry& world)
{
	int sum = 0;
	for (const auto [entity, found] : world.view<const coin>().each()) sum += found.worth;
	world.clear<coin>();
	return sum;
}
```

В конец `code/CMakeLists.txt`:

```cmake
option(GAME_TESTS "Build the tests of the game's code" OFF)
if(GAME_TESTS)
	enable_testing()
	add_executable(rules_tests tests/rules_tests.cpp src/rules.cpp)
	target_include_directories(rules_tests PRIVATE src)
	snk_utf8_sources(rules_tests)
	target_link_libraries(rules_tests PRIVATE snk::engine snk::engine_api)
	if(MSVC AND TARGET snk::thirdparty_boost_json)
		target_link_libraries(rules_tests PRIVATE snk::thirdparty_boost_json)
	endif()
	add_test(NAME rules COMMAND rules_tests)
endif()
```

Каждый новый `.cpp` игры надо назвать и в двух строках `add_library` выше: `game` и `game_objects`.

Собрать и запустить, из папки `code`:

```bash
export SNAKE_SDK_DIR=<папка редактора>/lib/cmake/snake_sdk
cmake --preset debuggame -DGAME_TESTS=ON
cmake --build --preset debuggame
ctest --test-dir ../build/debuggame --output-on-failure
```

На Windows запускайте из **x64 Native Tools Command Prompt**, переменную задаёт `set SNAKE_SDK_DIR=...`, а папку `bin` редактора добавьте в `PATH`: там лежит `snk_engine.dll`.

Держите в системах движка как можно меньше: прочитать ввод, вызвать правило, показать итог. Целую игру проверяет [запись ввода](record-input.md): её можно повторить из командной строки.
