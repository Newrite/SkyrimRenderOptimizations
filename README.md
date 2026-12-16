# SkyrimRenderOptimizations

Самостоятельный плагин SKSE для Skyrim Special Edition **1.5.97 x64** на Windows. Требует SKSE64, Address Library для 1.5.97 и D3D11. Работает без SkyEngine, сетевого сервера и SkyTrace.

Плагин ускоряет обновление и загрузку палитр костей, переиспользует совпадающие данные динамических мешей и константы освещения, кеширует позиции шейдеров в таблицах игры и предвыбирает данные следующих проходов. Правила видимости теней NPC, HUD и сетевые актёры остаются в SkyEngine.

## Установка

1. При переходе со сборки SkyEngine со встроенным экспериментом обновите клиент. Отключите NpcRenderProbe. Эти модули могут занимать одни и те же участки кода.
2. Установите каталог `SKSE` из пакета в корень отдельного мода MO2. Итоговый путь внутри Data — `SKSE\Plugins\SkyrimRenderOptimizations.dll`. Папка `symbols` с PDB нужна только для профилирования и отладки.
3. После загрузки данных найдите в `SkyrimRenderOptimizations.log` строку `Render hooks PID … preset …`. Она показывает пресет и отдельные установленные перехваты. Для полного отключения закройте игру и отключите мод в MO2.

## Совместимость 1.0.2

Общее условие установки — известный вызов `Main::Draw` у Skyrim SE 1.5.97 и место в трамплине. Плагин проверяет код после загрузки модов. При неизвестной сигнатуре пропускает конкретный путь и зависимые от него операции.

| В журнале SRO | Что проверять |
|---|---|
| `palettes` | Путь загрузки матриц. Для повторного использования нужны immediate context и поддержка диапазонов констант D3D11.1. |
| `poseCandidate` | Разрешение на сверку SIMD с игрой. Успех подтверждает отдельное сообщение `Palette SIMD enabled after … verified poses`. При расхождении остаётся исходный расчёт. |
| `mesh` | Повтор динамических вершин требует исходного аллокатора и известной последовательности загрузки. |
| `shaderLookup`, `reservedForSCO` | Локальный поиск или резерв для Skyrim CPU Optimizations. Активность чужого кеша проверяйте в его собственном журнале. |
| `lightingMaterial`, `utilityMaterial`, `passHints` | Материалы освещения, материалы вспомогательного прохода и предвыборка проверяются отдельно. |

С **Skyrim CPU Optimizations 1.0.1** оставьте стандартное имя `SkyrimCPUOptimizations.dll` и исходные настройки. При наличии этого модуля SRO уступает ему поиск шейдеров при любом порядке загрузки, даже с выключенным `ShaderLookupCache`. В этом случае поиск остаётся штатным. При активных `DynamicVBFrameCache` и `NiTransformMulSSE` SRO пропускает собственное повторное использование вершин и подмену расчёта позы. Загрузка палитр, материалы и предвыборка остаются доступны. При изменении INI или набора DLL полностью перезапускайте Skyrim.

Не объединяйте с Crowd Engine 2.3.1 или локальной сборкой CrowdEngine-SkyRP без отдельной проверки. Они затрагивают тот же путь костных матриц и загрузки палитр. Порядок модов в MO2 сам по себе не доказывает совместимость.

С версии 1.0.1 игра сама обновляет и привязывает буферы геометрии шейдеров `BSLightingShader` и `BSUtilityShader` (слот 2). Это устраняет потемнение травы, земли и камней с ENB. Достаточно заменить DLL и перезапустить игру. Параметры ENB и кеш травы менять не нужно.

## Сборка

Нужны Visual Studio 18 с инструментами C++ x64 и Windows SDK, CMake 3.25+, Git и vcpkg. Команды выполняются в PowerShell из корня проекта.

```powershell
$env:VCPKG_ROOT = 'C:\Programs\vcpkg'
cmake --preset vs18 -DSRO_DIAGNOSTICS=OFF -DSRO_CROWD_CPU:STRING= -DSRO_CROWD_JOBS=OFF
cmake --build build/vs18 --config Release --parallel 5
ctest --test-dir build/vs18 -C Release --output-on-failure --no-tests=error
cmake --install build/vs18 --config Release --prefix build/package-vs18
```

Пресет использует `x64-windows-static` и устанавливает зависимости в `build/vcpkg_installed`. CMake сначала ищет пакет CommonLibSSE, в том числе в `build/deps/CommonLibSSE`. При его отсутствии загружает закреплённую ревизию CommonLibVR NG 15.6.0. Для готового SDK нужны те же настройки SE+AE, без VR, с Xbyak и статическим CRT. Совместимость плагина ограничена 1.5.97 даже при сборке с поддержкой AE в библиотеке.

В обычной сборке пресет `constants` использует доступные пути. В ней нет CSV, именованных событий, аудита поиска шейдеров, перехвата Sleep и экспериментального пула геометрии. Выбор процессоров остаётся за Windows. При повторном использовании каталога сборки проверяйте сохранённые значения CMake.

## Сравнение режимов

Пресет `diagnostics` включает `SRO_DIAGNOSTICS`. Для сравнения кешей сохраняйте те же настройки процессоров, что у обычной сборки.

```powershell
cmake --preset diagnostics -DSRO_CROWD_CPU:STRING= -DSRO_CROWD_JOBS=OFF
cmake --build build/diagnostics --config Release --parallel 5
ctest --test-dir build/diagnostics -C Release --output-on-failure --no-tests=error
cmake --install build/diagnostics --config Release --prefix build/package-diagnostics
```

Устанавливайте только одну сборку. Для совместимости с прежними замерами сохранены имена событий `Local\SkyEngine-Palette-...` и CSV `skyengine-palette-...`. Команда `.\tools\Set-PaletteCache.ps1 off` переключает на штатный путь при установленных хуках. Для чистого сравнения без хуков перезапустите игру с отключённым модом.

[Режимы, проверка и расшифровка CSV](PaletteCache.md).
