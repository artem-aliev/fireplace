// Firelight v0.2 — Stage XI localisation catalogue (single source of truth).
//
// X-macro list: FIRELIGHT_STR(identifier, Russian, English).
// Included by i18n.h to build `enum class StrId` and by i18n.cpp to build the
// [language][StrId] table.  EVERY string shown to the user in the splash, the
// HUD, progress lines and startup error dialogs lives here.  Logs, CLI usage
// and developer diagnostics intentionally stay English (they are not UI).
//
// Rules for new entries:
//   * keep the two columns in the same order with the same printf conversions;
//   * English column: no Cyrillic characters (checked by the native selftest);
//   * keep the Russian column text-compatible with the accepted v0.2 screenshots.

// ---- Splash: title, brand, headline, taglines ---------------------------------
FIRELIGHT_STR(SplashTitle, L"Firelight — подготовка к запуску", L"Firelight — preparing to start")
FIRELIGHT_STR(SplashBrandSub, L"КАМИННЫЙ ОЧАГ", L"FIREPLACE")
FIRELIGHT_STR(SplashHeadline1, L"Пока разгорается", L"While your fire")
FIRELIGHT_STR(SplashHeadline2, L"ваш огонь…", L"comes to life…")
FIRELIGHT_STR(SplashTagline1, L"Готовим сцену, свет и пламя.", L"Setting the scene, the light and the flame.")
FIRELIGHT_STR(SplashTagline2, L"Пожалуйста, оставайтесь у очага.", L"Please stay by the hearth.")

// ---- Splash: "how to make a fire" card (3 steps + advice) ----------------------
FIRELIGHT_STR(SplashCardTitle, L"КАК РАЗВЕСТИ ОГОНЬ", L"HOW TO LIGHT A FIRE")
FIRELIGHT_STR(SplashTip1, L"Возьмите полено из поленницы справа — клик мышью.", L"Take a log from the rack on the right — click it.")
FIRELIGHT_STR(SplashTip2, L"Бросьте его в очаг: ЛКМ, Пробел или Enter.", L"Throw it into the firebox: LMB, Space or Enter.")
FIRELIGHT_STR(SplashTip3a, L"Когда в топке окажутся три полена,", L"Once three logs are in the firebox,")
FIRELIGHT_STR(SplashTip3b, L"нажмите Пробел или Enter — огонь вспыхнет.", L"press Space or Enter — and the fire will catch.")
FIRELIGHT_STR(SplashTipAdvice, L"Совет: подбрасывайте поленья, пока тлеют угли.", L"Tip: keep adding logs while the embers are still glowing.")
FIRELIGHT_STR(SplashFooterKeys, L"F11 — полный экран / окно    ·    Esc — выход", L"F11 — fullscreen / window    ·    Esc — exit")

// ---- Splash: initial state + startup error dialog ------------------------------
FIRELIGHT_STR(SplashDefaultStatus, L"Начинаем подготовку", L"Getting things ready")
FIRELIGHT_STR(SplashDefaultDetail, L"Проверяем встроенные ресурсы", L"Checking the built-in resources")
FIRELIGHT_STR(SplashErrorDefaultTitle, L"Не удалось запустить Firelight", L"Firelight could not start")
FIRELIGHT_STR(SplashErrorDefaultDetail, L"Подробности записаны в журнал запуска.", L"Details were written to the startup log.")
FIRELIGHT_STR(SplashErrorSplashDetail, L"Подробности — в сообщении и журнале запуска.", L"Details are in the message and the startup log.")
FIRELIGHT_STR(ErrorDialogTitleWithSplash, L"Firelight — не удалось запустить", L"Firelight — could not start")
FIRELIGHT_STR(ErrorDialogTitle, L"Firelight — ошибка запуска", L"Firelight — startup error")

// ---- HUD: held / hover overlay -------------------------------------------------
FIRELIGHT_STR(HudHoverTag, L"ВЗЯТЬ ПОЛЕНО #%u", L"TAKE LOG #%u")
FIRELIGHT_STR(HudHeldTag, L"ПОЛЕНО #%u  ·  Y %+d°  ·  P %+d°  ·  JITTER %+d°", L"LOG #%u  ·  Y %+d°  ·  P %+d°  ·  JITTER %+d°")

