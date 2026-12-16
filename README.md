# SkyrimRenderOptimizations

Самостоятельный плагин SKSE для Skyrim Special Edition **1.5.97 x64** на Windows. Требует SKSE64, Address Library для 1.5.97 и D3D11. Работает без SkyEngine, сетевого сервера и SkyTrace.

Плагин ускоряет обновление и загрузку палитр костей, переиспользует совпадающие данные динамических мешей и константы освещения, кеширует позиции шейдеров в таблицах игры и предвыбирает данные следующих проходов. Правила видимости теней NPC, HUD и сетевые актёры остаются в SkyEngine.

## Установка

1. При переходе со сборки SkyEngine со встроенным экспериментом обновите клиент. Отключите NpcRenderProbe. Эти модули могут занимать одни и те же участки кода.
2. Установите каталог `SKSE` из пакета в корень отдельного мода MO2. Итоговый путь внутри Data — `SKSE\Plugins\SkyrimRenderOptimizations.dll`. Папка `symbols` с PDB нужна только для профилирования и отладки.
3. После загрузки данных проверьте `SkyrimRenderOptimizations.log` в папке журналов SKSE. Строка `Palette cache installed` показывает стартовый режим. Чтобы отключить плагин, закройте игру и отключите мод в MO2.

Плагин проверяет версию, сигнатуры участков рендера и доступное место в трамплине. При конфликте на базовых участках хуки не устанавливаются. Если доступна только часть цепочки, выбирается `simd`. Вычисления SIMD проходят сверку с игрой при первом подходящем кадре. При расхождении обновление позы остаётся за игрой.

С версии 1.0.1 игра сама обновляет и привязывает буферы геометрии шейдеров `BSLightingShader` и `BSUtilityShader` (слот 2). Это устраняет потемнение травы, земли и камней с ENB. Достаточно заменить DLL и перезапустить игру. Параметры ENB и кеш травы менять не нужно.

## Сборка

Нужны Visual Studio 18 с инструментами C++ x64 и Windows SDK, CMake 3.25+, Git и vcpkg. Команды выполняются в PowerShell из корня проекта.

```powershell
$env:VCPKG_ROOT = 'C:\Programs\vcpkg'
cmake --preset vs18
cmake --build build/vs18 --config Release --parallel 5
ctest --test-dir build/vs18 -C Release --output-on-failure --no-tests=error
cmake --install build/vs18 --config Release --prefix build/package-vs18
```

Пресет использует `x64-windows-static` и устанавливает зависимости в `build/vcpkg_installed`. CMake сначала ищет пакет CommonLibSSE, в том числе в `build/deps/CommonLibSSE`. При его отсутствии загружает закреплённую ревизию CommonLibVR NG 15.6.0. Для готового SDK нужны те же настройки SE+AE, без VR, с Xbyak и статическим CRT. Совместимость плагина ограничена 1.5.97 даже при сборке с поддержкой AE в библиотеке.

В обычной сборке режим `constants` включается при совместимости всех участков. Нет CSV, именованных событий, перехвата Sleep и экспериментального пула геометрии. Выбор процессоров исходно оставлен Windows.

## Сравнение режимов

Пресет `diagnostics` включает `SRO_DIAGNOSTICS`. Для повторения замеров на проверенном Ryzen 7 7840HS использовались дополнительные настройки CPU. На другом ПК опустите оба параметра `-DSRO_CROWD_...`.

```powershell
cmake --preset diagnostics -DSRO_CROWD_CPU=8 -DSRO_CROWD_JOBS=ON
cmake --build build/diagnostics --config Release --parallel 5
ctest --test-dir build/diagnostics -C Release --output-on-failure --no-tests=error
cmake --install build/diagnostics --config Release --prefix build/package-diagnostics
```

Устанавливайте только одну сборку. Для совместимости с прежними замерами сохранены имена событий `Local\SkyEngine-Palette-...` и CSV `skyengine-palette-...`. Команда `.\tools\Set-PaletteCache.ps1 off` переключает на штатный путь при установленных хуках. Для чистого сравнения без хуков перезапустите игру с отключённым модом.

[Режимы, проверка и расшифровка CSV](PaletteCache.md).
