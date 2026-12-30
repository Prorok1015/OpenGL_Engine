# Ввод: клавиши, мышь, геймпад

Игра спрашивает не клавишу, а **действие**: `Jump`, `Fire`. Какие клавиши за ним стоят, записано в файле проекта, и игрок может их поменять.

## Действия и клавиши

Действия лежат в `res/input/actions.desc`. Имя файла указано в `project.snkproj`, поле `input_actions`; в новом проекте он уже есть.

```json
{
	"__type" : "input_actions_desc",
	"__version" : 1,
	"actions" : [
		{ "name" : "Jump", "bindings" : [ { "key" : "SPACE" }, { "gamepad" : "A" } ] },
		{ "name" : "MoveLeft", "bindings" : [ { "key" : "A" }, { "key" : "LEFT" }, { "axis" : "LeftX-", "threshold" : 0.3 } ] },
		{ "name" : "Fire", "bindings" : [ { "mouse" : "LEFT" } ] }
	]
}
```

| Поле | Что писать |
|---|---|
| `key` | место клавиши на американской раскладке: `A`, `SPACE`, `ESCAPE`, `F5`, `LEFT_SHIFT`, цифры `K_1`. На русской раскладке это та же клавиша |
| `mouse` | `LEFT`, `RIGHT`, `MIDDLE` |
| `gamepad` | кнопка: `A`, `LB`, `DPAD_UP` |
| `axis` | стик или курок в одну сторону: `LeftX-`, `RightY+`, `LeftTrigger`; `threshold` — с какого отклонения считать нажатым |

Окно **View > Input Actions** показывает действия и их клавиши. Правка файла видна сразу, модуль пересобирать не нужно.

Полный список имён — в заголовках SDK `snk/core_input/inp_keyboard_event.hpp` и `inp_gamepad.hpp`.

## Прочитать в игре

В `systems` мира должны быть `inp::update_input_state` и за ней `inp::update_actions`. В новом проекте они есть.

```cpp
#include <snk/input/inp_action_state.h>

void player_system(const inp::action_state& actions, const inp::input_state& input)
{
	if (actions.pressed("Jump")) egLOG_INFO("game", "jump");
	if (actions.held("MoveLeft")) { /* каждый кадр, пока держат */ }
	if (actions.pressed("Fire")) egLOG_INFO("game", "fire at {} {}", input.mouse_pos.x, input.mouse_pos.y);
}
```

- `pressed` и `released` верны один кадр, `held` — всё время, пока держат.
- В системе фазы `fixed_update` берите `const inp::fixed_action_state&`: шагов за кадр может быть ноль или несколько, и так нажатие увидит ровно один.
- Курсор — `input.mouse_pos`, в пикселях от левого верхнего угла. Сдвиг за кадр — `mouse_dir`: доля половины вида (в игре — окна), а не
  пиксели; плюс по `x` — мышь ушла влево, плюс по `y` — вверх. Колесо — `scroll`.
- Действия читает первый мир уровня, в котором есть `inp::update_actions`. Второму миру они достанутся, только если назвать их в его `input_stack`.

## Переназначить клавишу

Экран «Управление» меняет клавиши через `gs::player_bindings`. Возьмите его в `register_content`: `data.require<gs::player_bindings>()`.

```cpp
const inp::rebind_result done = bindings.rebind("Jump", 0, pressed, false);
if (done.ok()) egLOG_INFO("game", "new key, saved: {}", bindings.saved());
else if (done.status == inp::rebind_status::conflict) egLOG_INFO("game", "{} has that key", done.conflict_with);
```

Второй аргумент — какую из привязок действия заменить. Последний разрешает занять чужую клавишу: тогда её услышат оба действия.

Нажатую клавишу находят, сравнив ввод с прошлым кадром; кнопку или направление стика геймпада — тем же сравнением,
готовой функцией `inp::pressed_pad_binding(before, now)`:

```cpp
std::optional<inp::action_binding> just_pressed(const inp::input_state& now, const inp::input_state& before)
{
	if (const auto pad = inp::pressed_pad_binding(before, now)) return pad;
	for (std::size_t i = 0; i < now.keyboard.size(); ++i) {
		if (now.keyboard[i] && !before.keyboard[i]) return inp::action_binding{ static_cast<inp::KEYBOARD_BUTTONS>(i) };
	}
	for (std::size_t i = 0; i < now.mouse.size(); ++i) {
		if (now.mouse[i] && !before.mouse[i]) return inp::action_binding{ static_cast<inp::MOUSE_BUTTONS>(i) };
	}
	return std::nullopt;
}
```