// ---- HUD: status plate (what to do now) ----------------------------------------
FIRELIGHT_STR(HudControlsGathering, L"МЫШЬ — ПЕРЕНОС  ·  ←/→ — ПОВОРОТ  ·  ↑/↓ — НАКЛОН  ·  ЛКМ/Space — БРОСОК  ·  ПКМ — ОПУСТИТЬ", L"MOUSE — MOVE  ·  ←/→ — TURN  ·  ↑/↓ — TILT  ·  LMB/Space — THROW  ·  RMB — PUT DOWN")
FIRELIGHT_STR(HudControlsReady, L"МЫШЬ — ПЕРЕНОС  ·  ←/→ — ПОВОРОТ  ·  ↑/↓ — НАКЛОН  ·  ЛКМ / SPACE — БРОСОК  ·  ПКМ — ОПУСТИТЬ", L"MOUSE — MOVE  ·  ←/→ — TURN  ·  ↑/↓ — TILT  ·  LMB / SPACE — THROW  ·  RMB — PUT DOWN")
FIRELIGHT_STR(HudGatheringSettling, L"ПОЛЕНА В ТОПКЕ УКЛАДЫВАЮТСЯ…  ·  ЖДИТЕ ЗАТИХАНИЯ  ·  ЛКМ ПО ПОЛЕНУ В ПОЛЕННИЦЕ", L"LOGS ARE SETTLING IN THE FIREBOX…  ·  WAIT FOR THEM TO REST  ·  CLICK A LOG ON THE RACK")
FIRELIGHT_STR(HudGatheringHint, L"НАВЕДИТЕ КУРСОР НА ПОЛЕНО В ПОЛЕННИЦЕ СПРАВА И НАЖМИТЕ ЛКМ", L"HOVER OVER A LOG IN THE RACK ON THE RIGHT AND CLICK")
FIRELIGHT_STR(HudReadyIgnite, L"В ТОПКЕ %d ПОЛЕНА  ·  SPACE / ENTER / ЛКМ — ЗАЖЕЧЬ  ·  ЛКМ ПО ЛЮБОМУ ПОЛЕНУ В ПОЛЕННИЦЕ — ВЗЯТЬ ЕГО", L"%d LOGS IN THE FIREBOX  ·  SPACE / ENTER / LMB — IGNITE  ·  CLICK ANY LOG ON THE RACK TO TAKE IT")
FIRELIGHT_STR(HudReadySettling, L"ЖДИТЕ ЗАТИХАНИЯ ПОЛЕНЬЕВ В ТОПКЕ…", L"WAITING FOR THE LOGS IN THE FIREBOX TO SETTLE…")
FIRELIGHT_STR(HudBurningFeed, L"ГОРИТ  ·  %ls / %ls  ·  БРОСОК В ТОПКУ ПРОДЛИТ ОГОНЬ", L"BURNING  ·  %ls / %ls  ·  THROW A LOG IN TO KEEP IT GOING")
FIRELIGHT_STR(HudBurningStats, L"ГОРИТ  ·  %ls / %ls  ·  жар %d %%  ·  в огне: %d  ·  спеклось: %d", L"BURNING  ·  %ls / %ls  ·  heat %d%%  ·  burning: %d  ·  ash: %d")
FIRELIGHT_STR(HudBurnedWarmHeld, L"БРОСЬТЕ ПОЛЕНО В ТОПКУ — ОГОНЬ ВЕРНЁТСЯ  ·  %ls", L"DROP A LOG IN THE FIREBOX — THE FIRE WILL COME BACK  ·  %ls")
FIRELIGHT_STR(HudBurnedWarm, L"ПРОГОРЕЛО  ·  %ls  ·  УГЛИ ЖАРКИЕ — БРОСЬТЕ ПОЛЕНО В ТОПКУ", L"BURNED OUT  ·  %ls  ·  EMBERS ARE HOT — DROP A LOG IN THE FIREBOX")
FIRELIGHT_STR(HudBurnedCold, L"ПРОГОРЕЛО  ·  %ls  ·  УГЛИ ОСТЫЛИ — ПОЛОЖИТЕ 3 СВЕЖИХ ПОЛЕНА В ТОПКУ (%d/3)", L"BURNED OUT  ·  %ls  ·  EMBERS ARE COLD — PLACE 3 FRESH LOGS IN THE FIREBOX (%d/3)")

