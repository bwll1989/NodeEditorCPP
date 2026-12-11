// display web 界面多语言（2026-11-28）——安卓 FlowDisplayer 与 PC Merge-Player 共用
// 源文语言=中文：模板/JS 里的中文串是查表 key，en 词典提供英文译文，缺失回退中文。
// 语言存 localStorage("display.web.lang")，首次访问按浏览器语言自动选择；
// 切换后整页刷新生效（入口：设置浮层「通用」组）。
(function () {
  var LANG_KEY = "display.web.lang";

  function getLang() {
    try {
      var saved = localStorage.getItem(LANG_KEY);
      if (saved === "zh" || saved === "en") return saved;
    } catch (e) { /* 隐私模式等 localStorage 不可用：跟随浏览器 */ }
    var nav = (navigator && navigator.language) || "";
    return nav.toLowerCase().indexOf("en") === 0 ? "en" : "zh";
  }

  /** 翻译：en 查词典（window.I18N_EN），缺失或 zh 返回源文（key=中文源文） */
  function t(zh) {
    if (getLang() !== "en") return zh;
    var dict = window.I18N_EN || {};
    var v = dict[zh];
    return v === undefined ? zh : v;
  }

  /** 带参数：t("共 %1 条", 3) */
  function tf(zh) {
    var s = t(zh);
    for (var i = 1; i < arguments.length; i++) {
      s = s.replace("%" + i, String(arguments[i]));
    }
    return s;
  }

  function setLang(lang) {
    try { localStorage.setItem(LANG_KEY, lang); } catch (e) { /* 忽略 */ }
    location.reload();
  }

  window.WebLang = { getLang: getLang, t: t, tf: tf, setLang: setLang };
})();