- Пока ждёте клавишу, не выполняйте другие действия: ту же клавишу услышат и они.
- Изменение сразу записывается в [папку игрока](saves.md#где-лежат-файлы). В редакторе оно тоже остаётся после Stop.
- `reset("Jump")` возвращает клавиши проекта, `reset_all()` — все сразу.
- `bindings.map()` пуст, пока файл действий не загрузился. В `register_content` его ещё нет.

## Мышь в интерфейсе

Интерфейс — отдельный мир, который показан поверх игры. Готовый пример — `projects/sandbox`, уровень `levels/ui_scene.desc`. Чтобы кнопка услышала щелчок:

1. у узла, который показывает мир интерфейса (`world_display_desc`), есть компонент `display_input_desc`;
2. в `systems` мира интерфейса есть `inp::update_input_state`, `scn::ui_pointer` и `scn::ui_layout`;
3. у кнопки есть `ui_capture_desc`. У готовой `engine://ui/button.prefab.desc` он уже есть.

```cpp
#include <snk/scene/ui/scn_ui_pointer.h>

void hud_system(entt::registry& world, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	for (const auto& event : events.events()) {
		const scn::ui_pointer_event& pointer = event.payload;
		if (pointer.kind != scn::ui_pointer_kind::click || !world.valid(pointer.element)) continue;
		const auto* name = world.try_get<scn::name_component>(pointer.element);
		if (name && name->name == "save_button") egLOG_INFO("game", "the save button is clicked");
	}
}
```

```cpp
layer.systems().register_system<&hud_system>("game::hud", { .phase = ecs::phase::post_update, .before = { "scn::ui_layout" } });
```

Щелчок по кнопке до игры под ней не доходит: `Fire` не сработает.

## Клавиатура и открытое меню

**После щелчка по кнопке игра не слышит клавиш.** Готовая кнопка берёт фокус, а с ним и всю клавиатуру. Фокус снимают `Escape` и щелчок мимо. Если это не нужно, поставьте `focusable` в `false` у `ui_capture_desc` своей кнопки.

**Пока открыто меню, игра под ним не должна двигаться.** Выключите ввод её мира. Система мира интерфейса берёт `inp::input_stack_control&` (`snk/input/inp_input_stack.h`):

```cpp
input.set_world_active("3d_scene", false); // меню открыто
input.set_world_active("3d_scene", true);  // меню закрыто
```

`3d_scene` — имя мира в файле уровня. Мир интерфейса при этом слышит и мышь, и клавиши. Время игры так не останавливается.

## Геймпад

Нужна версия 0.5. Движок опрашивает первый подключённый геймпад (раскладка Xbox) каждый кадр; подключить и отключить его
можно на ходу. Стики и кнопки лежат в `inp::input_state` мира, до которого доходят клавиши:

```cpp
const auto& pad = reg.ctx().get<inp::input_state>().gamepad;
const float right = pad.axes[static_cast<std::size_t>(core::inp::GAMEPAD_AXIS_IDS::LEFT_X)];   // -1..1
const bool jump = pad.buttons[static_cast<std::size_t>(core::inp::GAMEPAD_BUTTONS::A)];
```

Курки идут от 0 до 1. Отклонение меньше мёртвой зоны проекта (`deadzone` в настройках действий) читается как 0 по каждой
оси отдельно, а остальное приходит как есть, без пересчёта: сразу за зоной значение равно её размеру. Y вниз положительный. Без устройства, без фокуса окна и пока печатают в панели редактора всё равно нулю, `connected` — `false`.
Запись ввода сохраняет и геймпад; пока стик держат и двигают, она растёт с каждым кадром.

Действия (`inp::action_state`) срабатывают от привязок `gamepad` и `axis` так же, как от клавиш: слой, объявивший
действие, забирает его кнопку или направление оси, `block_below` и фокус на всю клавиатуру забирают весь геймпад, а
удерживаемое под меню после его закрытия не даёт нажатия, пока не отпущено. Ось считается нажатой от `press_threshold`
(или `threshold` привязки), а отпущенной ниже этого уровня минус 0.1, чтобы стик у границы не дребезжал. Если порог мал, стик
отпускается только внутри мёртвой зоны. Порог берите не выше 0,95: не каждый стик доходит до 1.

Подсказки на экране сами с клавиатуры на геймпад не переключаются, меню геймпадом не листаются.

## Обзор мышью: захват курсора

Нужна версия 0.5. Мир, который крутит камеру мышью, пишет в свой контекст:

```cpp
reg.ctx().insert_or_assign(inp::cursor_request{ true });
```

Щелчок, которым курсор берётся снова, игре не достаётся; щелчок по кнопке интерфейса курсор не берёт. Под модальным
окном и пока редактируют поле ввода курсор свободен. Курсор прячется и не выходит из окна, шаг мыши читается из `mouse_dir`; интерфейс под курсором не нажимается. Движок
отпускает курсор в Pause, по Stop, при потере фокуса и по Escape — после этого щелчок по игре берёт его снова. Откройте
меню — напишите `false`, закройте — снова `true`. Держит ли движок курсор сейчас, видно в поле `held` той же записи.

Интерфейс с `ui_capture` на весь экран (сплошная подложка HUD) не даст вернуть курсор щелчком: весь щелчок достаётся ему.
Оставляйте `ui_capture` только на кнопках и панелях.

## Чего пока нельзя

Это требует правки движка:

- подсказки клавиатура/геймпад и навигация по интерфейсу с геймпада.

## Если не работает

| Что видно | Что проверить |
|---|---|
| Действие молчит | есть ли `inp::update_actions` в `systems` мира; нет ли другого мира с ней раньше в уровне |
| Молчит после щелчка по кнопке | фокус: нажмите `Escape` |
| Молчит в редакторе | щёлкните по Game View: ввод идёт в игру, пока она в фокусе |
| Клавиша в файле не принята | строка в Problems с именем действия |
| Ошибка бывает не всегда | [запишите ввод](record-input.md) и повторите |
