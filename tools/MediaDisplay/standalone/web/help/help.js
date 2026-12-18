/* ============================================================================
   help/help.js —— MergePlayer 独立帮助页（help/index.html）逻辑
   - 读取 ?doc=<name>.md 选择文档（白名单三份），默认 guide.md
   - 本地 marked 渲染 markdown，标题按 GitHub slug 规则生成 id，
     使文档正文「目录」里的 [](#...) 锚点与左侧目录共用同一套 id
   - 文档内 .md 链接就地切换、原文新窗口、语言切换、回到顶部
   - 全本地资源，断网可用；内容来自随包文档而非用户输入，v-html 可控
   ========================================================================== */
(function () {
  "use strict";
  const { createApp, ref, computed, nextTick } = Vue;

  // 随包帮助文档白名单（与 docs/ 及 CMake 同步规则一致）
  const DOCS = [
    { file: "guide.md", label: "使用帮助" },
    { file: "display-standalone-api.md", label: "HTTP 接口" },
    { file: "display-deployment.md", label: "部署指南" }
  ];
  const ALLOWED = new Set(DOCS.map((d) => d.file));
  const DEFAULT_DOC = "guide.md";

  // ---- i18n：复用编排台 WebLang（i18n.js / i18n-en.js）----------------------
  const W = window.WebLang || { t: (s) => s, tf: (s) => s, setLang: () => {} };
  const t = (s) => W.t(s);

  // 全局错误条：脚本崩溃也可见（headless 排障）
  window.addEventListener("error", (e) => {
    const bar = document.getElementById("err-bar");
    if (bar) { bar.textContent = `JS error: ${e.message}`; bar.hidden = false; }
  });

  // GitHub 风格 slug：小写、去标点（含中文全角）、空白转 '-'。
  // 与文档正文「目录」里的 [](#...) 锚点同源：标题 "1. 认识 MergePlayer"
  // → "1-认识-mergeplayer"，"4. 快速上手：独立模式…" → "4-快速上手独立模式…"。
  function slugify(text) {
    return String(text).trim().toLowerCase()
      .replace(/[`~!@#$%^&*()_+=[\]{};:'",.<>/?\\|·—–：、，。！？；（）《》「」『』【】“”‘’]/g, "")
      .replace(/[\s]+/g, "-")                                   // 空白 → '-'
      .replace(/-+/g, "-").replace(/^-|-$/g, "");               // 折叠/去首尾 '-'
  }

  createApp({
    setup() {
      const curDoc = ref(DEFAULT_DOC);
      const status = ref("");
      const statusBad = ref(false);
      const contentEl = ref(null);
      const tocEl = ref(null);

      function docFromUrl() {
        const name = new URLSearchParams(location.search).get("doc") || DEFAULT_DOC;
        return ALLOWED.has(name) ? name : DEFAULT_DOC;
      }

      /** 从渲染后的 h2/h3 生成左侧目录；id 与文档内锚点规则一致。 */
      function buildToc() {
        const nav = tocEl.value, art = contentEl.value;
        if (!nav || !art) return;
        nav.innerHTML = "";
        const title = document.createElement("div");
        title.className = "toc-title";
        title.textContent = t("目录");
        nav.appendChild(title);
        art.querySelectorAll("h2, h3").forEach((h) => {
          if (!h.id) h.id = slugify(h.textContent.trim());
          const a = document.createElement("a");
          a.href = `#${h.id}`;
          a.className = h.tagName === "H3" ? "toc-h3" : "";
          a.textContent = h.textContent.trim();
          nav.appendChild(a);
        });
      }

      /** 拉取并渲染当前文档。 */
      async function load() {
        status.value = t("加载中…");
        statusBad.value = false;
        try {
          const resp = await fetch(curDoc.value, { cache: "no-store" });
          if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
          const md = await resp.text();
          if (window.marked) {
            contentEl.value.innerHTML = window.marked.parse(md, { gfm: true, breaks: false });
          } else {
            contentEl.value.textContent = md;
            statusBad.value = true;
            status.value = t("Markdown 渲染库未加载，显示原文");
          }
          status.value = "";
          nextTick(buildToc);
        } catch (e) {
          statusBad.value = true;
          status.value = W.tf("帮助文档加载失败：%1", e.message || String(e));
        }
      }

      /** 切换文档：就地换 URL 参数 + 重渲染，不整页刷新。 */
      function switchDoc(name) {
        if (!ALLOWED.has(name) || name === curDoc.value) return;
        curDoc.value = name;
        history.replaceState(null, "", `?doc=${encodeURIComponent(name)}`);
        contentEl.value && (contentEl.value.scrollTop = 0);
        window.scrollTo({ top: 0 });
        load();
      }

      /** 正文交互：截图点击放大；链接 .md 就地切换 / #锚点平滑滚动。 */
      function onContentClick(e) {
        if (e.target.tagName === "IMG") {
          window.open(e.target.src, "_blank", "noopener,noreferrer");
          return;
        }
        const a = e.target.closest && e.target.closest("a");
        if (!a) return;
        const href = a.getAttribute("href") || "";
        if (/\.md(?:$|[?#])/.test(href)) {
          e.preventDefault();
          const name = href.split(/[?#]/)[0];
          if (ALLOWED.has(name)) switchDoc(name);
          return;
        }
        if (href.startsWith("#")) {
          e.preventDefault();
          const el = document.getElementById(decodeURIComponent(href.slice(1)));
          if (el) el.scrollIntoView({ behavior: "smooth", block: "start" });
        }
      }

      function openRaw() {
        window.open(curDoc.value, "_blank", "noopener,noreferrer");
      }
      function switchLang() {
        W.setLang(W.getLang() === "en" ? "zh" : "en"); // setLang 内部整页 reload
      }
      function toTop() {
        window.scrollTo({ top: 0, behavior: "smooth" });
      }

      nextTick(() => {
        curDoc.value = docFromUrl();
        load();
      });

      return {
        t, docTabs: DOCS, curDoc, status, statusBad, contentEl, tocEl,
        switchDoc, onContentClick, openRaw, switchLang, toTop
      };
    }
  }).mount("#app");
})();
