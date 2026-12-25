(function () {
  "use strict";

  var $ = function (sel, root) { return (root || document).querySelector(sel); };
  var $$ = function (sel, root) { return Array.prototype.slice.call((root || document).querySelectorAll(sel)); };

  /* Tabs: click, arrow keys, aria-selected + hidden panels */
  $$("[data-tabs]").forEach(function (group) {
    var tabs = $$('[role="tab"]', group);
    function select(tab) {
      tabs.forEach(function (t) {
        var panel = document.getElementById(t.getAttribute("aria-controls"));
        var on = t === tab;
        t.setAttribute("aria-selected", on ? "true" : "false");
        t.tabIndex = on ? 0 : -1;
        if (panel) panel.hidden = !on;
      });
      tab.focus();
    }
    tabs.forEach(function (tab, i) {
      tab.tabIndex = tab.getAttribute("aria-selected") === "true" ? 0 : -1;
      if (tab.disabled) return;
      tab.addEventListener("click", function () { select(tab); });
      tab.addEventListener("keydown", function (e) {
        var dir = e.key === "ArrowRight" ? 1 : e.key === "ArrowLeft" ? -1 : 0;
        if (!dir) return;
        e.preventDefault();
        var next = tabs[(i + dir + tabs.length) % tabs.length];
        while (next && next.disabled) next = next.parentNode && tabs[(tabs.indexOf(next) + dir + tabs.length) % tabs.length];
        if (next && !next.disabled) select(next);
      });
    });
  });

  /* Segmented controls */
  $$(".cy-segment").forEach(function (group) {
    var buttons = $$(".cy-segment__btn", group);
    buttons.forEach(function (btn) {
      btn.addEventListener("click", function () {
        if (btn.disabled) return;
        buttons.forEach(function (b) { b.setAttribute("aria-pressed", b === btn ? "true" : "false"); });
      });
    });
  });

  /* Copy buttons */
  $$(".cy-copy").forEach(function (btn) {
    btn.addEventListener("click", function () {
      var target = document.getElementById(btn.getAttribute("data-copy-target"));
      if (!target) return;
      var text = (target.textContent || "").trim();
      var done = function () {
        var original = btn.dataset.label || btn.textContent;
        btn.dataset.label = original;
        btn.textContent = "Copied";
        btn.classList.add("is-copied");
        window.setTimeout(function () {
          btn.textContent = original;
          btn.classList.remove("is-copied");
        }, 1600);
      };
      if (navigator.clipboard && navigator.clipboard.writeText) {
        navigator.clipboard.writeText(text).then(done, function () { fallbackCopy(text); done(); });
      } else {
        fallbackCopy(text);
        done();
      }
    });
  });

  function fallbackCopy(text) {
    try {
      var area = document.createElement("textarea");
      area.value = text;
      area.setAttribute("readonly", "");
      area.style.position = "fixed";
      area.style.opacity = "0";
      document.body.appendChild(area);
      area.select();
      document.execCommand("copy");
      document.body.removeChild(area);
    } catch (err) { /* clipboard unavailable; no-op */ }
  }

  /* Indeterminate checkboxes */
  $$("[data-indeterminate]").forEach(function (box) {
    box.indeterminate = true;
  });

  /* Dialog */
  var liveDialog = document.getElementById("live-dialog");
  var openDialog = document.getElementById("open-dialog");
  if (liveDialog && openDialog) {
    openDialog.addEventListener("click", function () {
      if (typeof liveDialog.showModal === "function") liveDialog.showModal();
      else liveDialog.setAttribute("open", "");
    });
    $$("[data-close-dialog]", liveDialog).forEach(function (btn) {
      btn.addEventListener("click", function () {
        if (typeof liveDialog.close === "function") liveDialog.close();
        else liveDialog.removeAttribute("open");
      });
    });
    liveDialog.addEventListener("click", function (e) {
      if (e.target === liveDialog) {
        if (typeof liveDialog.close === "function") liveDialog.close();
        else liveDialog.removeAttribute("open");
      }
    });
  }

  /* Toasts */
  var toaster = document.getElementById("toaster");
  function dismiss(btn) {
    var toast = btn.closest(".cy-toast");
    if (toast && toast.parentNode) toast.parentNode.removeChild(toast);
  }
  $$(".cy-toast__dismiss").forEach(function (btn) {
    btn.addEventListener("click", function () { dismiss(btn); });
  });
  var showToast = document.getElementById("show-toast");
  if (showToast && toaster) {
    showToast.addEventListener("click", function () {
      var toast = document.createElement("div");
      toast.className = "cy-toast cy-toast--success";
      toast.setAttribute("role", "status");
      toast.innerHTML =
        '<span class="cy-toast__icon" aria-hidden="true">✓</span>' +
        '<div class="cy-toast__content"><span class="cy-toast__title">Copied</span>' +
        '<span>Install command is on the clipboard.</span></div>' +
        '<button class="cy-toast__dismiss" type="button" aria-label="Dismiss">&times;</button>';
      var close = $(".cy-toast__dismiss", toast);
      close.addEventListener("click", function () { dismiss(close); });
      toaster.appendChild(toast);
      window.setTimeout(function () { dismiss(close); }, 4000);
    });
  }

  /* Motion replay */
  var chip = document.getElementById("motion-chip");
  var replay = document.getElementById("replay-motion");
  if (chip && replay) {
    replay.addEventListener("click", function () {
      chip.classList.remove("cy-cut-enter");
      void chip.offsetWidth;
      chip.classList.add("cy-cut-enter");
    });
  }

  /* Textarea counter */
  var note = document.getElementById("f-note");
  var noteCount = document.getElementById("f-note-count");
  if (note && noteCount) {
    var updateCount = function () {
      noteCount.textContent = note.value.length + " / 180";
    };
    note.addEventListener("input", updateCount);
    updateCount();
  }

  /* Footer year */
  $$("[data-year]").forEach(function (el) {
    el.textContent = String(new Date().getFullYear());
  });

  /* Contents highlight */
  var sideLinks = $$(".docs-side a");
  var sections = sideLinks
    .map(function (a) { return document.querySelector(a.getAttribute("href")); })
    .filter(Boolean);
  if (sideLinks.length && "IntersectionObserver" in window) {
    var setCurrent = function (id) {
      sideLinks.forEach(function (a) {
        a.classList.toggle("is-current", a.getAttribute("href") === "#" + id);
      });
    };
    var observer = new IntersectionObserver(function (entries) {
      entries.forEach(function (entry) {
        if (entry.isIntersecting) setCurrent(entry.target.id);
      });
    }, { rootMargin: "-20% 0px -70% 0px", threshold: 0 });
    sections.forEach(function (section) { observer.observe(section); });
  }
})();
