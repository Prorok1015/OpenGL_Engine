# Экраны игры: UI на примере карточной игры

Для разработчика, у которого есть только пакет движка. Здесь: меню, коллекция карт из данных, выбор, перетаскивание
в колоду, картинка, нарисованная кодом, и переход между экранами.

Готовые примеры лежат в пакете, в `projects/sandbox`: `res/levels/ui_scene.desc`, `res/ui/card.prefab.desc`,
`code/src/ui_scene.cpp`. Их удобно копировать. Общие заготовки (кнопка, панель, сетка, список, диалог) лежат в
`res_core/ui` и подключаются как `engine://ui/...`.

## Из чего состоит экран

Уровень из двух миров:

- **мир показа** — камера и узел с `world_display_desc` (`"world": "ui", "output": "screen"`), `display_fit_desc`
  (`"mode": "resize"`) и `display_input_desc`. Без последнего мышь до UI не дойдёт;
- **мир `ui`** — ортографическая камера с `"color_targets": ["memory://__ui"]` и конвейером
  `engine://pipelines/ui.pipeline.desc`, рядом узел с `ui_root_desc` (`"size": [1920, 1080]`). Всё на экране — его дети.

Системы мира `ui`, порядок важен:

```json
"systems": ["inp::update_input_state", "scn::ui_grid", "scn::ui_pointer", "cards::ui",
            "scn::ui_layout", "scn::depth_system", "scn::transform_system", "scn::update_camera_matrix_system"]
```

`cards::ui` — система вашего модуля: после сетки и указателя, до раскладки. Тогда всё, что она изменила, видно в этом же кадре.

## Якоря

Начало координат — левый верхний угол, `y` вниз. У элемента `ui_anchor_desc`: `min`/`max` — доли прямоугольника родителя,
`offset_min`/`offset_max` — добавка в единицах UI.

| Что нужно | `min` | `max` | `offset_min` | `offset_max` |
|---|---|---|---|---|
| кнопка 200×60 слева сверху | 0, 0 | 0, 0 | 24, 20 | 224, 80 |
| заголовок по центру | 0.5, 0 | 0.5, 0 | -400, 240 | 400, 340 |
| на весь экран | 0, 0 | 1, 1 | 0, 0 | 0, 0 |
| колонка 240 у правого края | 1, 0 | 1, 1 | -264, 104 | -24, -24 |

Кнопка из заготовки: узел с якорем и ссылкой, надпись меняется правкой вложенного узла.

```json
{ "__id": "3000000000000002", "name": "open_collection",
  "components": {
    "anchor": { "__type": "ui_anchor_desc", "__version": 1, "min": [0.5, 0], "max": [0.5, 0],
                "offset_min": [-160, 460], "offset_max": [160, 540] },
    "ref": "engine://ui/button.prefab.desc" },
  "overrides": [ { "target": ["00000000000000b1"], "component": "text", "path": "/text", "value": "Коллекция" } ] }
```

## Нажатия

Элемент слышит мышь, если на нём `ui_capture_desc`. События приходят системе модуля:

```cpp
layer.systems().register_system<&ui_system::update, ui_system>("cards::ui",
	{ .phase = ecs::phase::post_update, .after = { "scn::ui_grid" }, .before = { "scn::ui_layout" } },
	std::ref(layer.resources()), std::ref(context));

void ui_system::update(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	for (const auto& event : events.events()) {
		if (event.payload.kind == scn::ui_pointer_kind::click && reg.valid(event.payload.element)) {
			// кто нажат: имя узла (scn::name_component) или номер карты (scn::ui_item)
		}
	}
}
```

Здесь `context` — это `data.require<gs::module_context>()`. Наведение и нажатие красит сам `ui_style_desc`, код не нужен.

## Список и сетка из данных

Сетка — узел с `ui_grid_desc` (или заготовка `engine://ui/grid.prefab.desc`): `item_prefab`, `item_size`, `spacing`,
`count`, `columns` (1 — список, 0 — сколько влезет по ширине). Прокрутка колесом работает сама,
`scn::ui_scroll_to(reg, grid, index)` прокручивает из кода.

Элементы существуют только в Play и переиспользуются при прокрутке. Заполняйте элемент, когда ему достался новый номер:

```cpp
for (const auto [card, item] : reg.view<const scn::ui_item>().each()) {
	const auto [shown, added] = m_shown.try_emplace(card, item.index);
	if (!added && shown->second == item.index) continue;
	shown->second = item.index;
	show_card(reg, deck, card, item.index);
}
```