// ---- HUD: rack caption, bottom hint strip, software-rendering notice -----------
FIRELIGHT_STR(HudRackCaption, L"ПОЛЕННИЦА  ·  3D", L"WOODPILE  ·  3D")
FIRELIGHT_STR(HudRackCounts, L"в топке %d   ·   в поленнице %d / 12   ·   спят %d / 15", L"in firebox %d   ·   in woodpile %d / 12   ·   asleep %d / 15")
FIRELIGHT_STR(HudBottomHint, L"Наведите курсор на полено в поленнице и нажмите ЛКМ — взять его  ·  мышь — перенос  ·  ←/→ ↑/↓ — поворот и наклон  ·  ЛКМ/Space — бросок в топку  ·  ПКМ — опустить  ·  R — пополнить поленницу  ·  F12 — снимок", L"Hover over a log in the woodpile and click to take it  ·  mouse — move  ·  ←/→ ↑/↓ — turn and tilt  ·  LMB/Space — throw into the firebox  ·  RMB — put down  ·  R — refill woodpile  ·  F12 — screenshot")
FIRELIGHT_STR(HudWarpForced, L"Программный рендер WARP включён принудительно — аппаратный графический процессор не используется", L"WARP software rendering active (forced) — hardware GPU bypassed; no GPU used")
FIRELIGHT_STR(HudWarpAuto, L"Графический процессор не найден — включён программный рендер WARP", L"No GPU detected — WARP software rendering active")

// ---- Progress: embedded asset verification / cache / extraction ----------------
FIRELIGHT_STR(ProgCheckingBuiltin, L"Проверяем встроенные ресурсы", L"Checking built-in resources")
FIRELIGHT_STR(ProgReadArchiveDetail, L"Читаем архив Firelight", L"Reading the Firelight archive")
FIRELIGHT_STR(ProgArchiveReadDetail, L"Архив прочитан", L"Archive read")
FIRELIGHT_STR(ProgCheckingResources, L"Проверяем ресурсы", L"Checking resources")
FIRELIGHT_STR(ProgReadUnpackedDetail, L"Читаем распакованную папку", L"Reading the unpacked folder")
FIRELIGHT_STR(ProgResourcesReady, L"Ресурсы готовы", L"Resources ready")
FIRELIGHT_STR(ProgExternalFolderDetail, L"Внешняя папка ресурсов", L"External resource folder")
FIRELIGHT_STR(ProgCheckingCache, L"Проверяем кэш ресурсов", L"Checking the resource cache")
FIRELIGHT_STR(ProgLookingForCopyDetail, L"Ищем сохранённую копию", L"Looking for a saved copy")
FIRELIGHT_STR(ProgCachedFilesDetail, L"Проверяем сохранённые файлы · %zu из %zu", L"Verifying cached files · %zu of %zu")
FIRELIGHT_STR(ProgUnpackingResources, L"Распаковываем ресурсы", L"Unpacking resources")
FIRELIGHT_STR(ProgUnpackingFileDetail, L"Распаковываем файл %zu из %zu", L"Unpacking file %zu of %zu")
FIRELIGHT_STR(ProgFilesVerifiedDetail, L"Файлы распакованы и проверены", L"Files unpacked and verified")
FIRELIGHT_STR(ProgCachedVerifiedDetail, L"Сохранённые файлы проверены", L"Cached files verified")

// ---- Progress: game host preparation -------------------------------------------
FIRELIGHT_STR(ProgPreparingInterface, L"Готовим интерфейс", L"Preparing the interface")
FIRELIGHT_STR(ProgFontsAndHintsDetail, L"Шрифты и подсказки", L"Fonts and hints")
FIRELIGHT_STR(ProgArrangingLogs, L"Расставляем дрова", L"Arranging the firewood")
FIRELIGHT_STR(ProgJoltWorldDetail, L"Физический мир Jolt", L"Jolt physics world")
FIRELIGHT_STR(ProgSettlingLogs, L"Успокаиваем дрова", L"Letting the logs settle")
FIRELIGHT_STR(ProgSettlingDetail, L"Даём поленьям улечься", L"Giving the logs time to rest")
FIRELIGHT_STR(ProgCheckingScene, L"Проверяем сцену", L"Checking the scene")
FIRELIGHT_STR(ProgWorldCameraDetail, L"Мир и камера готовы", L"World and camera ready")
FIRELIGHT_STR(ProgAlmostReady, L"Почти готово", L"Almost ready")
FIRELIGHT_STR(ProgSettingUpWindowDetail, L"Настраиваем окно игры", L"Setting up the game window")
FIRELIGHT_STR(ProgLightingScreen, L"Зажигаем экран", L"Lighting up the screen")
FIRELIGHT_STR(ProgToFireplaceDetail, L"Переходим к камину", L"Moving on to the fireplace")
FIRELIGHT_STR(ProgReady, L"Готово", L"Ready")
FIRELIGHT_STR(ProgFireWaitingDetail, L"Огонь ждёт вас", L"The fire is waiting for you")
FIRELIGHT_STR(ProgCheckingGraphics, L"Проверяем графическую подсистему", L"Checking the graphics subsystem")
FIRELIGHT_STR(ProgWicDetail, L"Windows Imaging Component", L"Windows Imaging Component")

