(() => {
  "use strict";

  const $ = (s, r = document) => r.querySelector(s);
  const $$ = (s, r = document) => Array.from(r.querySelectorAll(s));
  const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
  const reduced = () => window.matchMedia("(prefers-reduced-motion: reduce)").matches;

  /* --------------------------------------------------------------------------
     1. Exact JS port of style::ComputeMd3Palette (style_core.cpp)
     Computes MawGram's authentic calm tonal MD3E dark surfaces from any seed!
     -------------------------------------------------------------------------- */
  function hexToHsl(hex) {
    const clean = hex.replace("#", "");
    const r = parseInt(clean.slice(0, 2), 16) / 255;
    const g = parseInt(clean.slice(2, 4), 16) / 255;
    const b = parseInt(clean.slice(4, 6), 16) / 255;
    const max = Math.max(r, g, b), min = Math.min(r, g, b);
    let h = 0, s = 0;
    const l = (max + min) / 2;
    if (max !== min) {
      const d = max - min;
      s = l > 0.5 ? d / (2 - max - min) : d / (max + min);
      switch (max) {
        case r: h = (g - b) / d + (g < b ? 6 : 0); break;
        case g: h = (b - r) / d + 2; break;
        case b: h = (r - g) / d + 4; break;
      }
      h /= 6;
    }
    return [h, s, l];
  }

  function hsla(h, s, l, a = 1) {
    const hh = ((h % 1) + 1) % 1;
    const deg = (hh * 360).toFixed(1);
    const sp = (clamp(s, 0, 1) * 100).toFixed(1);
    const lp = (clamp(l, 0, 1) * 100).toFixed(1);
    return a >= 0.999 ? `hsl(${deg} ${sp}% ${lp}%)` : `hsl(${deg} ${sp}% ${lp}% / ${a})`;
  }

  function applyMd3Seed(hex, save = true) {
    if (!/^#[0-9a-fA-F]{6}$/.test(hex)) hex = "#A6979C";
    if (save) {
      try { localStorage.setItem("maw_seed", hex); } catch {}
    }

    const [h, s] = hexToHsl(hex);
    const primarySat = clamp(s * 1.05 + 0.06, 0.14, 0.72);
    const surfSat = clamp(s * 0.34 + 0.04, 0.06, 0.24);
    const h2 = (h + 18 / 360) % 1;
    const h3 = (h + 36 / 360) % 1;
    const primColorSat = clamp(primarySat * 1.15, 0.20, 0.78);

    const surface = hsla(h, surfSat, 0.095);
    const root = document.documentElement.style;
    root.setProperty("--md-surface", surface);
    root.setProperty("--md-surface-deep", hsla(h, surfSat, 0.064));
    root.setProperty("--md-surface-low", hsla(h, surfSat * 1.05, 0.125));
    root.setProperty("--md-surface-container", hsla(h, surfSat * 1.10, 0.155));
    root.setProperty("--md-surface-high", hsla(h, surfSat * 1.15, 0.195));
    root.setProperty("--md-surface-highest", hsla(h, surfSat * 1.20, 0.240));
    root.setProperty("--md-primary", hsla(h, primColorSat, 0.76));
    root.setProperty("--md-on-primary", hsla(h, primarySat * 0.55, 0.14));
    root.setProperty("--md-primary-container", hsla(h, clamp(s * 0.80 + 0.08, 0.14, 0.52), 0.27));
    root.setProperty("--md-on-primary-container", hsla(h, Math.min(primarySat, 0.55), 0.93));
    root.setProperty("--md-secondary-container", hsla(h2, clamp(s * 0.55 + 0.05, 0.10, 0.36), 0.22));
    root.setProperty("--md-tertiary-container", hsla(h3, clamp(s * 0.65 + 0.06, 0.12, 0.42), 0.24));

    root.setProperty("--md-glass", hsla(h, surfSat * 1.05, 0.125, 0.56));
    root.setProperty("--md-glass-strong", hsla(h, surfSat * 1.12, 0.155, 0.72));
    root.setProperty("--md-glass-card", hsla(h, surfSat * 1.12, 0.155, 0.54));
    root.setProperty("--md-glass-pill", hsla(h, surfSat * 1.15, 0.195, 0.50));
    root.setProperty("--md-glass-stage", hsla(h, surfSat, 0.064, 0.64));
    root.setProperty("--md-glow-1", hsla(h, clamp(s * 0.80 + 0.08, 0.14, 0.52), 0.29, 0.52));
    root.setProperty("--md-glow-2", hsla(h2, clamp(s * 0.55 + 0.05, 0.10, 0.36), 0.24, 0.44));
    root.setProperty("--md-shape-1", hsla(h, clamp(s * 0.80 + 0.08, 0.14, 0.52), 0.29, 0.50));
    root.setProperty("--md-shape-2", hsla(h2, clamp(s * 0.55 + 0.05, 0.10, 0.36), 0.24, 0.46));
    root.setProperty("--md-shape-3", hsla(h3, clamp(s * 0.65 + 0.06, 0.12, 0.42), 0.26, 0.40));
    root.setProperty("--md-marquee-solid", hsla(h, primColorSat, 0.76, 0.16));
    root.setProperty("--md-marquee-stroke", hsla(h, primColorSat, 0.76, 0.28));

    const metaTheme = $('meta[name="theme-color"]');
    if (metaTheme) metaTheme.setAttribute("content", surface);

    $$(".seed-dot").forEach(b => {
      b.setAttribute("aria-pressed", String(b.dataset.seed.toLowerCase() === hex.toLowerCase()));
    });
  }

  /* --------------------------------------------------------------------------
     2. Exact ScallopedCookiePath & OrganicBlobPath SVG Generators (maw_glass.cpp)
     -------------------------------------------------------------------------- */
  function buildPolarSvg(lobes, amp, amp2 = 0, samples = 120) {
    const cx = 100, cy = 100, baseR = 84;
    let d = "";
    for (let i = 0; i < samples; i++) {
      const a = (i / samples) * Math.PI * 2;
      const r = baseR * (1 + amp * Math.cos(lobes * a) + amp2 * Math.sin((lobes - 2) * a));
      const x = (cx + r * Math.cos(a)).toFixed(2);
      const y = (cy + r * Math.sin(a)).toFixed(2);
      d += (i === 0 ? `M${x},${y}` : `L${x},${y}`);
    }
    d += "Z";
    return `<svg viewBox="0 0 200 200" aria-hidden="true"><path d="${d}" fill="currentColor"/></svg>`;
  }

  function injectClientShapes() {
    const amoeba = $("#bg-amoeba");
    const cookie = $("#bg-cookie");
    const flower = $("#bg-flower");
    if (amoeba) amoeba.innerHTML = buildPolarSvg(5, 0.13, 0.05, 110);
    if (cookie) cookie.innerHTML = buildPolarSvg(10, 0.088, 0, 140);
    if (flower) flower.innerHTML = buildPolarSvg(8, 0.095, 0, 120);

    const heroWrap = $("#hero-cookie-wrap");
    if (heroWrap) {
      heroWrap.insertAdjacentHTML("afterbegin", buildPolarSvg(10, 0.09, 0, 120));
    }

    const cookie10Svg = buildPolarSvg(10, 0.095, 0, 100);
    $$("[data-cookie='10']").forEach(el => { el.innerHTML = cookie10Svg; });
  }

  /* --------------------------------------------------------------------------
     3. Internationalization (RU default + instant EN switch)
     -------------------------------------------------------------------------- */
  const I18N = {
    ru: {
      title: "MawGram — Telegram для ПК с Liquid Glass и Material 3 Expressive",
      navStyles: "Режимы",
      navFeatures: "Фишки",
      navCredits: "Код",
      dlShort: "Скачать",
      heroSub: "Telegram для ПК на базе exDesktop с настоящим Liquid Glass, живым Material 3 Expressive и плагинами.",
      heroCta: "Скачать для ПК",
      heroFork: "· Форк exDesktop",
      seedLabel: "Акцент MD3E",
      zoomHint: "Открыть в 100%",
      stageTitle: "4 режима стиля",
      stageSub: "Переключайтесь на лету между Liquid Glass, живым MD3E без 1px-рамок, строгим baseMD3 и классикой Telegram.",
      f1Tag: "Liquid Glass · Tonal MD3E",
      f1Title: "Стекло и живая тональная палитра",
      f1Body: "Движок ComputeMd3Palette строит спокойные тональные поверхности из любого акцентного цвета без кислотной перенасыщенности — как в режиме MD3E, так и поверх матового Liquid Glass.",
      gMsg1: "Слои разделяются только тоном и блюром — никаких резких 1px-рамок.",
      gMsg2: "Выбери любой акцент сверху — весь сайт пересчитает палитру как клиент ✨",
      gPlaceholder: "Напиши сообщение и нажми →",
      gDefaultSend: "Выглядит как настоящий MawGram ✨",
      f2Tag: "ExdSpring · Scalloped UI",
      f2Title: "Живые контролы, которые хочется трогать",
      f2Body: "10-лепестковая «печенька» активной папки, пружинные переключатели с лёгким сжатием, волнистый трек медиа-слайдера и плавная прокрутка 120 Гц работают прямо внутри клиента.",
      t1Title: "Пружинная физика ExdSpring",
      t1Sub: "Плавная прокрутка 120 Гц и овершут",
      t2Title: "Панель быстрых чатов",
      t2Sub: "Мгновенные переходы и «Кот-почтальон»",
      waveTitle: "Волнистый медиа-ползунок",
      folders: [
        { name: "Все чаты", pill: "MD3E · 120 Гц" },
        { name: "Избранное", pill: "AyuGram · Локально" },
        { name: "Плагины", pill: "PluginGuard · Песочница" },
        { name: "Настройки", pill: "4 режима стиля" }
      ],
      f3Tag: "AyuGram · Plugins · Proxy",
      f3Title: "Всё нужное уже внутри",
      f3Body: "Безлимит аккаунтов, защита от вставки паролей, безопасный движок плагинов и встроенный WebSocket-прокси — ничего не нужно доустанавливать вручную.",
      b1Title: "Приватность AyuGram",
      b1Sub: "Режим призрака, удалённые и история правок, Streamer Mode",
      b1Tag: "Локально",
      b2Title: "Плагины и PluginGuard",
      b2Sub: "Форматы .plugin, .elyx, .eaf + локальная проверка безопасности",
      b2Tag: "Песочница",
      b3Title: "tg-ws-proxy и автообновления",
      b3Sub: "Ускорение загрузки медиа и обновления с проверкой SHA-256",
      dlTitle: "Скачать MawGram",
      setupSub: "Установщик Windows",
      portableSub: "Портативная версия",
      tgSub: "Канал и апдейты",
      copy: "Копировать",
      copied: "Скопировано!",
      dlCaption: "Все релизы проверяются по SHA-256 и сохраняют tdata/, extera_config.json и plugins/.",
      creditsTitle: "Открытый исходный код и основа",
      cParent: "Материнский проект",
      cAuthor: "Автор MawGram",
      footerCopy: "MawGram · GNU General Public License v3.0 · Форк exDesktop",
      fChannel: "Канал",
      fChat: "Чат",
      fIssues: "Баги",
      slides: [
        { name: "Glass + MD3E", desc: "Матовое стекло поверх живого фона, плавающие пузыри и мягкий блюр.", src: "screenshots/glass-md3e.jpg" },
        { name: "MD3E", desc: "Спокойные тональные поверхности, плывущие фигуры и ноль 1px-рамок.", src: "screenshots/md3e.jpg" },
        { name: "baseMD3", desc: "Классический строгий стиль Material 3 из беты 0.5.", src: "screenshots/base-md3.jpg" },
        { name: "Telegram", desc: "Привычный нативный вид Telegram Desktop со всеми функциями MawGram.", src: "screenshots/telegram.jpg" }
      ]
    },
    en: {
      title: "MawGram — Desktop Telegram with Liquid Glass & Material 3 Expressive",
      navStyles: "Modes",
      navFeatures: "Features",
      navCredits: "Source",
      dlShort: "Download",
      heroSub: "Desktop Telegram built on exDesktop with real Liquid Glass, living Material 3 Expressive, and plugins.",
      heroCta: "Download for PC",
      heroFork: "· exDesktop Fork",
      seedLabel: "MD3E Seed",
      zoomHint: "View full size",
      stageTitle: "4 UI Modes",
      stageSub: "Switch live between Liquid Glass, borderless tonal MD3E, classic baseMD3, and native Telegram.",
      f1Tag: "Liquid Glass · Tonal MD3E",
      f1Title: "Frosted glass & live tonal palette",
      f1Body: "ComputeMd3Palette derives calm tonal surfaces from any accent color without neon oversaturation — both in pure MD3E and layered over frosted Liquid Glass.",
      gMsg1: "Layers separate purely through tone & blur — zero harsh 1px borders.",
      gMsg2: "Pick any accent seed above — the whole site re-themes live like the app ✨",
      gPlaceholder: "Type a message & press →",
      gDefaultSend: "Feels just like MawGram ✨",
      f2Tag: "ExdSpring · Scalloped UI",
      f2Title: "Living controls you can feel",
      f2Body: "10-petal scalloped active folder cookie, spring toggles with subtle squish, wavy media slider track, and 120 Hz Smooth Scrolling built directly into the client.",
      t1Title: "ExdSpring physics",
      t1Sub: "120 Hz Smooth Scrolling & overshoot",
      t2Title: "Quick Chat Bar",
      t2Sub: "Instant chat jumps & Messenger Cat",
      waveTitle: "Squiggly Media Slider",
      folders: [
        { name: "All Chats", pill: "MD3E · 120 Hz" },
        { name: "Saved", pill: "AyuGram · Local" },
        { name: "Plugins", pill: "PluginGuard · Sandbox" },
        { name: "Settings", pill: "4 UI Modes" }
      ],
      f3Tag: "AyuGram · Plugins · Proxy",
      f3Title: "Everything built right in",
      f3Body: "Unlimited accounts, password-paste warnings, sandboxed plugins with local PluginGuard scanning, and built-in WebSocket proxy — ready out of the box.",
      b1Title: "AyuGram Privacy",
      b1Sub: "Ghost mode, deleted & edit history, Streamer Mode",
      b1Tag: "Local",
      b2Title: "Plugins & PluginGuard",
      b2Sub: ".plugin, .elyx, .eaf formats + local security scanner",
      b2Tag: "Sandboxed",
      b3Title: "tg-ws-proxy & Auto-Updates",
      b3Sub: "Faster media downloads & SHA-256 verified updates",
      dlTitle: "Download MawGram",
      setupSub: "Windows Installer",
      portableSub: "Portable Build",
      tgSub: "Channel & Updates",
      copy: "Copy",
      copied: "Copied!",
      dlCaption: "Every release is SHA-256 verified and preserves tdata/, extera_config.json, and plugins/.",
      creditsTitle: "Open Source & Attribution",
      cParent: "Parent Project",
      cAuthor: "MawGram Author",
      footerCopy: "MawGram · GNU General Public License v3.0 · Fork of exDesktop",
      fChannel: "Channel",
      fChat: "Chat",
      fIssues: "Issues",
      slides: [
        { name: "Glass + MD3E", desc: "Frosted translucent panels over live wallpaper, floating bubbles, and soft blur.", src: "screenshots/glass-md3e.jpg" },
        { name: "MD3E", desc: "Calm tonal surfaces, drifting scalloped shapes, and zero 1px borders.", src: "screenshots/md3e.jpg" },
        { name: "baseMD3", desc: "Classic structured Material 3 style from beta 0.5.", src: "screenshots/base-md3.jpg" },
        { name: "Telegram", desc: "Familiar native Telegram Desktop look with all MawGram features intact.", src: "screenshots/telegram.jpg" }
      ]
    }
  };

  let lang = "ru";
  try { lang = localStorage.getItem("maw_lang") || "ru"; } catch {}
  if (!I18N[lang]) lang = "ru";

  let activeSlide = 0;
  let activeFolder = 0;
  let slideTimer = null;
  let stageHover = false;
  let releaseInfo = null;

  /* --------------------------------------------------------------------------
     4. Real Wavy Squiggly MediaSlider + Play/Pause Damped Amplitude
     -------------------------------------------------------------------------- */
  let wavePlaying = true;

  function formatTime(sec) {
    const m = Math.floor(sec / 60);
    const s = Math.floor(sec % 60);
    return `${m}:${String(s).padStart(2, "0")}`;
  }

  function initSquigglySlider() {
    const input = $("#squiggly-input");
    const wavePath = $("#sq-wave");
    const restLine = $("#sq-track-rest");
    const thumb = $("#sq-thumb");
    const pct = $("#wave-pct");
    const playBtn = $("#wave-play-btn");
    const playIc = $("#wave-play-ic");
    if (!input || !wavePath) return;

    const PAUSE_PATH = "M6 19h4V5H6v14zm8-14v14h4V5h-4z";
    const PLAY_PATH = "M8 5v14l11-7z";
    const TOTAL_SEC = 130; // 2:10
    const PAD_L = 6, PAD_R = 254, CY = 12;

    let phase = 0;
    let curAmp = 3.2;

    function syncPlayUi() {
      if (!playBtn || !playIc) return;
      playBtn.setAttribute("aria-pressed", String(wavePlaying));
      playIc.innerHTML = `<path d="${wavePlaying ? PAUSE_PATH : PLAY_PATH}"/>`;
    }

    function draw() {
      const val = Number(input.value);
      const frac = val / 100;
      const thumbX = PAD_L + (PAD_R - PAD_L) * frac;
      const waveEnd = Math.max(PAD_L + 4, thumbX - 8);

      let d = "";
      const step = 3;
      const freq = 0.24;
      for (let x = PAD_L; x <= waveEnd; x += step) {
        const y = CY + Math.sin(x * freq - phase) * curAmp;
        d += (x === PAD_L ? `M${x.toFixed(1)},${y.toFixed(2)}` : `L${x.toFixed(1)},${y.toFixed(2)}`);
      }
      wavePath.setAttribute("d", d);

      const restStart = Math.min(PAD_R, thumbX + 9);
      restLine.setAttribute("x1", restStart.toFixed(1));
      restLine.setAttribute("x2", String(PAD_R));

      thumb.setAttribute("x", (thumbX - 2.5).toFixed(1));
      pct.textContent = `${formatTime(frac * TOTAL_SEC)} / ${formatTime(TOTAL_SEC)}`;
    }

    if (playBtn) {
      playBtn.addEventListener("click", () => {
        wavePlaying = !wavePlaying;
        syncPlayUi();
        if (reduced()) {
          curAmp = wavePlaying ? 3.2 : 0;
          draw();
        }
      });
    }

    // Spring toggle logically controls wave animation smoothness
    const springToggle = $("#toggle-spring");
    if (springToggle) {
      springToggle.addEventListener("click", () => {
        const on = springToggle.getAttribute("aria-checked") === "true";
        wavePlaying = on;
        syncPlayUi();
        if (reduced()) {
          curAmp = wavePlaying ? 3.2 : 0;
          draw();
        }
      });
    }

    input.addEventListener("input", draw);
    syncPlayUi();
    draw();

    if (!reduced()) {
      function tick() {
        const targetAmp = wavePlaying ? 3.2 : 0;
        curAmp += (targetAmp - curAmp) * 0.14;
        if (wavePlaying) phase += 0.055;
        draw();
        requestAnimationFrame(tick);
      }
      requestAnimationFrame(tick);
    }
  }

  /* --------------------------------------------------------------------------
     5. Protruding 4-Style Stage Switcher + Lightbox (with Pause & Keyboard)
     -------------------------------------------------------------------------- */
  function setSlide(idx) {
    activeSlide = ((idx % 4) + 4) % 4;
    const d = I18N[lang];
    $$(".protruding-tab").forEach((t, i) => t.setAttribute("aria-selected", String(i === activeSlide)));
    $$(".protruding-slide").forEach((s, i) => s.classList.toggle("active", i === activeSlide));
    $$(".p-dot").forEach((dot, i) => dot.setAttribute("aria-selected", String(i === activeSlide)));
    const desc = $("#protruding-desc");
    if (desc) desc.textContent = d.slides[activeSlide].desc;
  }

  function resetSlideTimer() {
    clearInterval(slideTimer);
    if (reduced()) return;
    slideTimer = setInterval(() => {
      const dlg = $("#lightbox");
      if (stageHover || (dlg && dlg.open)) return;
      setSlide(activeSlide + 1);
    }, 5600);
  }

  function openLightbox(idx) {
    const dlg = $("#lightbox");
    const n = ((idx % 4) + 4) % 4;
    const slide = I18N[lang].slides[n];
    dlg.dataset.idx = String(n);
    $("#lb-img").src = slide.src;
    $("#lb-img").alt = slide.name;
    $("#lb-title").textContent = slide.name;
    if (!dlg.open) dlg.showModal();
  }

  /* --------------------------------------------------------------------------
     6. Scroll Choreography + Liquid Glass Pointer Specular + Active Nav
     -------------------------------------------------------------------------- */
  function initScroll() {
    const topbar = $("#topbar");
    const mockup = $("#desktop-frame");
    const protruding = $(".protruding-card");
    const banner = $(".dark-banner");
    const s1 = $("#bg-amoeba");
    const s2 = $("#bg-cookie");
    const s3 = $("#bg-flower");

    let raf = null;
    function update() {
      raf = null;
      const y = window.scrollY;
      topbar.classList.toggle("scrolled", y > 20);
      if (reduced()) return;

      if (mockup) {
        const p = clamp(y / 360, 0, 1);
        mockup.style.setProperty("--mock-rx", `${((1 - p) * 5.2).toFixed(2)}deg`);
        mockup.style.setProperty("--mock-s", (0.97 + p * 0.03).toFixed(4));
        mockup.style.setProperty("--mock-y", `${(-p * 12).toFixed(1)}px`);
      }

      if (protruding && banner && window.innerWidth > 960) {
        const rect = banner.getBoundingClientRect();
        const vh = window.innerHeight || 900;
        const progress = clamp((vh - rect.top) / (vh + rect.height), 0, 1);
        protruding.style.setProperty("--card-y", `${((0.5 - progress) * 26).toFixed(1)}px`);
      }

      if (s1) s1.style.marginTop = `${(-y * 0.055).toFixed(1)}px`;
      if (s2) s2.style.marginBottom = `${(-y * 0.045).toFixed(1)}px`;
      if (s3) s3.style.marginTop = `${(y * 0.03).toFixed(1)}px`;
    }

    window.addEventListener("scroll", () => {
      if (!raf) raf = requestAnimationFrame(update);
    }, { passive: true });
    update();
  }

  function initGlassMotion() {
    if (reduced() || !window.matchMedia("(pointer: fine)").matches) return;

    $$(".protruding-card, .features-shell, .md3-playground, .store-pill, .bento-pill").forEach(el => {
      el.addEventListener("pointermove", e => {
        const r = el.getBoundingClientRect();
        el.style.setProperty("--gx", `${(e.clientX - r.left).toFixed(1)}px`);
        el.style.setProperty("--gy", `${(e.clientY - r.top).toFixed(1)}px`);
        el.style.setProperty("--glare-a", "1");
      }, { passive: true });
      el.addEventListener("pointerleave", () => {
        el.style.setProperty("--glare-a", "0");
      });
    });

    const win = $("#desktop-frame");
    if (win) {
      win.addEventListener("pointermove", e => {
        const r = win.getBoundingClientRect();
        const nx = (e.clientX - r.left) / r.width - 0.5;
        const ny = (e.clientY - r.top) / r.height - 0.5;
        win.style.setProperty("--tilt-y", `${(nx * 4.4).toFixed(2)}deg`);
        win.style.setProperty("--tilt-x", `${(-ny * 3.4).toFixed(2)}deg`);
      }, { passive: true });
      win.addEventListener("pointerleave", () => {
        win.style.setProperty("--tilt-y", "0deg");
        win.style.setProperty("--tilt-x", "0deg");
      });
    }
  }

  function initRevealAndNav() {
    const els = $$(".reveal");
    if (reduced() || !("IntersectionObserver" in window)) {
      els.forEach(el => el.classList.add("is-visible"));
    } else {
      const io = new IntersectionObserver(entries => {
        entries.forEach(entry => {
          if (entry.isIntersecting) {
            entry.target.classList.add("is-visible");
            io.unobserve(entry.target);
          }
        });
      }, { threshold: 0.10, rootMargin: "0px 0px -36px 0px" });
      els.forEach(el => io.observe(el));
    }

    // Active section highlight in topbar
    if ("IntersectionObserver" in window) {
      const sections = ["#styles", "#features", "#credits"]
        .map(id => $(id))
        .filter(Boolean);
      const navMap = new Map($$(".nav-links a").map(a => [a.getAttribute("href"), a]));
      const navIo = new IntersectionObserver(entries => {
        entries.forEach(entry => {
          if (entry.isIntersecting) {
            navMap.forEach(link => link.classList.remove("active"));
            const active = navMap.get(`#${entry.target.id}`);
            if (active) active.classList.add("active");
          }
        });
      }, { rootMargin: "-35% 0px -55% 0px" });
      sections.forEach(s => navIo.observe(s));
    }
  }

  /* --------------------------------------------------------------------------
     7. Folder Rail + Interactive Liquid Glass Chat + Language + Release Hydration
     -------------------------------------------------------------------------- */
  function renderFolder(idx) {
    activeFolder = idx;
    const f = I18N[lang].folders[idx] || I18N[lang].folders[0];
    const nameEl = $("#rail-folder-name");
    const pillEl = $("#rail-folder-pill");
    if (nameEl) nameEl.textContent = f.name;
    if (pillEl) pillEl.textContent = f.pill;
    $$(".cookie-btn").forEach((b, i) => b.setAttribute("aria-pressed", String(i === idx)));
  }

  function renderReleaseMeta() {
    if (!releaseInfo) return;
    if (releaseInfo.tag) $("#live-ver").textContent = releaseInfo.tag;
    if (releaseInfo.setupUrl) {
      $("#dl-setup-pill").href = releaseInfo.setupUrl;
      $("#setup-meta").textContent = `${releaseInfo.tag} · ${releaseInfo.setupMb} MB`;
    }
    if (releaseInfo.zipUrl) {
      $("#dl-portable-pill").href = releaseInfo.zipUrl;
      $("#portable-meta").textContent = `${releaseInfo.tag} · ${releaseInfo.zipMb} MB`;
    }
  }

  function applyLang(l) {
    lang = l;
    try { localStorage.setItem("maw_lang", l); } catch {}
    document.documentElement.lang = l;
    const d = I18N[l];
    document.title = d.title;

    $("#btn-ru").setAttribute("aria-pressed", String(l === "ru"));
    $("#btn-en").setAttribute("aria-pressed", String(l === "en"));

    $$("[data-i18n]").forEach(el => {
      const k = el.dataset.i18n;
      if (d[k] !== undefined) el.textContent = d[k];
    });

    const input = $("#glass-input");
    if (input) input.placeholder = d.gPlaceholder;

    setSlide(activeSlide);
    renderFolder(activeFolder);
    renderReleaseMeta();
  }

  async function hydrateRelease() {
    try {
      const res = await fetch("https://api.github.com/repos/mawwki/MawGram/releases", {
        headers: { Accept: "application/vnd.github+json" }
      });
      if (!res.ok) return;
      const list = await res.json();
      const rel = Array.isArray(list) ? list[0] : list;
      if (!rel || !rel.tag_name) return;

      const assets = rel.assets || [];
      const setup = assets.find(a => /setup/i.test(a.name) && /\.exe$/i.test(a.name));
      const zip = assets.find(a => /portable/i.test(a.name) && /\.zip$/i.test(a.name))
               || assets.find(a => /\.zip$/i.test(a.name));

      releaseInfo = {
        tag: rel.tag_name,
        setupUrl: setup ? setup.browser_download_url : null,
        setupMb: setup ? (setup.size / 1048576).toFixed(1) : null,
        zipUrl: zip ? zip.browser_download_url : null,
        zipMb: zip ? (zip.size / 1048576).toFixed(1) : null
      };
      renderReleaseMeta();
    } catch {
      /* Offline fallback stays clean */
    }
  }

  async function copyText(str) {
    try {
      if (navigator.clipboard && window.isSecureContext) {
        await navigator.clipboard.writeText(str);
        return true;
      }
    } catch {}
    const ta = document.createElement("textarea");
    ta.value = str;
    ta.style.position = "fixed";
    ta.style.opacity = "0";
    document.body.appendChild(ta);
    ta.select();
    try { document.execCommand("copy"); } catch {}
    document.body.removeChild(ta);
    return true;
  }

  /* --------------------------------------------------------------------------
     8. Init Everything
     -------------------------------------------------------------------------- */
  document.addEventListener("DOMContentLoaded", () => {
    injectClientShapes();

    let savedSeed = "#A6979C";
    try { savedSeed = localStorage.getItem("maw_seed") || "#A6979C"; } catch {}
    applyMd3Seed(savedSeed, false);

    applyLang(lang);
    initRevealAndNav();
    initScroll();
    initGlassMotion();
    initSquigglySlider();
    resetSlideTimer();
    hydrateRelease();

    $("#btn-ru").addEventListener("click", () => applyLang("ru"));
    $("#btn-en").addEventListener("click", () => applyLang("en"));

    // Live MD3E Seed Switcher (persists & re-themes entire site!)
    $$(".seed-dot").forEach(btn => {
      btn.addEventListener("click", () => applyMd3Seed(btn.dataset.seed, true));
    });

    // Style tabs, dots & hover pause
    const protruding = $(".protruding-card");
    if (protruding) {
      protruding.addEventListener("pointerenter", () => { stageHover = true; });
      protruding.addEventListener("pointerleave", () => { stageHover = false; });
    }
    $$(".protruding-tab").forEach((b, i) => b.addEventListener("click", () => {
      setSlide(i);
      resetSlideTimer();
    }));
    $$(".p-dot").forEach((b, i) => b.addEventListener("click", () => {
      setSlide(i);
      resetSlideTimer();
    }));

    // Lightbox triggers + keyboard navigation
    const open0 = () => openLightbox(0);
    const openCur = () => openLightbox(activeSlide);
    $("#desktop-frame").addEventListener("click", open0);
    $("#desktop-frame").addEventListener("keydown", e => { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); open0(); } });
    $("#protruding-viewport").addEventListener("click", openCur);
    $("#protruding-viewport").addEventListener("keydown", e => { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); openCur(); } });

    const dlg = $("#lightbox");
    $("#lb-close").addEventListener("click", () => dlg.close());
    $("#lb-prev").addEventListener("click", () => openLightbox(Number(dlg.dataset.idx || 0) - 1));
    $("#lb-next").addEventListener("click", () => openLightbox(Number(dlg.dataset.idx || 0) + 1));
    dlg.addEventListener("click", e => { if (e.target === dlg) dlg.close(); });
    document.addEventListener("keydown", e => {
      if (!dlg.open) return;
      if (e.key === "ArrowLeft") openLightbox(Number(dlg.dataset.idx || 0) - 1);
      else if (e.key === "ArrowRight") openLightbox(Number(dlg.dataset.idx || 0) + 1);
    });

    // Interactive Liquid Glass mini-composer (Row 1)
    const glassForm = $("#glass-form");
    const glassInput = $("#glass-input");
    const glassBubbles = $("#glass-bubbles");
    if (glassForm && glassInput && glassBubbles) {
      glassForm.addEventListener("submit", e => {
        e.preventDefault();
        const text = glassInput.value.trim() || I18N[lang].gDefaultSend;
        glassInput.value = "";

        const now = new Date();
        const hh = String(now.getHours()).padStart(2, "0");
        const mm = String(now.getMinutes()).padStart(2, "0");

        const bubble = document.createElement("div");
        bubble.className = "g-bubble out new-msg";
        bubble.textContent = text;
        const t = document.createElement("span");
        t.className = "g-time";
        t.textContent = `${hh}:${mm} ✓✓`;
        bubble.appendChild(t);
        glassBubbles.appendChild(bubble);

        while (glassBubbles.children.length > 3) {
          glassBubbles.removeChild(glassBubbles.firstElementChild);
        }
      });
    }

    // Interactive 10-petal Cookie Nav Rail (Row 2)
    $$(".cookie-btn").forEach((btn, i) => {
      btn.addEventListener("click", () => renderFolder(i));
    });

    // Interactive MD3E Spring Toggles
    $$(".md3-toggle").forEach(sw => {
      sw.addEventListener("click", () => {
        sw.setAttribute("aria-checked", String(sw.getAttribute("aria-checked") !== "true"));
      });
    });

    // Copy install.sh with fallback
    const copyBtn = $("#copy-unix");
    async function copyUnix() {
      const cmd = $("#unix-cmd").textContent.trim();
      await copyText(cmd);
      copyBtn.textContent = I18N[lang].copied;
      setTimeout(() => { copyBtn.textContent = I18N[lang].copy; }, 1600);
    }
    copyBtn.addEventListener("click", copyUnix);
    $("#dl-unix-pill").addEventListener("click", e => {
      e.preventDefault();
      copyUnix();
      $("#unix-box").scrollIntoView({ behavior: "smooth", block: "center" });
    });
  });
})();