## Поле ввода

Нужна версия 0.5. Заготовка `engine://ui/input.prefab.desc` (`ui_text_input_desc`: `value`, `max_length`), система
`scn::ui_text_input` в `systems` мира после `scn::ui_grid` и до `scn::ui_layout`. Щелчок даёт полю фокус; пока он есть,
набранное идёт в `value`, а клавиши не доходят до действий игры. Щелчок ставит курсор, протяжка выделяет (для неё
у `ui_capture_desc` поля стоит `draggable`), Ctrl+C, Ctrl+X и Ctrl+V копируют, вырезают и вставляют; строка длиннее поля
сдвигается вслед за курсором (нужен `ui_clip_desc` на поле). События `scn::ui_text_event`: `changed`, `submitted`
(Enter), `cancelled` (Escape), `focus_gained`, `focus_lost`.

Shift+щелчок продлевает выделение. Ограничения: одна строка; в режиме Pause Escape снимает фокус, но `cancelled` не приходит; составные знаки (буква с отдельным ударением, эмодзи из нескольких частей) курсор проходит по
частям. Запись ввода (input recording) сохраняет набранное в полях, в том числе вставленное из буфера обмена: не
отдавайте запись, в которой вводили пароль.

## Прокрутка в две стороны и линии

Нужна версия 0.5. Пример целиком: `projects/sandbox/res/levels/ui_skills.desc` и `skill_tree_system` в
`code/src/ui_scene.cpp` (дерево навыков).

Область прокрутки — узел с `ui_anchor_desc`, `ui_clip_desc` и `ui_scroll_area_desc` (`content` — ширина и высота
содержимого). Дети ставятся якорями как обычно, а раскладка сдвигает их на `offset`. Колесо крутит по вертикали, с
Shift — по горизонтали, протяжка мышью — в обе стороны; короткое движение остаётся щелчком. Без `ui_clip_desc` дети
видны и за краем области. Из кода `scn::ui_scroll_area_to(reg, area, point)` ставит точку содержимого в середину.

Линия — узел с якорем и `ui_line_desc`: `points` (от левого верхнего угла узла), `width`, `color`. Мышь она не ловит.
Рисуется в порядке дерева, поэтому связи стоят в списке детей раньше узлов, которые соединяют.

Связь двух элементов считается из их `ui_rect`. Узел линии растянут на всю область (`min` 0, 0; `max` 1, 1). Система
стоит после `scn::ui_layout` и пересчитывает точки только когда раскладка изменилась:

```cpp
struct link_state { std::uint64_t layout = 0; };

void join(entt::registry& reg, entt::entity link, entt::entity from, entt::entity to)
{
	const glm::vec2 corner = reg.get<scn::ui_rect>(link).min;
	const auto middle = [&](entt::entity e) {
		const auto& rect = reg.get<scn::ui_rect>(e);
		return (rect.min + rect.max) * 0.5f - corner;
	};
	const std::vector<glm::vec2> ends{ middle(from), middle(to) };
	const auto same = [](glm::vec2 a, glm::vec2 b) { return glm::distance(a, b) < 0.01f; };
	if (!std::ranges::equal(reg.get<scn::ui_line>(link).points, ends, same)) {
		reg.patch<scn::ui_line>(link, [&](scn::ui_line& line) { line.points = ends; });
	}
}

// в системе: const auto* layout = reg.ctx().find<scn::ui_layout_state>();
// пока layout->generation равно запомненному в link_state, join не нужен
```

Что иметь в виду:

- якоря детей считаются от видимого прямоугольника области, а не от `content`;
- «раскладка изменилась» — это и каждый кадр прокрутки, поэтому связываемые элементы ищите один раз и храните: поиск по
  имени на каждую связь в каждом кадре остановит большое дерево;
- сетка `ui_grid` в полный рост внутри области создаёт все элементы сразу;
- в Edit связей, которые пишет код, не видно.

Заголовки: `snk/scene/ui/scn_ui_line.h`, `snk/scene/ui/scn_ui_layout.h`. Система регистрируется с
`.after = { "scn::ui_layout" }` и стоит в `systems` мира после неё.

## Данные и привязка

Список карт — файл `res/data/deck.desc` со своим типом:

```cpp
struct card_info { std::string name; int power = 0; int color = 0; };
BOOST_DESCRIBE_STRUCT(card_info, (), (name, power, color))

class deck_desc final : public desc::schema_desc<deck_desc>
{
public:
	static constexpr std::string_view __type = "cards.deck";
	using base_type = desc::desc_base;
	std::vector<cards::card_info> cards;
	BOOST_DESCRIBE_CLASS(deck_desc, (), (cards), (), ())
};

layer.descs().register_desc<deck_desc>("cards.deck");
```