// ---- Progress: renderer initialisation -----------------------------------------
FIRELIGHT_STR(ProgInitializingGraphics, L"Инициализируем графику", L"Initializing graphics")
FIRELIGHT_STR(ProgDirect3D11Detail, L"Direct3D 11", L"Direct3D 11")
FIRELIGHT_STR(ProgGraphicsDeviceReady, L"Графическое устройство готово", L"Graphics device ready")
FIRELIGHT_STR(ProgWarpSoftwareDetail, L"Программный рендер WARP", L"WARP software rendering")
FIRELIGHT_STR(ProgHardwareD3D11Detail, L"Аппаратный рендер Direct3D 11", L"Direct3D 11 hardware rendering")
FIRELIGHT_STR(ProgReadingGeometry, L"Читаем геометрию камина", L"Reading the fireplace geometry")
FIRELIGHT_STR(ProgLogAndRackModelsDetail, L"Модели поленьев и поленницы", L"Log and woodpile models")
FIRELIGHT_STR(ProgLoadingMaterials, L"Загружаем материалы", L"Loading materials")
FIRELIGHT_STR(ProgBarkAndWoodDetail, L"Кора, торец и древесина", L"Bark, end grain and wood")
FIRELIGHT_STR(ProgLogModelTexturesDetail, L"Текстуры модели полена", L"Log model textures")
FIRELIGHT_STR(ProgAssemblingLogs, L"Собираем поленья", L"Assembling the logs")
FIRELIGHT_STR(ProgFourWoodsPrepareDetail, L"Четыре вида дров · подготовка", L"Four kinds of firewood · getting ready")
FIRELIGHT_STR(ProgFourWoodsDetail, L"Четыре вида дров · %d из 4", L"Four kinds of firewood · %d of 4")
FIRELIGHT_STR(ProgLoadingTextures, L"Загружаем текстуры", L"Loading textures")
FIRELIGHT_STR(ProgCharcoalAndAshDetail, L"Древесный уголь и зола", L"Charcoal and ash")
FIRELIGHT_STR(ProgHearthMaterialsZeroDetail, L"Материалы очага · 0 из 18", L"Hearth materials · 0 of 18")
FIRELIGHT_STR(ProgHearthMaterialsDetail, L"Материалы очага · %zu из %zu", L"Hearth materials · %zu of %zu")

// ---- Progress: shader job labels (shown through ProgShaderJobDetail/DoneDetail) -
FIRELIGHT_STR(ShaderLogVertices, L"Вершины поленьев", L"Log vertices")
FIRELIGHT_STR(ShaderLogMaterials, L"Материалы и обугливание", L"Materials and charring")
FIRELIGHT_STR(ShaderBackgroundVertices, L"Фон: вершины", L"Background: vertices")
FIRELIGHT_STR(ShaderBackgroundPixels, L"Фон: пиксели", L"Background: pixels")
FIRELIGHT_STR(ShaderHearthLighting, L"Освещение очага", L"Hearth lighting")
FIRELIGHT_STR(ShaderWoodpileVertices, L"Поленница: вершины", L"Woodpile: vertices")
FIRELIGHT_STR(ShaderWoodpilePixels, L"Поленница: пиксели", L"Woodpile: pixels")
FIRELIGHT_STR(ShaderVolumetricFlame, L"Объёмное пламя", L"Volumetric flame")
FIRELIGHT_STR(ShaderClassicFlame, L"Классическое пламя", L"Classic flame")
FIRELIGHT_STR(ShaderContactFire, L"Огонь в контакте с дровами", L"Log-contact fire")
FIRELIGHT_STR(ShaderBloom, L"Сияние", L"Bloom")
FIRELIGHT_STR(ShaderComposite, L"Финальная композиция", L"Final compositing")
FIRELIGHT_STR(ShaderHudVertices, L"HUD: вершины", L"HUD: vertices")
FIRELIGHT_STR(ShaderHudPixels, L"HUD: пиксели", L"HUD: pixels")

