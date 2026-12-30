# Свои данные игры

Настройки, каталог предметов, таблицы баланса — это desc-файлы (`res://.../*.desc`) с типом, который объявляет модуль игры. Редактор строит для них поля сам, код читает их как обычные структуры.

Самый простой пример уже есть в новом проекте: `game_config` в `code/src/game_module.cpp` и файл `res/config/game.desc`. Ниже — каталог предметов и магазин, который на него ссылается.

## Типы

Файл `code/src/items.h`:

```cpp
#pragma once
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/ecs/ecs_system.h>
#include <snk/resource/res_system.h>
#include <set>
#include <string>
#include <vector>

namespace game {

enum class rarity { common, rare, epic };
BOOST_DESCRIBE_ENUM(rarity, common, rare, epic)

struct item_entry {
	std::string id;
	std::string title;
	int price = 10;
	rarity kind = rarity::common;
	res::tag icon;
};
BOOST_DESCRIBE_STRUCT(item_entry, (), (id, title, price, kind, icon))

class item_catalog final : public desc::schema_desc<item_catalog>
{
public:
	static constexpr std::string_view __type = "game.item_catalog";
	using base_type = desc::desc_base;

	std::vector<item_entry> items;

	const item_entry* find(std::string_view id) const
	{
		for (const item_entry& item : items) {
			if (item.id == id) return &item;
		}
		return nullptr;
	}

	BOOST_DESCRIBE_CLASS(item_catalog, (), (items), (), ())
};

class shop_config final : public desc::schema_desc<shop_config>
{
public:
	static constexpr std::string_view __type = "game.shop";
	using base_type = desc::desc_base;

	res::res_handle<item_catalog> catalog;
	std::vector<std::string> for_sale;
	int start_money = 100;

	BOOST_DESCRIBE_CLASS(shop_config, (), (catalog, for_sale, start_money), (), ())
};

}

template<> inline constexpr auto desc::field_attrs<game::item_entry> = desc::attrs(
	desc::f("price").range(0, 100000).tooltip("Price in coins"),
	desc::f("kind").ref("game.rarity"),
	desc::f("icon").filter(".png"));

template<> inline constexpr auto desc::field_attrs<game::item_catalog> = desc::attrs(
	desc::f("items").ref("game.item_entry"));

template<> inline constexpr auto desc::field_attrs<game::shop_config> = desc::attrs(
	desc::f("catalog").kind(desc::field_kind::desc_ref).ref("game.item_catalog").reference_only(),
	desc::f("start_money").range(0, 1000000));

namespace game {

// What data alone cannot say: ids are unique, and a shop sells only items of its catalog.
inline void check_shop(const shop_config& shop, const item_catalog& catalog)
{
	std::set<std::string_view> ids;
	for (const item_entry& item : catalog.items) {
		if (item.id.empty()) egLOG_ERROR("shop", "catalog: an item '{}' has no id", item.title);
		else if (!ids.insert(item.id).second) egLOG_ERROR("shop", "catalog: two items have the id '{}'", item.id);
	}
	for (const std::string& id : shop.for_sale) {
		if (!catalog.find(id)) egLOG_ERROR("shop", "shop: '{}' is not in the catalog", id);
	}
}

class shop_reader final : public ecs::system_interface
{
public:
	explicit shop_reader(res::resource_system& resources) : m_resources(resources) {}

	void run()
	{
		m_shop = m_resources.require<shop_config>(res::tag{ std::string{ "res://config/shop.desc" } });
		const std::shared_ptr<shop_config> shop = m_shop.get();
		if (!shop) return;
		const std::shared_ptr<item_catalog> catalog = shop->catalog.get();
		if (!catalog || (shop == m_checked_shop && catalog == m_checked_catalog)) return;
		m_checked_shop = shop;
		m_checked_catalog = catalog;
		check_shop(*shop, *catalog);
		for (const std::string& id : shop->for_sale) {
			if (const item_entry* item = catalog->find(id)) egLOG_INFO("shop", "for sale: {} for {}", item->title, item->price);
		}
	}

private:
	res::resource_system& m_resources;
	res::res_handle<shop_config> m_shop;
	std::shared_ptr<shop_config> m_checked_shop;
	std::shared_ptr<item_catalog> m_checked_catalog;
};

}
```

Что здесь что:

- `BOOST_DESCRIBE_*` перечисляет поля; без этого редактор и файл их не видят.
- `field_attrs` добавляет то, чего из C++ не видно: границы и подсказку для поля ввода, расширения для выбора файла, имя типа для списка структур, перечисления и ссылки.
- Ссылка на другой документ — `res::res_handle<T>` с `kind(desc_ref)`. Ссылка на картинку или любой файл — `res::tag`.

## Регистрация

В `game_module.cpp`: `#include "items.h"`, в `register_content`:

```cpp
layer.descs().schemas().add_enum(desc::make_enum_schema<game::rarity>("game.rarity"));
layer.descs().register_schema(desc::schema_generator<game::item_entry>::make("game.item_entry", 1, desc::schema_kind::structure));
layer.descs().register_document<game::item_catalog>("game.item_catalog");
layer.descs().register_document<game::shop_config>("game.shop");
data.require<gs::module_context>().package_asset("res://config/shop.desc");
layer.systems().register_system<&game::shop_reader::run, game::shop_reader>(
	std::string{ "game::shop" }, {}, std::ref(layer.resources()));
```

Порядок важен: перечисление и структуру списка регистрируют до документа. Иначе в логе будет «not marked as a document», и тип не появится в списке.

`package_asset` называет файл, о котором знает только код. Файлы, на которые он ссылается (здесь каталог), упаковка находит сама.

Соберите модуль: **Build > Build Game**.

## Создать и заполнить

1. Asset Browser, откройте папку, правая кнопка по пустому месту, **Create Document...**: тип `game.item_catalog`, имя `catalog`.
2. Двойной щелчок по файлу. **+ Add** добавляет предмет, `^` `v` `x` двигают и удаляют. Поле «(not set)» берёт значение по умолчанию, **Set** задаёт своё. **Save** (Ctrl+S) записывает.
3. Так же создайте `game.shop` с именем `shop`: поле Catalog выбирается кнопкой `...`.

Файл можно писать и руками:

```json
{
    "__type" : "game.shop",
    "__version" : 1,
    "catalog" : "res://config/catalog.desc",
    "for_sale" : [ "sword", "apple" ]
}
```

Внизу Asset Browser видно, кто ссылается на выбранный файл («Used by»).

## Читать в коде

`m_resources.require<T>(res::tag)` возвращает handle; `get()` пуст, пока файл не загружен. Держите handle в системе и спрашивайте каждый кадр: после сохранения в редакторе придёт новое значение без пересборки. Пример — `shop_reader` выше. Впишите `"game::shop"` в `"systems"` мира в файле уровня и нажмите Play: в Console появятся «for sale: …».

## Ошибки в данных

| Что не так | Что будет |
|---|---|
| ссылка на файл, которого нет | предупреждение в Problems |
| неизвестное значение перечисления | красная строка в окне документа и предупреждение в Console; читается значение по умолчанию |
| число вне `range` из файла | предупреждение в Problems с путём к полю; читается как есть |
| одинаковые id, неизвестный id в списке | проверка модуля (`register_validator`), ниже |

### Проверка модуля

То, что схема выразить не может, проверяет функция модуля. Её регистрируют рядом с типом:

```cpp
layer.descs().register_validator<game::shop_config>([](const game::shop_config& shop, desc::validation_report& report) {
	const std::shared_ptr<game::item_catalog> catalog = shop.catalog.get();
	if (!catalog) return report.error("/catalog", "no catalog");
	for (std::size_t i = 0; i < shop.for_sale.size(); ++i) {
		if (!catalog->find(shop.for_sale[i])) report.error("/for_sale/" + std::to_string(i), "not in the catalog");
	}
});
```

- Документы, на которые ссылается проверяемый, к вызову уже загружены; картинки и другие ассеты — не обязательно, их готовность не проверяйте. Функция только читает: она идёт в фоновом потоке и не ждёт ни загрузок, ни главного потока.
- Регистрируется только для документа (`register_document`). Во время Play и упаковки редактор проверки не начинает и досчитывает после.
- Строки видны в Problems (источник `data`), двойной клик ведёт к полю.
- Упаковка запускает те же проверки (и отказывает на документе модуля, который не загружается). Ошибка (`report.error`) останавливает её с кодом 4, предупреждение остаётся в `report.md`.
- Исключение из проверки — тоже ошибка, с именем типа.
- Прервать зациклившуюся проверку нельзя: редактор напишет в Problems, что она идёт дольше 10 с, а перезагрузка модуля и выход будут ждать её конца.
