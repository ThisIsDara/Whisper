/* ---------- reveal on scroll ---------- */

const io = new IntersectionObserver(
  (es) => es.forEach((e) => e.isIntersecting && e.target.classList.add("in")),
  { threshold: 0.12 }
);

document.querySelectorAll(".reveal").forEach((el) => io.observe(el));

/* ---------- language ---------- */

// English stays in the markup so the page is complete without JavaScript.
// Every entry below replaces the element carrying the matching data-i18n key;
// the English value is cached first and restored when switching back.
const faCopy = {
  docTitle: 'Whisper | کلاینت بومی چت برای Kick',
  docDescription:
    'Whisper یک کلاینت دسکتاپ بومی برای kick.com است. ایموت‌های Kick و 7TV، تب‌ها، مدیریت و بدون مرورگر توکار.',
  navPrimary: 'اصلی',
  navFeatures: 'امکانات',
  navNative: 'بومی',
  navBackAria: 'همهٔ پروژه‌ها',
  navBack: 'پروژه‌ها',
  navSupportTitle: 'حمایت از من',
  navSupport: 'حمایت',
  navDownload: 'دانلود',
  heroBadge: 'رایگان · ویندوز ۱۰/۱۱ · بدون مرورگر',
  heroTitle: 'چت زندهٔ Kick،<br>بدون <span class="accent">مرورگر</span>',
  heroLede:
    'هر کانالی را باز کنید و چت را با ایموت‌های متحرک 7TV بخوانید. پیام را با <span class="key">@</span> شروع کنید تا کسی را منشن کنید، یا <span class="key">Tab</span> بزنید تا ایموت را کامل کنید. سریع، بومی و سر راهتان نیست.',
  heroDownload: 'دانلود برای ویندوز',
  heroGithub: 'مشاهده در GitHub',
  heroNote: 'نصب برای هر کاربر · بدون ادمین · بدون تلمتری',
  shotAlt: 'Whisper در حال نمایش چت زنده، ایموت‌های متحرک و پیشنهاد منشن',
  statBrowsers: 'مرورگر توکار',
  statEmotes: 'ایموت‌های متحرک',
  statStack: 'C++ و QML',
  nativeTitle: 'بومی از پایه',
  nativeSub: 'C++ و Qt 6/QML. نه Electron، نه Chromium، نه WebView.',
  nativeSource: 'مشاهدهٔ سورس در GitHub',
  nativeBug: 'گزارش باگ',
  featuresTitle: 'هر چیزی که چت لازم دارد،<br>هیچ چیزی که ندارد',
  featuresSub: 'باز کنید، بخوانید، بنویسید، مدیریت کنید.',
  card1Alt: 'تایپ یک منشن در کادر نوشتن Whisper',
  card1Title: 'منشن‌ها و تکمیل ایموت',
  card1Text:
    'با <span class="key">@</span> افراد اخیر چت را ببینید، با <span class="key">:</span> انتخابگر ایموت را باز کنید، یا فقط <span class="key">Tab</span> بزنید تا ایموتی که شروع کرده‌اید کامل شود.',
  card2Alt: 'ردیف‌های چت Whisper با ایموت‌ها و نشان‌های نقش',
  card2Title: 'ایموت‌ها و نشان‌ها',
  card2Text:
    'ایموت‌های کانال Kick و مجموعه‌های سراسری 7TV، شامل WebP متحرک. نشان‌های نقش، رنگ هویت، پاسخ‌ها و پیام‌های سنجاق‌شده، همه درون‌خط.',
  card3Title: 'تب‌ها و مدیریت',
  card3Text:
    'چند کانال را با نشانگر پیام‌های خوانده‌نشده باز نگه دارید. وقتی وارد شده‌اید، حذف، تایم‌اوت، بن یا آن‌بن کنید.',
  card4Title: 'به شکل‌دهی Whisper کمک کنید',
  card4Text:
    'باگی پیدا کرده‌اید، ایده‌ای دارید یا فقط می‌خواهید چیزی بگویید؟ یک ایشو در GitHub باز کنید.',
  card4Bug: 'گزارش باگ',
  card4Feedback: 'ارسال بازخورد',
  card4Feature: 'درخواست قابلیت',
  supportTitle: 'Whisper رایگان است و رایگان می‌ماند',
  supportSub: 'اگر در وقتتان صرفه‌جویی می‌کند، می‌توانید برای نسخهٔ بعدی کمک کنید.',
  supportMe: 'حمایت از من',
  sponsor: 'حمایت مالی در GitHub',
  footAll: 'همهٔ پروژه‌ها',
  footReleases: 'نسخه‌ها',
  footSource: 'سورس',
  footIssues: 'ایشوها',
  footProfile: 'پروفایل',
  footLegal:
    'کلاینت غیررسمی Kick، وابسته به Kick نیست · Qt تحت LGPLv3 · فایل THIRD-PARTY-NOTICES.txt در مخزن را ببینید',
};

const langNodes = Array.from(document.querySelectorAll("[data-i18n]"), (el) => ({
  el,
  key: el.dataset.i18n,
  en: el.innerHTML,
}));

const langAttrs = [];
for (const el of document.querySelectorAll("[data-i18n-attr]")) {
  for (const spec of el.dataset.i18nAttr.split(",")) {
    const [attr, key] = spec.split(":");
    langAttrs.push({ el, attr, key, en: el.getAttribute(attr) });
  }
}

const metaDescription = document.querySelector('meta[name="description"]');
const enTitle = document.title;
const enDescription = metaDescription ? metaDescription.content : "";

function applyLanguage(lang) {
  const fa = lang === "fa";
  const root = document.documentElement;
  root.lang = fa ? "fa" : "en";
  root.dir = fa ? "rtl" : "ltr";

  for (const { el, key, en } of langNodes) {
    el.innerHTML = fa && faCopy[key] !== undefined ? faCopy[key] : en;
  }

  for (const { el, attr, key, en } of langAttrs) {
    el.setAttribute(attr, fa && faCopy[key] !== undefined ? faCopy[key] : en);
  }

  document.title = fa && faCopy.docTitle ? faCopy.docTitle : enTitle;
  if (metaDescription) {
    metaDescription.content = fa && faCopy.docDescription ? faCopy.docDescription : enDescription;
  }

  const toggle = document.querySelector("[data-lang-toggle]");
  if (toggle) {
    const label = toggle.querySelector(".lang__label");
    if (label) label.textContent = fa ? "EN" : "فا";
    toggle.setAttribute("lang", fa ? "en" : "fa");
    toggle.setAttribute("aria-label", fa ? "تغییر به انگلیسی" : "Switch to Farsi");
    toggle.setAttribute("title", fa ? "نمایش این سایت به انگلیسی" : "Show this site in Farsi");
  }
}

let savedLanguage = null;
try {
  const param = new URLSearchParams(location.search).get("lang");
  savedLanguage = param || localStorage.getItem("site-lang");
  if (param === "fa" || param === "en") localStorage.setItem("site-lang", param);
} catch (e) {}

const initialLanguage = savedLanguage === "fa" ? "fa" : "en";
applyLanguage(initialLanguage);

const languageToggle = document.querySelector("[data-lang-toggle]");
if (languageToggle) {
  languageToggle.addEventListener("click", () => {
    const next = document.documentElement.lang === "fa" ? "en" : "fa";
    applyLanguage(next);
    try {
      localStorage.setItem("site-lang", next);
    } catch (e) {}
  });
}
