# IMAX B8+ (HobbyKing ECO8 150W 7A 8S) — прошивка 2.02 с функцией блока питания

Готовые файлы прошивки для зарядника **IMAX B8+** (ATmega32A, аппаратная архитектура atmega32/200W,
цель сборки `HobbyKing-ECO8-150W-7A-8S`), собираемые автоматически через GitHub Actions
(`.github/workflows/atmega.yml`) из ветки `power-supply-2.02` (база — 2.02, коммит `3afe8f4`).
Ветка `master` форка соответствует `power-supply-2.02`.

**Актуальная (проверенная, лучшая) сборка: `relise/` — `r42`**
(`cheali-charger-HobbyKing-ECO8-150W-7A-8S_2.02-e10.3.12-20270101_atmega32-r42.hex`,
sha1 `9bd26987a3b0537aaba9f2d2b4b91f92c0f01b4f`).

Версия EEPROM осталась прежней — `e10.3.12` (настройки/калибровки совместимы с 2.01/2.02).

## Совместимость (с какими приборами работает прошивка)

Требование к прибору: процессор **ATmega32** и аппаратная платформа cheali **generic 200W**
(один ШИМ, один силовой ключ — buck). Только с такими приборами работает быстрый контур напряжения
режима `power supply`.

**Файл `.hex` из `relise/` (цель `HobbyKing-ECO8-150W-7A-8S`) — проверен и подходит для:**
- **IMAX B8+** (чёрный корпус, 150 Вт / 7 А / 8S, ATmega32A) — целевой прибор, проверено на устройстве;
- **Turnigy Accucel-8 150W 7A** — аппаратно идентичен (тот же `HardwareConfig`, отличие только
  `MAX_DISCHARGE_P`: 25 Вт против 5 Вт у ECO8; с этим `.hex` разряд будет ограничен 5 Вт / 5 А).

**Из этого же исходника (ветка `power-supply-2.02` / `master`) CI собирает прошивки для остальных
atmega32-целей архитектуры 200W** — режим `power supply` в ядре и работает на них так же, ограничения
берутся из `HardwareConfig.h` цели:
- G.T. POWER A6-10 200W, Turnigy A-6-10 200W (200 Вт / 10 А / 6S);
- Bantam BC6HP 250W (250 Вт / 10 А / 6S);
- Turnigy MEGA 200Wx2 (200 Вт / 10 А / 6S), Turnigy Mega 300W 8S (150 Вт / 7 А / 8S),
  Turnigy MEGA 400Wx2 (400 Вт / 20 А / 6S);
- прочие цели `CHEALI_GENERIC_CHARGER(200W)` в `src/hardware/atmega32/targets/`.

**Не подходит** (другая архитектура/CPU):
- любой прибор с другим процессором — клоны iMAX B6 с иным MCU, iMAX B6 Mini/V2, Nuvoton M051/M0517,
  NUC029 (у них своя архитектура; в cheali поддерживаются отдельными целями, но этот `.hex` не для них);
- 50W-цели на ATmega32 (iMAX B6 оригинал, Turnigy Accucel-6 50W, MAX80W-7A, Dual Power B6AC 80W RC и т.п.):
  исходник соберётся (пункт меню `power supply` есть), но быстрый контур напряжения вызывается только
  для архитектуры 200W (`generic/200W/AnalogInputsADC.cpp`) — регулирования напряжения там не будет;
- прошивка собрана как `HobbyKing-ECO8-150W-7A-8S`, поэтому на «чужих» 200W-платах (A-6-10, Mega и др.)
  использовать этот `.hex` не следует (другие лимиты тока/мощности/напряжения в цели) — для них нужно
  брать сборку соответствующей цели из CI.

## Что добавлено в прошивке

### 1. Новый режим «power supply» (регулируемый блок питания CC/CV)

- В меню «edit battery» — новый тип батареи **`PSup`** (PowerSupply):
  - **`Vcutoff`** — выходное напряжение (0.5 В … `MAX_CHARGE_V − 3 В`, для ECO8 до 33.3 В), по умолчанию 5.0 В;
  - **`Ic`** — ограничение тока (1 мА … `MAX_CHARGE_I`, для ECO8 до 7 А);
  - **`Tlim`** — лимит времени работы.
- В меню программ для этого типа доступны **`power supply`** и **`edit battery`**. При старте
  программы выходной конденсатор не разряжается.
