# MawGram — Инструкция для разработки (AGENTS.md)

Краткий гайд по архитектуре, сборке, UI-системе, обновлениям и известным граблям проекта **MawGram** (форк Telegram Desktop / exDesktop на C++/Qt6).

---

## 1. Репозитории и сабмодули

- **Основной репозиторий**: `github` → `https://github.com/mawwki/MawGram.git` (ветка `main`).
- **UI-сабмодуль (`Telegram/lib_ui`)**: `mawwki` → `https://github.com/mawwki/lib_ui.git` (ветка `main`).
- **Порядок пуша при изменениях в `lib_ui`**:
  1. Сначала закоммитить и запушить `Telegram/lib_ui`:
     ```powershell
     git -C Telegram/lib_ui push mawwki HEAD:main
     ```
  2. Затем закоммитить основной репозиторий (включая обновлённый указатель `Telegram/lib_ui`) и запушить:
     ```powershell
     git push github main
     ```

---

## 2. Сборка и проверка бинарника (Windows)

- **Основная команда сборки**:
  ```powershell
  cmake --build out --config Release --target Telegram -- /m
  ```
- В `Telegram/CMakeLists.txt` (`output_name = "MawGram"`) итоговый файл собирается напрямую в **`out\Release\MawGram.exe`**.
- **Перед сборкой**: убедись, что `MawGram.exe` закрыт, иначе линкер не сможет перезаписать файл.
- **Быстрые инкрементальные сборки**: старайся не трогать широко включаемые заголовки (`Telegram/lib_ui/ui/style/style_core.h` и т.п.) без необходимости — правка `.h` в `lib_ui` вызывает полную перекомпиляцию всех ~1500 файлов `Telegram`, тогда как правка `.cpp` пересобирает только изменённый файл + линковку (~3–5 мин).
- **Если сборка/линковка оборвалась посередине**: удали `out\Telegram\Telegram.dir\Release\Telegram.tlog\link*.tlog` и `out\Release\MawGram.ilk`, иначе MSBuild может пропустить `link.exe` и оставить битый/обрезанный `.exe`.

---

## 3. Архитектура тем и UI (`Glass + MD3E`, `MD3E`, `baseMD3`, `Telegram`)

### Режимы стиля (`Telegram/SourceFiles/extera/maw_glass.h/.cpp` + `extera_config.cpp`)
Переключатель из 4 режимов в **Настройки → MawGram Glass & MD3E**:
1. **`Glass + MD3E`**: `maw_glass = true`, `md3 = true`, `maw_base_md3 = false`.
2. **`MD3E`**: `maw_glass = false`, `md3 = true`, `maw_base_md3 = false` (`Maw::Glass::Md3ExpressiveMode() == true`).
3. **`baseMD3`** (стиль из беты 0.5): `maw_glass = false`, `md3 = true`, `maw_base_md3 = true` (`Maw::Glass::BaseMd3Mode() == true`).
4. **`Telegram`**: `maw_glass = false`, `md3 = false`.

### Динамическая тональная палитра (`Telegram/lib_ui/ui/style/style_core.h/.cpp`)
- `style::ComputeMd3Palette(seed, dark)` и `style::CurrentMd3Palette(dark)` вычисляют роли Material 3 Expressive (`surface`, `surfaceContainerLow/High/Highest`, `primary`, `onPrimary`, `primaryContainer`, `secondaryContainer`, `tertiaryContainer`, `outline`) из акцентного цвета `maw_accent_color`.
- **Важно**:
  - При смене акцента или режима всегда вызывать `Maw::Glass::SyncMd3Palette()` (синхронизирует `style::SetMd3Accent`, `style::SetMd3ExpressiveSurface` и таймер анимации фона) + `InvalidateCache()` + `RepaintAllWindows()`.
  - Не завышать искусственно насыщенность для приглушённых акцентов (например, `#A6979C`), иначе спокойные цвета превращаются в кислотные.
  - В режиме **MD3E** не использовать 1px-обводки вокруг пузырей, карточек, плашек и модалок — разделение слоёв строится только через тональные поверхности (`surface` → `surfaceContainerLow` → `surfaceContainerHigh` → `primaryContainer`).

### Ключевые точки отрисовки UI
- **Фон чата и живые фигуры**: `maw_glass.cpp` (`GenerateMd3eWallpaper`, `PaintMd3eAnimatedShapes`, `SyncMd3eWallpaperTimer`, `PaintWallpaperSlice`) + `window/section_widget.cpp`.
  - В `Md3ExpressiveMode()` обои MD3E рисуются поверх стандартного фона Telegram (`ShouldUseAtmosphericWallpaper()` возвращает `true` до проверки `IsPhotoWallpaper`).
  - Координаты фигур на обоях чата должны учитывать, что левые ~30% окна занимает список диалогов (`x` чата начинается примерно с `0.33 * w`).
