/**
 * 切换右侧页面时保持左侧导航滚动位置。
 * Material 默认会把当前项滚入视野，并在整页跳转后丢失 scrollTop。
 */
(function () {
  var KEY = "flow-help-sidebar-scroll";
  var SEL = ".md-sidebar--primary .md-sidebar__scrollwrap";

  function scrollEl() {
    return document.querySelector(SEL);
  }

  function save() {
    var el = scrollEl();
    if (!el) return;
    try {
      sessionStorage.setItem(KEY, String(el.scrollTop));
    } catch (e) {}
  }

  function restore() {
    var el = scrollEl();
    if (!el) return false;
    var raw = null;
    try {
      raw = sessionStorage.getItem(KEY);
    } catch (e) {
      return false;
    }
    if (raw === null) return false;
    var top = parseInt(raw, 10);
    if (isNaN(top)) return false;
    el.scrollTop = top;
    return true;
  }

  function restoreHard() {
    if (!restore()) return;
    // Material 初始化后可能再次 scrollIntoView，短时间反复写回
    var n = 0;
    var id = setInterval(function () {
      restore();
      if (++n >= 24) clearInterval(id);
    }, 16);
  }

  document.addEventListener(
    "click",
    function (ev) {
      var a = ev.target && ev.target.closest ? ev.target.closest("a") : null;
      if (!a || !a.getAttribute("href")) return;
      // 仅站内链接
      var href = a.getAttribute("href");
      if (href.charAt(0) === "#" || href.indexOf("javascript:") === 0) return;
      save();
    },
    true
  );

  window.addEventListener("beforeunload", save);
  window.addEventListener("pagehide", save);

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", restoreHard);
  } else {
    restoreHard();
  }
})();