- Контур напряжения — PI в прерывании АЦП (`PowerSupplyStrategy::adcUpdate()`, вызов из
  `generic/200W/AnalogInputsADC.cpp` при `Vout_plus_pin`; период ~11 мс):
  - `err = setpoint_adc − vout_adc` (отсчёты АЦП, ~28 отсчётов/В);
  - `p = err / 2`; `i += err / 8` (ниже уставки), `i += err` (выше уставки, быстрая разгрузка);
    `mv = p + i`;
  - ограничение по току `Ic` (`mvLimit = reverseCalibrateValue(IsmpsSet, Ic)`) с anti-windup;
  - slew-limit нарастания `PS_MAX_PWM_STEP = 16` отсчётов/такт с anti-windup (`i = mv − p`);
  - *важно*: коэффициенты — целочисленные делители (`PS_P_DIV`, `PS_I_DIV`, `PS_I_DOWN_DIV`) в
    `src/core/strategy/PowerSupplyStrategy.cpp`; масштаб `/1000` не использовать — при `err` в
    отсчётах АЦП он обнуляет P и I в полосе ±2.2 В;
  - выход регулятора — значение ШИМ SMPS (`SMPS::setValueRaw()`), т.е. уставка тока аппаратного
    контура тока.
- Защита холостого хода (burst): при `mv ≤ 0 && Vout ≥ Vset + 0.3 В` и Vout растёт
  (`PS_OFF_COUNT = 1`) → `hardware::setChargerOutput(false)`, в `doStrategy()` — `SMPS::powerOff()`
  (тогда `Iout = 0`); автовозврат через `PS_REENABLE_COOLDOWN = 50` тактов (~0.6 с) при
  `Vout ≤ Vset` (`SMPS::powerOn()`, `setValueRaw(0)`, сброс интеграла/счётчиков).
- Отсечка по току (`HW failure`): `Ismps ≥ max(Ic + 1 А, Ic·1.5)` (не выше `MAX_CHARGE_I + 1 А`)
  8 тактов подряд → выход off, программа завершается ошибкой. `Monitor::run()` для `PowerSupply`
  проверку `Iout > Ic + 1 А` и проверки батареи/балансира не выполняет.
- Экран программы (`displayLEDScreen`): **`START`** — переключить «ток ↔ напряжение»;
  **`INC` / `DEC`** — изменить уставку (ток до 7 А, напряжение шаг 50 мВ, 0.5 В … MAX_CHARGE_V−3 В);
  отображаются `Iout`, `Pout`, `VoutBalancer`, время.
- Проверенное поведение (r42, калибровка штатная):
  - **с нагрузкой** (вентилятор ~48 мА) — CV 5 В: экран ~4.87 В, мультиметр 5.00 В, пульсации ~0.07 В;
  - **без нагрузки** — burst: кратковременно (≈1 с) до ~6–7 В с током заряда выходного конденсатора
    (до ~650 мА), затем выход off (`Iout = 0`), пауза, цикл повторяется; разноса к 50 В нет.

### 2. Экран результатов циклов — 3 секунды, ручной просмотр

- В `ScreenCycle.cpp` (`displayCycles()`) смена экранов результатов циклов — строго каждые 3 с
  (`CYCLES_SCREEN_PERIOD_SEC = 3`, `Time::getSeconds()`).
- Ручной режим: **`INC`** — следующий экран (и ручной режим), **`DEC`** — предыдущий (с первого —
  возврат на предыдущую страницу), **`START`** — снова авто-переключение каждые 3 с.

### 3. Улучшения, портированные из форка Iggnus (cheali-charger-i1)

- `FREEZE_COMPLETED` (вкл.): `chargingComplete()` циклически чередует экран «program completed» и
  первый экран (`waitButtonPressedLimTime()`), выход по любой кнопке, через 3 мин — `OUTPUT_DISABLE_PIN`;
- `UNDERVOLTAGE_LOW_CURRENT` (вкл.): ниже `VDischarged` ток заряда делится на 4 (`TheveninChargeStrategy`,
  `DeltaChargeStrategy`);
