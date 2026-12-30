# Префабы

Префаб — сохранённое поддерево узлов (`*.prefab.desc`). Уровень хранит не копию, а ссылку на файл и отличия своего экземпляра. Правка префаба доходит до всех экземпляров.

## Создать

- **Из узла уровня.** Scene Hierarchy, правая кнопка по узлу, **Create Prefab from Node...**: имя и папка (по умолчанию `prefabs`). Узел становится экземпляром нового префаба. Дети узла уходят в префаб, положение узла остаётся у экземпляра.
- **Пустой.** Asset Browser, правая кнопка по пустому месту, **New Prefab...**.

Экземпляр на уровне: перетащите файл из Asset Browser во вьюпорт.

## Редактировать префаб

Двойной щелчок по файлу или кнопка **Edit Prefab** в Inspector экземпляра. Слева дерево узлов, **Apply** записывает файл, **Revert** отменяет несохранённое. Правая кнопка по узлу даёт **Add shape**.

## Вложить префаб в префаб

Соберите на уровне родительский узел, перетащите под него экземпляры нужных префабов и сделайте из родителя **Create Prefab from Node...**. Новый файл ссылается на вложенные: правка вложенного префаба видна и в нём. В окне редактора префаба перетаскиванием вложить нельзя.

## Вариант

Правая кнопка по файлу префаба, **Create Variant**. Вариант — файл с `"__parent"`: берёт всё у родителя и хранит только свои отличия.

## Отличия экземпляра

Разверните экземпляр в Scene Hierarchy, выберите узел внутри. Inspector пишет «part of …: edits are saved as overrides»: всё, что вы меняете, сохраняется в уровне, а не в префабе.

- **Reset to base** под изменённым блоком возвращает значение префаба.
- Выберите сам экземпляр: раздел **Overrides** перечисляет отличия. **Revert All** убирает их, **Apply All to Prefab** переносит в файл префаба. Перенос меняет все экземпляры, отменить его нельзя, история отмены уровня очищается.

## Создать из кода модуля

`scn::spawn_prefab` строит префаб в мире игры, `scn::despawn` убирает его в конце фазы. Добавьте в `code/src` файл `spawn.h`:

```cpp
#pragma once
#include <snk/common/eng_transform_3d.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <entt/entt.hpp>
#include <string>

namespace game {

struct crates_spawned {};

// Three crates in a row, once per run of the world.
inline void spawn_crates(entt::registry& reg)
{
	if (reg.ctx().contains<crates_spawned>()) return;
	reg.ctx().emplace<crates_spawned>();

	const res::tag crate{ std::string{ "res://prefabs/Crate.prefab.desc" } };
	for (int i = 0; i < 3; ++i) {
		eng::transform3d at;
		at.set_pos({ -1.5f + 1.5f * i, 0.5f, -3.0f });
		const entt::entity spawned = scn::spawn_prefab(reg, crate, at);
		if (spawned == entt::null) egLOG_ERROR("shop", "the crate prefab did not spawn");
	}
}

}
```

В `code/src/game_module.cpp` подключите его (`#include "spawn.h"`) и в `register_content` допишите:

```cpp
data.require<gs::module_context>().package_asset("res://prefabs/Crate.prefab.desc");
layer.systems().register_system<&game::spawn_crates>("game::spawn_crates");
```

`package_asset` нужен для префаба, который называет только код: упаковка видит ссылки в данных, а не в коде. Затем впишите `"game::spawn_crates"` в `"systems"` мира в файле уровня, соберите (**Build > Build Game**) и нажмите Play.

- `spawn_prefab` возвращает `entt::null` и пишет в лог, если префаб не загрузился.
- Ещё не загруженный префаб грузится на месте и останавливает кадр. Для тяжёлого загрузите заранее и передайте `res::res_handle<scn::prefab_desc>`.
- Созданное кодом пропадает при остановке Play, в файл уровня не попадает.
