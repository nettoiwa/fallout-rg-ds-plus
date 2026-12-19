# Fallout для Anbernic RG DS

Ура! Моя любимая игра теперь на моей любимой консоли.

Порт основан на [Fallout Community Edition](https://github.com/alexbatalov/fallout1-ce) и адаптирован для двух экранов и сенсорного управления RG DS. Исходный код изменён для этой адаптации. Условия распространения приведены в [лицензии](fallout-1ce/LICENSE.md).

## Скриншоты

![Верхний и нижний экраны RG DS](screenshots/dual-screen.png)

![Fallout на консоли RG DS](screenshots/rgds-photo.jpg)

## Установка через PortMaster

1. Установите PortMaster на консоль и скачайте этот репозиторий через Code → Download ZIP.
2. Скопируйте содержимое папки `portmaster` в папку `ports` на карте памяти. Должны получиться `ports/Fallout 1.sh` и `ports/fallout1/fallout-ce`.
3. Из установленной собственной копии Fallout скопируйте `master.dat`, `critter.dat` и папку `data` в `ports/fallout1/`. Игровые данные приобретаются отдельно.
4. Обновите список игр и запустите Fallout 1 из раздела Ports. Скрипт приводит имена файлов к нижнему регистру при необходимости.

## Управление

Нижний экран сенсорный. Касайтесь объектов и кнопок, удерживайте касание для контекстных действий.

| Кнопка | Действие |
| --- | --- |
| Start / Select | Меню / Escape |
| A | Атака |
| B | Закончить ход |
| X | Сканер движения |
| Y | Завершить бой |
| Крестовина вверх / вниз | Персонаж / инвентарь |
| Крестовина влево / вправо | Навыки / Pip-Boy |
| L1 / R1 | Правая / левая кнопка мыши |
| L2 / R2 | Сменить активный предмет / режим предмета |
| L3 / R3 | Центрировать камеру / настройки |
| Стики | Прокрутка карты |
| Hotkey + L1 / L2 | Быстрая загрузка / загрузка |
| Hotkey + R1 / R2 | Быстрое сохранение / сохранение |

---

# Fallout for Anbernic RG DS

Hooray! My favorite game is now on my favorite console.

This port is based on [Fallout Community Edition](https://github.com/alexbatalov/fallout1-ce) and adapted for the RG DS dual screens and touch controls. The source code has been modified for this adaptation. See the [license](fallout-1ce/LICENSE.md) for distribution terms.

## Screenshots

![Upper and lower RG DS screens](screenshots/dual-screen.png)

![Fallout running on the RG DS](screenshots/rgds-photo.jpg)

## Installation with PortMaster

1. Install PortMaster on your console and download this repository using Code → Download ZIP.
2. Copy the contents of the portmaster folder into the ports folder on your memory card. The resulting paths should include ports/Fallout 1.sh and ports/fallout1/fallout-ce.
3. Copy master.dat, critter.dat, and the data folder from your own installed copy of Fallout into ports/fallout1/. The game data must be acquired separately.
4. Refresh the game list and launch Fallout 1 from Ports. The launch script converts filenames to lowercase when necessary.

## Controls

The lower screen supports touch. Tap objects and buttons, and hold to access contextual actions.

| Button | Action |
| --- | --- |
| Start / Select | Menu / Escape |
| A | Attack |
| B | End turn |
| X | Motion scanner |
| Y | End combat |
| D-pad up / down | Character / inventory |
| D-pad left / right | Skills / Pip-Boy |
| L1 / R1 | Right / left mouse button |
| L2 / R2 | Switch active item / item mode |
| L3 / R3 | Center camera / options |
| Analog sticks | Scroll map |
| Hotkey + L1 / L2 | Quick load / load |
| Hotkey + R1 / R2 | Quick save / save |