- `Thevenin::calculateI`: `i = (v − VLast_)·uI/iV + ILast_`;
- `minIc/minId` = `Ic/16`, `Id/16`; `changedCapacity()`: `Ic = capacity/2` (Pb ещё `/2`), `Id = Ic`;
- меню `minIc/minId` — для всех типов батарей, шаг SMART; в settings — шаг SMART (0.001 А … 0.5 А);
- `TheveninMethod` Pb в CV: рост тока ≤ 1 шаг АЦП за итерацию;
- `StartInfoStrategy`: `v_out = false` (старт заряда 0-вольтовых);
- `Monitor`: кэш `c_limit` в `powerOn()`, новая логика лимита ёмкости; LiXX 2S без балансира при
  «battery disconnected» → `COMPLETE`;
- `a50W_SOFT_START` (вкл.): ограничение ошибки интегратора в `50W/SMPS_PID.cpp`; для 200W (ECO8)
  поведение по току не меняется;
- приветственный экран: `iMAX B8+ moded` / `v2.02_<build>`;
- `CURRENT_PULS`, `ENABLE_AutoTime` — код есть, по умолчанию выключены (`GlobalConfig.h`).

## Калибровка (после прошивки — обязательно)

Источник: официальный мануал cheali-charger (`docs/users_docs/...User Manual...pdf`, раздел 4),
`docs/calibration_error_codes.md`, `docs/calibration_expert.md`. Калибровка выполняется **только
через меню прибора**: `options → calibrate`.

### Подготовка

1. Если прошивка только что залита и в EEPROM мусор — `options → reset default`. Если просто
   перекалибровываете — **не делать**, иначе сотрутся все настройки.
2. Для калибровки напряжений: батарея к силовым клеммам **и** к балансирному порту (можно одна
   банка ~4 В: pin «0» — Bat−, pin «1» — Bat+). Лучше полностью заряженный LiPo.
3. Мультиметр (напряжение) и амперметр с входом 10/20 А (ток). Балансир при калибровке токов
   **отключить**, батарея — на силовых клеммах.
4. Калибровать только используемые порты. ⚠️ При калибровке тока защиты нет — не превышать
   пределы прибора (ECO8: 7 А / 150 Вт).
5. ⚠️ **`expert DANGER!` не использовать**: он калибрует `Vout_plus_pin`/`Vout_minus_pin` по
   отдельности и ломает шкалу контура PowerSupply (в PS-контуре уставка берётся через
   `reverseCalibrateValue(Vout_plus_pin, …)`, а измерение — сырая разность `plus − minus`; это
   согласовано только при штатной калибровке `voltage`). Если expert применялся — повторить `voltage`.

### Шаг 1. `options → calibrate → voltage`

1. Войти в меню (появится `connect battery!` — нужны силовые клеммы и балансирный порт).
2. Мультиметром измерить входное напряжение и напряжения подключённых ячеек.
3. Задать измеренные значения: `Vin:`, `Vb1:`, `Vb2:` … `Vb6:` (INC/DEC, START — подтвердить).
4. Обязателен только `Vb1` (плюс `Vin`); достаточно изменить **хотя бы одно** значение — при сохранении
   `Vb1` кривая копируется в `Vout_plus_pin`/`Vout_minus_pin` (`copyVbalVout()`), от этого зависит
   работа всех режимов, включая PowerSupply.
5. `calib. p.:` — номер калибровочной точки (1/2), в обычном режиме не менять. Выход — STOP.

### Шаг 2. `options → calibrate → I charge`

1. Балансир отключён, батарея на силовых клеммах, амперметр в разрыв (вход 10/20 А).
2. Выбрать точку 1 (~100 мА). Строки меню: `value:` — значение ШИМ, `I:` — измеренный ток и ADC,
   `Iexpec:` — целевой ток.
3. На `value:` нажать START — пойдёт ток; INC/DEC добиться целевого тока по амперметру; START — сохранить
   (EEPROM пишется при нулевом токе, выход отключается автоматически).
4. Повторить для точки 2 (~1000 мА).

### Шаг 3. `options → calibrate → I discharge`

То же для двух точек (например 100 и 300/1000 мА); ток с минусом. Батарея должна принимать ток разряда.

### Шаг 4. `temp extern` / `temp intern` (необязательно)

Две точки: `point 1.` / `point 2.`, поля `temp:` и `adc:`.

### Шаг 5. Проверка — `calib. error <канал> <код>`

`Calibration::check()` выполняется перед запуском любой программы (включая PowerSupply); при ошибке
программа не стартует.