`register_document` для типа с массивом структур сейчас не проходит (#2251), поэтому в инспекторе такой файл не правится.

Привязки «из коробки» нет: система сама пишет значения в компоненты и только тогда, когда они изменились.

```cpp
const entt::entity e = scn::find_node(reg, card, "name");
reg.patch<scn::text_component>(e, [&](scn::text_component& shown) { shown.text = info.name; });
```

Меняйте компоненты через `reg.patch` или `reg.replace`: так движок узнаёт об изменении.
Ресурс держите в поле системы (`res::res_handle`): отпущенный грузится заново каждый кадр.
Для переводимых надписей есть `text_key_desc` — см. [localization.md](localization.md).

Файл, который называет только код, не попадёт в собранную игру. Назовите его:
`context.package_asset("res://data/deck.desc"); context.package_asset("res://ui/");`

## Картинки

Из файла: импортируйте PNG в редакторе и укажите получившийся `.txm.desc` в `ui_image_desc.texture`.

### Картинка, нарисованная кодом во время игры

Пиксели RGBA8, `ширина * высота * 4` байт, верхняя строка первой. Пример из тестового проекта: кольца цвета карты.

```cpp
constexpr int k_art_side = 128;

// A portrait drawn by code: what a game would take from a generator or a server.
std::vector<std::uint8_t> draw_art(int index, int color)
{
	std::vector<std::uint8_t> rgba(k_art_side * k_art_side * 4);
	const std::uint8_t tint[6][3] = { {190,70,60}, {70,140,200}, {90,160,80}, {200,150,60}, {140,90,180}, {120,130,140} };
	std::size_t at = 0;
	for (int y = 0; y < k_art_side; ++y) {
		for (int x = 0; x < k_art_side; ++x) {
			const int dx = x - k_art_side / 2;
			const int dy = y - k_art_side / 2;
			const bool ring = (dx * dx + dy * dy) / (300 + index * 37 % 400) % 2 == 0;
			for (int channel = 0; channel < 3; ++channel) {
				rgba[at++] = static_cast<std::uint8_t>(tint[color % 6][channel] / (ring ? 1 : 2));
			}
			rgba[at++] = 255;
		}
	}
	return rgba;
}
```

Регистрация и показ на элементе с `ui_image` (`context` — `gs::module_context&`, только из главного потока, то есть из
системы, а не из задачи на воркере):

```cpp
const res::tag picture = context.register_pixels(std::format("art_{}", index), draw_art(index, info.color),
	{ k_art_side, k_art_side });
const entt::entity art = scn::find_node(reg, card, "art");
reg.patch<scn::ui_image>(art, [&](scn::ui_image& image) {
	image.texture = picture;
	image.color = glm::vec4{ 1.f }; // color умножается на картинку: белый показывает её как есть
});
```

- Пустой тег в ответ — регистрация не удалась, причина в журнале.
- Одно имя — одна картинка: называйте по месту («art_3»), а не по запросу. То же имя ещё раз заменяет картинку.
  Одновременно не больше 4096.
- Картинка уходит вместе с Play и при смене уровня.
- Готовый PNG или JPEG в памяти (например, скачанный) — `register_image`, он декодируется на воркерах;
  `image_ready` и `image_failed` говорят, что вышло.
- Долго рисовать в кадре нельзя: считайте пиксели в задаче (`context.run`), регистрируйте в системе. Так сделано в
  `projects/sandbox/code/src/generator.cpp`.

![Коллекция: сетка из данных и колода](images/ui-collection.jpg)

## Перетаскивание

Карте нужно `"draggable": true` в `ui_capture_desc`, месту, куда бросают, — любой `ui_capture_desc`. Приходят
`press`, `drag_start`, `drag_move`, затем `drop` или `drag_cancel`; в `target` — элемент под курсором.

Карту из сетки двигать нельзя: её место задаёт сетка. Поэтому за курсором идёт копия без `ui_capture`, чтобы не
загораживать цель:

```cpp
m_ghost = scn::spawn_prefab(reg, m_card, std::nullopt, layout);
reg.remove<scn::ui_capture>(m_ghost);

const glm::vec2 corner = reg.get<scn::ui_rect>(event.element).min + event.local - m_grabbed_at; // m_grabbed_at — local из press
reg.patch<scn::ui_anchor>(m_ghost, [corner](scn::ui_anchor& anchor) {
	const glm::vec2 size = anchor.offset_max - anchor.offset_min;
	anchor.offset_min = corner;
	anchor.offset_max = corner + size;
});
```

![Копия карты над местом в колоде](images/ui-drag.jpg)

## Смена экранов

Каждый экран — префаб (`res/ui/menu.prefab.desc`, `res/ui/collection.prefab.desc`). Первый стоит в уровне ребёнком
узла с `ui_root`, остальные создаёт код:

```cpp
scn::despawn(reg, scn::find_node(reg, layout, "menu"));
scn::spawn_prefab(reg, m_collection, std::nullopt, layout);
```

`m_collection` — `res::res_handle<scn::prefab_desc>`, взятый заранее: префаб, которого ещё нет в памяти, останавливает
кадр. Корень созданного префаба называется по файлу (`collection`).

## Окна разного размера

При `display_fit_desc` с `"mode": "resize"` единица UI растёт с высотой окна (1 пиксель при высоте 1080,
`reference_height`), а ширина раскладки равна ширине окна. Поэтому всё, что прижато к краю, держите якорями этого края;
сетка с `columns: 0` добавляет колонки сама.

Окно 1280×1024: колонок меньше, колода и кнопки на своих краях.

![Узкое окно](images/ui-narrow.jpg)

## Превью в редакторе

`View > Game view` показывает экран уровня без запуска. Окно Viewport его не показывает. Сетки в Edit пусты. Отдельный
префаб UI не виден: поставьте ссылку на него в уровень.

![Game view в режиме правки](images/ui-game-view.jpg)

Проверить игру: Play, для всего окна — F11.

## Проверка мышью без человека (Linux)

Редактор не умеет нажимать элементы UI по команде (#2252). Пока это делается на виртуальном экране X: нужны пакеты
`xvfb`, `xdotool`, `imagemagick`. Сценарий `check.sh` — меню, кнопка «Коллекция», карта в первое место колоды, снимок:

```sh
#!/bin/sh
"$PKG/bin/editor" --project "$PROJECT" --trust-project --game >editor.log 2>&1 &
editor=$!
sleep 15
xdotool mousemove 960 522 mousedown 1 sleep 0.3 mouseup 1
sleep 3
xdotool mousemove 120 330 mousedown 1 sleep 0.3 mousemove 900 380 sleep 0.3 mousemove 1760 340 sleep 0.3 mouseup 1
sleep 2
import -window root after.png
kill $editor
```

```sh
PKG=<пакет> PROJECT=<проект> xvfb-run -s "-screen 0 1920x1080x24" ./check.sh
```

- `--game` запускает Play на всё окно. Модуль игры соберите заранее; `--trust-project` разрешает его загрузить.
- Между `mousedown` и `mouseup` оставляйте паузу, как в сценарии: мгновенный щелчок не проверялся.
- Координаты — пиксели экрана. Сверху полоса редактора высотой 22 пикселя, поэтому точка UI `(x, y)` при окне
  1920×1080 — это `(x * k, 22 + y * k)`, где `k = (1080 - 22) / 1080`.
- Колесо — `xdotool click 5` (вниз) и `click 4`; другой размер окна — `xdotool search --name "Snake Editor" windowsize %@ 1280 720`.
- `sleep 15` взят с запасом: на медленной машине увеличьте. Ошибки смотрите в `editor.log`.

## Сборка

Из папки `code` проекта, созданного из шаблона (или `Build > Build Game` в редакторе):

```
SNAKE_SDK_DIR=<пакет>/lib/cmake/snake_sdk cmake --preset release
cmake --build --preset release
<пакет>/bin/editor --project <проект>
```

На Linux нужен компилятор той же основной версии, что у редактора, CMake и Ninja. Подробнее —
[build-game.md](build-game.md).

Файлы, созданные вручную, не имеют ID: редактор пишет `no .resource`. Их заводит
`editor --project <проект> --headless --trust-project --migrate`.

## Если не получилось

| Что видно | Причина |
|---|---|
| пусто на экране | нет `world_display_desc` в мире показа или системы `scn::ui_layout` в мире `ui` |
| кнопки не нажимаются | нет `display_input_desc`, `scn::ui_pointer` или `ui_capture_desc` |
| сетка пустая | `count` 0, нет `scn::ui_grid`, или это режим правки |
| один раз «нет системы `scn::ui_grid`», а она есть | сетка только что создана из кода (#2250) |

Что ещё не так, видно в окне Problems.
