# IMAX B8+ (HobbyKing ECO8 150W 7A 8S) — прошивка 2.02 с функцией блока питания

Здесь лежат готовые файлы прошивки для зарядника **IMAX B8+** (аппаратная архитектура atmega32/200W,
цель сборки `HobbyKing-ECO8-150W-7A-8S`), собираемые автоматически через GitHub Actions
(`.github/workflows/atmega.yml`) из ветки `power-supply-2.02` (база — 2.02, коммит `3afe8f4`).

- `cheali-charger-HobbyKing-ECO8-150W-7A-8S_2.02-e10.3.12-<дата>_atmega32.hex` — прошивка (avrdude)
- `cheali-charger-HobbyKing-ECO8-150W-7A-8S_2.02-e10.3.12-<дата>_atmega32.bin` — бинарный образ
- `cheali-charger-HobbyKing-ECO8-150W-7A-8S_2.02-e10.3.12-<дата>_atmega32.eep` — EEPROM
- `sha1sums.txt` — контрольные суммы SHA1

Версия EEPROM осталась прежней — `e10.3.12` (настройки/калибровки совместимы с 2.01/2.02).

## Что добавлено в этой сборке

### 1. Новый режим «power supply» (блок питания с регулировкой напряжения)

- В меню «edit battery» появился новый тип батареи **`PSup`** (PowerSupply).
  Для него задаются:
  - **`Vcutoff`** — выходное напряжение, шаг SMART, в пределах 0.5 В … `MAX_CHARGE_V − 3 В`
    (для ECO8 это до 33.3 В; ниже верхнего предела, т.к. у `Monitor` порог `Vset + 3 В`);
    по умолчанию 5.0 В;
  - **`Ic`** — ограничение выходного тока, от 1 мА до `MAX_CHARGE_I` (для ECO8 — 7 А);
  - **`Tlim`** — лимит времени работы (как у обычного заряда).
- В меню программ для этого типа доступны **`power supply`** и **`edit battery`**.
- При запуске программы «power supply» режим работает как **CC/CV**:
  - **стабилизация напряжения** — программный PI-регулятор, выполняется в прерывании АЦП
    (`PowerSupplyStrategy::adcUpdate()`, вызов из `AnalogInputsADC.cpp` архитектуры 200W при измерении
    `Vout_plus_pin`). Выход регулятора — значение ШИМ SMPS (`SMPS::setValueRaw()`), т.е. уставка тока
    аппаратного контура тока;
  - **ограничение тока (CC)** — выход регулятора ограничивается значением ШИМ, соответствующим `Ic`
    (`reverseCalibrateValue(IsmpsSet, Ic)`);
  - коэффициенты PI заданы консервативно: `PS_KP = 64/1000`, `PS_KI = 2/1000`
    (макросы в начале `src/core/strategy/PowerSupplyStrategy.cpp` — при необходимости подстраиваются).
- На экране программы (`displayLEDScreen`):
  - **`START`** — переключить, что регулируем: ток ↔ напряжение;
  - **`INC` / `DEC`** — изменить уставку: ток (до 7 А) или напряжение (шаг 50 мВ, 0.5 В … MAX_CHARGE_V−3 В);
  - отображаются измеренные ток `Iout`, мощность `Pout`, напряжение `VoutBalancer`, время/признак режима.
- Выходной конденсатор при старте программы блока питания **не разряжается**
  (в отличие от старого режима `LED`).

### 2. Защита по току (выход за допустимый диапазон)

- Быстрый trip в прерывании АЦП: если измеренный ток (`Ismps`) достигает порога
  `min(Ic + 1 А, MAX_CHARGE_I + 0.3 А)` (для ECO8: не выше 7.3 А), ШИМ = 0, выход отключается,
  программа завершается с сообщением **`HW failure`** (`string_outputCurrentToHigh`).
- Плюс штатная проверка `Monitor::run()`: ток > `Ic + 1 А` → ошибка.
- Аппаратный предел тока 7 А (`MAX_CHARGE_I`) и мощности 150 Вт (`MAX_CHARGE_P`) сохранён,
  `battery.Ic` ограничивается `getMaxIc()` (учитывает `settings.maxIc` / `settings.maxPc`).