| канал / код | что делать |
|---|---|
| `I charge` / `I discharge`, код 1 или 11 | увеличить `settings → min Ic` (`min Id`) |
| коды 2, 3, 5, 6, 7, 12, 13, 15, 16, 17 | перекалибровать этот ток заново |
| код 4 или 14 | уменьшить `settings → max Ic` (`max Id`) |
| `voltage` | перекалибровать `voltage` (диапазон 1 В…MAX_CHARGE_V, монотонность) |

Например `I charge 11` = `IsmpsSet`, подкод 1 (`reverseCalibrateValue(IsmpsSet, settings.minIc) == 0`)
→ поднять `settings → min Ic` (по умолчанию 50 мА, поле до 500 мА) или калибровать точку 1 на большем
токе. Учесть: `settings.minIc` ограничивает `Ic` снизу во всех программах, включая PowerSupply.
При проблемах мануал советует `options → reset default` и калибровку с нуля (сбросит настройки).

## Ограничения

- Выходной каскад — только buck (один ШИМ, без boost): **Vout ≤ Vin**. Максимум 36.3 В / 7 А / 150 Вт.
- **Аппаратной защиты по напряжению у 200W нет** (`hardware::setVoutCutoff()` — заглушка); защита —
  только программная (burst-порог `Vset + 0.3 В` и отсечка по току).
- При `PWM = 0` SMPS отдаёт остаточный ток: без нагрузки напряжение растёт (холостое ~50 В), поэтому
  без нагрузки режим работает только в burst; для чистого CV нужна нагрузка (десятки мА).
- PI-контур напряжения подключён только для архитектуры 200W; на 50W-целях пункт меню есть, но
  быстрый контур не вызывается.
- Уставка напряжения ≤ 33.3 В (из-за `MAX_CHARGE_V` и порога `Monitor` `Vset + 3 В`).
- Разрядный лимит цели ECO8 — 5 Вт / 5 А; не поднимать (нагрев внутреннего разрядного резистора).

## Прошивка

Предварительно — бэкап flash/EEPROM/fuse (см. `docs/flashing.md`); **fuse не трогать**.

```
avrdude -patmega32 -cusbasp -Uflash:w:cheali-charger-HobbyKing-ECO8-150W-7A-8S_2.02-e10.3.12-<дата>_atmega32-r42.hex:a
```

После прошивки: при необходимости `options → reset default`, затем калибровка (см. выше).

## Исходники

- Ветка `power-supply-2.02` (= `master` форка), база 2.02 (`3afe8f4`).
- Новые файлы: `src/core/strategy/PowerSupplyStrategy.h/.cpp`.
- Изменённые: `Program.cpp/.h`, `ProgramData.cpp/.h`, `menus/ProgramMenus.cpp`, `ProgramDataMenu.cpp`,
  `screens/ScreenEditable.cpp`, `ScreenPages.h`, `ScreenStartInfo.cpp`, `ScreenCycle.cpp`, `Screen.cpp/.h`,
  `strategy/SMPS.cpp/.h`, `strategy.cmake`, `strings/standard.h`,
  `hardware/atmega32/generic/200W/AnalogInputsADC.cpp`, `AnalogInputs.cpp/.h`, `GlobalConfig.h`,
  `Utils.cpp/.h`, `menus/SettingsMenu.cpp`, `strategy/Monitor.h`, `DeltaChargeStrategy.cpp`,
  `StartInfoStrategy.cpp`, `Strategy.cpp`, `Thevenin.cpp`, `TheveninChargeStrategy.cpp`,
  `TheveninMethod.cpp`, `hardware/atmega32/generic/50W/SMPS_PID.cpp`.
- Сборка: GitHub Actions `.github/workflows/atmega.yml` (цели atmega32; в этот каталог копируется только
  `HobbyKing-ECO8-150W-7A-8S`).

## Раскладка сборок

- `relise/` — **финальная проверенная сборка `r42`** (hex/bin/eep + `sha1sums.txt` + описание).
- `beta/` — текущие (экспериментальные) сборки CI: `...-r<N>.{hex,bin,eep}` + `sha1sums.txt`;
  старые файлы заменяются при каждой сборке (`N` = `GITHUB_RUN_NUMBER`, любой push в ветку/master
  запускает CI и тратит номер). Папку `relise/` CI не трогает.