FIRELIGHT_STR(ProgShaderJobDetail, L"%ls · %d из %d", L"%ls · %d of %d")
FIRELIGHT_STR(ProgShaderDoneDetail, L"%ls · готово · %d из %d", L"%ls · done · %d of %d")
FIRELIGHT_STR(ProgCompilingShaders, L"Компилируем шейдеры", L"Compiling shaders")
FIRELIGHT_STR(ProgSettingUpGraphics, L"Настраиваем графику", L"Setting up graphics")
FIRELIGHT_STR(ProgShadersAndBuffersDetail, L"Шейдеры собраны · буферы кадра", L"Shaders compiled · frame buffers")
FIRELIGHT_STR(ProgGraphicsReady, L"Графика готова", L"Graphics ready")
FIRELIGHT_STR(ProgSceneAndMaterialsDetail, L"Сцена и материалы загружены", L"Scene and materials loaded")

// ---- Startup error dialogs (shown with the message box / on the splash) ---------
FIRELIGHT_STR(ErrRegisterWindow, L"Не удалось зарегистрировать окно приложения.\n\nПодробности записаны в журнал запуска.", L"Could not register the application window.\n\nDetails were written to the startup log.")
FIRELIGHT_STR(ErrDirect3DInit, L"Не удалось инициализировать графику Direct3D 11.\n\n%ls\n\nПодробности записаны в журнал запуска.", L"Could not initialize Direct3D 11 graphics.\n\n%ls\n\nDetails were written to the startup log.")
FIRELIGHT_STR(ErrInterfaceFonts, L"Не удалось загрузить шрифты интерфейса.\n\nПодробности записаны в журнал запуска.", L"Could not load the interface fonts.\n\nDetails were written to the startup log.")
FIRELIGHT_STR(ErrCreateMainWindow, L"Не удалось создать главное окно Firelight.\n\nПодробности записаны в журнал запуска.", L"Could not create the Firelight main window.\n\nDetails were written to the startup log.")
FIRELIGHT_STR(ErrAssetsSplashSuffix, L"\n\nНе удалось подготовить встроенные ресурсы Firelight. Освободите место на диске или укажите FIRELIGHT_CACHE_ROOT в доступную для записи папку и повторите запуск.", L"\n\nFirelight could not prepare its built-in resources. Free some disk space or set FIRELIGHT_CACHE_ROOT to a writable folder and try again.")
FIRELIGHT_STR(ErrAssetsNoSplashSuffix, L"\n\nFirelight не запустился: не удалось распаковать встроенные ресурсы. Рядом с исполняемым файлом ничего не записано. Освободите место на диске или укажите FIRELIGHT_CACHE_ROOT в доступную для записи папку и повторите запуск.", L"\n\nFirelight did not start: its embedded assets could not be unpacked. No files were written next to the executable. Free some disk space or set FIRELIGHT_CACHE_ROOT to a writable directory and try again.")
FIRELIGHT_STR(ErrMissingResources, L"Не найдены файлы ресурсов Firelight.\n\nПроверьте целостность установки и журнал запуска.", L"Firelight resource files were not found.\n\nCheck the installation and the startup log.")
FIRELIGHT_STR(ErrWindowsImagingComponent, L"Не удалось запустить Windows Imaging Component (WIC).\n\nПодробности записаны в журнал запуска.", L"Could not start Windows Imaging Component (WIC).\n\nDetails were written to the startup log.")
FIRELIGHT_STR(ErrUnexpectedWithDetail, L"Непредвиденная ошибка при запуске Firelight.\n\n%ls\n\nПодробности записаны в журнал запуска.", L"An unexpected error occurred while starting Firelight.\n\n%ls\n\nDetails were written to the startup log.")
FIRELIGHT_STR(ErrUnexpected, L"Непредвиденная ошибка при запуске Firelight.\n\nПодробности записаны в журнал запуска.", L"An unexpected error occurred while starting Firelight.\n\nDetails were written to the startup log.")