### 3. Защита по напряжению

- Быстрый cutoff в прерывании АЦП: `Vout ≥ Vset + 1.5 В` → выход отключается, ошибка;
- штатный `Monitor`: `Vout_plus > Vset + 3 В` → ошибка «battery disc.»;
- при загрузке из EEPROM `Vc_per_cell` для `PowerSupply` принудительно ограничивается
  диапазоном 0.5 В … MAX_CHARGE_V−3 В.

### 4. Экран результатов циклов — период 3 секунды

- В `ScreenCycle.cpp` (`displayCycles()`) интервал смены экранов результатов циклов
  (программы «capacity check» / «D>C format») переведён с `Blink::blinkTime_/8` (~1 с)
  на реальное время: `Time::getSeconds() / CYCLES_SCREEN_PERIOD_SEC`, `CYCLES_SCREEN_PERIOD_SEC = 3`.
  Теперь смена экранов строго каждые 3 секунды.
- Ручное управление экранами результатов циклов: нажатие **`INC`** переводит экран в ручной режим
  (автоматическое переключение прекращается) и показывает следующий результат, **`DEC`** — предыдущий
  (с первого результата `DEC` возвращает на предыдущую страницу); **`START`** — снова включить
  автоматическое переключение каждые 3 секунды. При смене программы/старте ручной режим сбрасывается.

### 5. Улучшения, портированные из форка Iggnus (cheali-charger-i1)

- **`FREEZE_COMPLETED`** (включено): по завершении программы (`chargingComplete()`) вместо ожидания
  кнопки (`waitButtonOrDisableOutput`) экран «program completed» и первый экран программы циклически
  чередуются примерно раз в 1 с (`waitButtonPressedLimTime()`), выход — по любой кнопке;
  через 3 минуты выход `OUTPUT_DISABLE_PIN` отключается.
- **`UNDERVOLTAGE_LOW_CURRENT`** (включено): при напряжении батареи ниже `VDischarged` ток заряда
  делится на 4 (`TheveninChargeStrategy`); в `DeltaChargeStrategy` при напряжении ниже `VDischarged`
  уставка тока `maxI / 4`, иначе `maxI`.
- **Thevenin::calculateI** — приращение: `i = (v − VLast_)·uI/iV + ILast_` (учёт последней точки).
- **minIc / minId**: `Ic/16` и `Id/16` вместо `/10`; `changedCapacity()`: `Ic = capacity/2`,
  для Pb ещё `/2`, `Id = Ic`.
- **Меню**: `minIc`/`minId` доступны в разделе батареи для всех типов (не только «advanced»),
  шаг SMART; те же поля в «settings» — шаг SMART (`0.001 А`, максимум `0.5 А`).
- **Pb (TheveninMethod::normalizeI)**: в CV-режиме ток растёт не более чем на 1 шаг АЦП за итерацию.
- **StartInfoStrategy**: `v_out = false` — можно стартовать заряд 0-вольтовых батарей
  (проверка балансировочного порта сохранена).
- **Monitor**: кэш `c_limit` считывается при `powerOn()`; логика отключения по ёмкости перенесена
  из Iggnus (сравнение с закэшированным лимитом, пересчёт при изменении лимита, для NiXX с
  длинным зарядом — `COMPLETE`); LiXX 2S без балансировочного порта при «battery disconnected»
  считается завершённой (`COMPLETE`), а не ошибкой.
- **`a50W_SOFT_START`** (включено): в `50W/SMPS_PID.cpp` ошибка интегратора ограничена 500,
  а в `SMPS::trySetIout()` ограничение скорости `SMPS_MAX_CURRENT_CHANGE_dM` остаётся для
  архитектуры 200W и отключается для 50W. **Для ECO8 (200W) поведение по току не меняется.**
- **Приветственный экран** (`Screen.cpp::runWelcomeScreen()`): первая строка — `iMAX B8+ moded`,
  вторая — `v2.02_<номер сборки>` (версия не менялась).