- **Настройки, профили, меню, модалки**:
  - `info/info_content_widget.cpp`, `info/info_section_widget.cpp`, `info/info_top_bar.cpp`, `info/profile/info_profile_top_bar.cpp`
  - `window/window_main_menu.cpp` (левый drawer)
  - `lib_ui/ui/widgets/buttons.cpp` (`PaintGroupedRow` — сгруппированные карточки настроек)
  - `lib_ui/ui/layers/box_content.cpp` и `box_layer_widget.cpp` (модальные окна)
- **Контролы и анимации**:
  - Пружина: `anim::ExdSpring` (`lib_ui/ui/effects/animation_value.cpp`, `zeta = 0.62`, `omega = 10.2`).
  - Переключатели: `ToggleView` (`lib_ui/ui/widgets/checkbox.cpp`) — пружина + лёгкий squish/stretch + динамический `primary`.
  - Слайдеры: `MediaSlider` (`ui/widgets/continuous_sliders.cpp`) — динамический `primary`, точка конца трека, волнистый (squiggly) трек для горизонтальных медиа-ползунков.
  - Кнопка отправки: `SendButton::paintSend` (`ui/controls/send_button.cpp`) — MD3E-сквиркл FAB, морфящийся в круг при наведении.
  - Навигация слева: `window/window_filters_menu.cpp` — активный пункт в форме 10-лепестковой «печеньки» (`ScallopedCookiePath`).
- **Логотип MawGram**: ресурсы лежат в `Telegram/Resources/art/mawgram.png` и `logo_256.png` (`:/gui/art/mawgram.png`, `:/gui/art/logo_256.png`). Логотип в центре QR-кода входа задаётся в `Telegram/SourceFiles/intro/intro_qr.cpp` (`TelegramLogoImage()`).

---

## 4. Известные грабли (не ломать!)

1. **Чёрное мерцание при открытии левого меню (`LayerStackWidget`)**:
   - В `Telegram/lib_ui/ui/layers/layer_widget.cpp` (`LayerStackWidget::setCacheImages`) **НЕ возвращать** `bodyCache = Ui::GrabWidget(parentWidget())` и `setAttribute(Qt::WA_OpaquePaintEvent, true)` для `_mainMenu`. В безрамочном окне с ANGLE и активными таймерами перерисовки это вызывает чёрные вспышки backing store.
2. **Овершут пружинных анимаций (`anim::exdSpring`)**:
   - Пружина может временно выходить за `[0.0, 1.0]` (примерно `[-0.06, 1.06]`). При интерполяции цветов/альфы всегда оборачивать прогресс в `std::clamp(t, 0., 1.)`, оставляя пружинный ход только для координат/размеров.
3. **Кодировка и переводы строк**:
   - Многие файлы в `Telegram/SourceFiles` и `Telegram/lib_ui` используют `CRLF` (`\r\n`), а `maw_glass.*` — `LF`. Сохранять исходный стиль файла при правках.

---

## 5. Система обновлений и релизы

- Реализация: `Telegram/SourceFiles/extera/extera_update.cpp` + UI в `Telegram/SourceFiles/extera/exd_update_box.cpp`.
- Источник: GitHub Releases `https://api.github.com/repos/mawwki/MawGram/releases`.
- **Автоопределение типа установки**:
  - Если есть `unins000.exe` → качается `MawGram-setup-x64.exe` и запускается тихо в текущую папку (`/SILENT /CLOSEAPPLICATIONS /RESTARTAPPLICATIONS /DIR=<appDir>`).
  - Если портативная сборка → качается `MawGram-portable-x64.zip` (потоково с проверкой `SHA-256`), запускается скрытый `apply_update.ps1`, который ждёт завершения процесса, обновляет файлы поверх и перезапускает клиент, **не трогая** `tdata/`, `extera_config.json`, `plugins/`, `log.txt`, `DebugLogs/`, `exd_crashes/`.
- **Правила публикации релизов на GitHub**:
  - Прикреплять `MawGram-portable-x64.zip` и/или `MawGram-setup-x64.exe`.
  - Теги релизов должны монотонно возрастать (например `v7.4.4.10`, `v7.4.4.11` и т.д.). Установленный тег сохраняется в конфиге в ключе `maw_installed_tag`.