- **`CURRENT_PULS`** и **`ENABLE_AutoTime`** — код добавлен, но по умолчанию **отключён**
  (как в Iggnus): импульсный сброс тока раз в ~4 мин в `TheveninMethod` и авто-расчёт `Tlim`
  (`ProgramData::changedIc()/changedId()`); включение — раскомментировать `#define` в `GlobalConfig.h`.

## Ограничения

- Выходной каскад — только buck (у архитектуры 200W один ШИМ `SMPS_VALUE_PIN`, без boost),
  поэтому **Vout не может быть больше входного напряжения** (Vin). Максимум: 36.3 В / 7 А / 150 Вт.
- PI-регулятор напряжения подключён только для архитектуры 200W (atmega32/200W). На 50W-целях
  пункт меню есть, но быстрый контур напряжения не вызывается.
- Коэффициенты PI подбирались без натурных испытаний — при первом запуске проверяйте
  с малой нагрузкой (резистор) и малым напряжением/током, следите за отсутствием автоколебаний.
- `MAX_CHARGE_V` и порог `Monitor` (`Vset + 3 В`) накладывают ограничение на уставку напряжения:
  не выше 33.3 В для ECO8.

## Прошивка

Предварительно сделайте бэкап flash/EEPROM/fuse (см. `docs/flashing.md`), **fuse не трогайте**.

```
avrdude -patmega32 -cusbasp -Uflash:w:cheali-charger-HobbyKing-ECO8-150W-7A-8S_2.02-e10.3.12-<дата>_atmega32.hex:a
```

После прошивки при необходимости: «options» → «reset default», затем калибровка.

## Исходники

- Ветка: `power-supply-2.02` (от 2.02 / `3afe8f4`).
- Новые файлы: `src/core/strategy/PowerSupplyStrategy.h`, `src/core/strategy/PowerSupplyStrategy.cpp`.
- Изменённые: `src/core/Program.cpp`, `Program.h`, `ProgramData.cpp`, `ProgramData.h`,
  `src/core/menus/ProgramMenus.cpp`, `ProgramDataMenu.cpp`,
  `src/core/screens/ScreenEditable.cpp`, `ScreenPages.h`, `ScreenStartInfo.cpp`, `ScreenCycle.cpp`,
  `Screen.cpp`, `Screen.h`, `src/core/strategy/SMPS.cpp`, `SMPS.h`, `strategy.cmake`,
  `src/core/strings/standard.h`, `src/hardware/atmega32/generic/200W/AnalogInputsADC.cpp`,
  `src/core/AnalogInputs.cpp`, `AnalogInputs.h`, `GlobalConfig.h`, `Utils.cpp`, `Utils.h`,
  `src/core/menus/SettingsMenu.cpp`, `src/core/strategy/Monitor.h`, `DeltaChargeStrategy.cpp`,
  `StartInfoStrategy.cpp`, `Strategy.cpp`, `Thevenin.cpp`, `TheveninChargeStrategy.cpp`,
  `TheveninMethod.cpp`, `src/hardware/atmega32/generic/50W/SMPS_PID.cpp`.
- Сборка: GitHub Actions `.github/workflows/atmega.yml` (цели atmega32; в эту папку копируется только
  результат цели `HobbyKing-ECO8-150W-7A-8S`).

## Раскладка сборок

- `prerelise/` — замороженная промежуточная сборка **r28** (CI `#28`, коммит `e4410697`) —
  на момент 2026-12-31 самая удачная: с нагрузкой (вентилятор) регулирует корректно
  (~4.7–5 В, ток регулируется), без нагрузки напряжение уходит в разнос (экран ~46.9 В,
  мультиметр ~50.8 В). Файлы и `sha1sums.txt` внутри `prerelise/`.
- `r<НомерСборки>/` — каждая следующая сборка CI кладётся в отдельную папку с номером
  запуска GitHub Actions (`GITHUB_RUN_NUMBER`), файлы внутри с суффиксом `-r<N>`.
  Например, `r31/` — сборка `#31` (коммит `01dc25e9`): база r28 + защита холостого хода
  (выход отключается при `mv ≤ 0` и `Vout ≥ Vset + 0.5 В`, включается при `Vout ≤ Vset`).
- `IMAX B8+/sha1sums.txt` в корне больше не ведётся — суммы лежат в каждой папке своя.
