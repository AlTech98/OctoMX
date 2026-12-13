// SPDX-License-Identifier: GPL-3.0-or-later
// website/js/site.js: octomx.com. The page is complete without this file; it only adds the download
// button for the visitor's system, Copy buttons, the screenshot tabs and the moving OctoMX window.
// It makes no request and stores nothing.
(function () {
  "use strict";
  var doc = document, root = doc.documentElement;
  root.classList.add("js");
  var reduce = window.matchMedia ? window.matchMedia("(prefers-reduced-motion: reduce)") : { matches: false };

  function $(sel, el) { return (el || doc).querySelector(sel); }
  function $$(sel, el) { return Array.prototype.slice.call((el || doc).querySelectorAll(sel)); }

  // ------------------------------------------------------------------ the visitor's system
  function detectOS() {
    var ua = navigator.userAgent || "", p = "";
    if (navigator.userAgentData && navigator.userAgentData.platform) p = navigator.userAgentData.platform;
    else p = navigator.platform || "";
    var s = (p + " " + ua).toLowerCase();
    if (/android|iphone|ipad|ipod|cros/.test(s)) return null;
    if (/win/.test(s)) return "windows";
    if (/mac/.test(s)) return (navigator.maxTouchPoints || 0) > 1 ? null : "macos";
    if (/linux|x11|bsd/.test(s)) return "linux";
    return null;
  }
  var NAMES = { windows: "Windows", linux: "Linux", macos: "macOS" };
  (function heroButton() {
    var a = $("#hero-dl"), os = detectOS();
    if (!a || !os) return;
    var url = a.getAttribute("data-" + os + "-url"), size = a.getAttribute("data-" + os + "-size");
    if (!url) return;
    a.setAttribute("href", url);
    $(".cta-text", a).textContent = "Download for " + NAMES[os];
    $(".cta-sub", a).textContent = "Version " + a.getAttribute("data-version") + ", " + size;
    var pkg = $("#dl-" + os);
    if (pkg) pkg.classList.add("mine");
  })();

  // ------------------------------------------------------------------ Copy buttons for the checksums
  $$(".btn-copy").forEach(function (b) {
    b.hidden = false;
    b.addEventListener("click", function () {
      var text = b.getAttribute("data-copy"), label = $(".btn-in", b);
      function done(ok) {
        label.textContent = ok ? "Copied" : "Select it";
        b.classList.toggle("ok", ok);
        setTimeout(function () { label.textContent = "Copy"; b.classList.remove("ok"); }, 1800);
      }
      if (navigator.clipboard && navigator.clipboard.writeText) {
        navigator.clipboard.writeText(text).then(function () { done(true); }, function () { done(selectSha(b)); });
      } else done(selectSha(b));
    });
  });
  function selectSha(b) {
    var f = b.parentNode.querySelector(".sha-value, .cmd-value");
    if (!f || !window.getSelection) return false;
    var r = doc.createRange(); r.selectNodeContents(f);
    var s = window.getSelection(); s.removeAllRanges(); s.addRange(r);
    try { return doc.execCommand("copy"); } catch (e) { return false; }
  }

  // ------------------------------------------------------------------ screenshot tabs
  (function tabs() {
    var list = $(".shot-tabs");
    if (!list) return;
    var tabs = $$("[role=tab]", list);
    list.hidden = false;
    function select(i, focus) {
      tabs.forEach(function (t, k) {
        var on = k === i, panel = doc.getElementById(t.getAttribute("aria-controls"));
        t.setAttribute("aria-selected", on ? "true" : "false");
        t.tabIndex = on ? 0 : -1;
        panel.classList.toggle("off", !on);
        panel.setAttribute("aria-hidden", on ? "false" : "true");
        if (on) { var img = $("img", panel); if (img) img.loading = "eager"; }
      });
      if (focus) tabs[i].focus();
    }
    tabs.forEach(function (t, i) {
      t.addEventListener("click", function () { select(i, false); });
      t.addEventListener("keydown", function (e) {
        var k = e.key, n = tabs.length, j = -1;
        if (k === "ArrowRight") j = (i + 1) % n;
        else if (k === "ArrowLeft") j = (i - 1 + n) % n;
        else if (k === "Home") j = 0;
        else if (k === "End") j = n - 1;
        if (j >= 0) { e.preventDefault(); select(j, true); }
      });
    });
    select(1, false);
  })();

  // ------------------------------------------------------------------ the moving OctoMX window
  var mx = $("#mx");
  if (!mx) return;
  var staticHTML = mx.innerHTML, stepsEl = $("#steps");
  var clock = 0, last = 0, visible = true, timers = [], rafId = 0, run = 0;

  function frame(t) {
    var dt = last ? Math.min(t - last, 100) : 16;
    last = t;
    if (visible && !doc.hidden) clock += dt;
    var due = timers.filter(function (x) { return x.at <= clock; });
    timers = timers.filter(function (x) { return x.at > clock; });
    due.forEach(function (x) { x.fn(); });
    rafId = requestAnimationFrame(frame);
  }
  function sleep(ms, token) {
    return new Promise(function (res, rej) {
      timers.push({ at: clock + ms, fn: function () { token === run ? res() : rej("stop"); } });
    });
  }
  if ("IntersectionObserver" in window) {
    new IntersectionObserver(function (es) { visible = es[0].isIntersecting; }, { threshold: 0.05 }).observe(mx);
  }

  function el(tag, cls, text) {
    var e = doc.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }
  function row(cells, cls, grid) {
    var r = el("div", "mx-row " + (grid || "mx-grid") + (cls ? " " + cls : ""));
    cells.forEach(function (c) {
      var s = el("span", c.c || "");
      if (c.tree !== undefined) {
        s.className = (c.c || "") + " f";
        s.appendChild(el("i", "tree " + c.tree));
        s.appendChild(doc.createTextNode(c.t));
      } else s.textContent = c.t;
      r.appendChild(s);
    });
    return r;
  }
  function setStep(n) {
    $$("li", stepsEl).forEach(function (li) {
      var k = +li.getAttribute("data-step");
      li.classList.toggle("on", k === n);
      li.classList.toggle("done", k < n);
    });
  }

  var RESULTS = [
    { id: "a", f: "Big_Buck_Bunny_720p_h264.mov", s: "397 MB", n: "BT", st: "14 peers", c: "g" },
    { id: "b", f: "Big Buck Bunny.mp4", s: "263 MB", n: "eD2k", st: "1 source", c: "o" },
    { m: "a", f: "Big_Buck_Bunny_720p_h264.mov", s: "397 MB", n: "eD2k", net: "BT+eD2k", st: "2 sources" },
    { id: "c", f: "big_buck_bunny_480p_stereo.avi", s: "149 MB", n: "BT", st: "6 peers", c: "g" },
    { id: "d", f: "BigBuckBunny_328", s: "470 MB", n: "Web", st: "1 source", c: "g" },
    { m: "b", f: "Big Buck Bunny.mp4", s: "263 MB", n: "Kad", net: "eD2k+Kad", st: "2 sources" },
    { m: "a", f: "Big_Buck_Bunny_720p_h264.mov", s: "397 MB", n: "Kad", net: "BT+eD2k+Kad", st: "3 sources" },
    { id: "e", f: "Big_Buck_Bunny_320x180_IPod5G.mp4", s: "61.7 MB", n: "Gnutella", st: "3 sources", c: "g" },
    { m: "c", f: "big_buck_bunny_480p_stereo.avi", s: "149 MB", n: "eD2k", net: "BT+eD2k", st: "2 sources" },
    { id: "f", f: "Big Buck Bunny.en.srt", s: "140 B", n: "eD2k", st: "1 source", c: "o" },
    { m: "e", f: "Big_Buck_Bunny_320x180_IPod5G.mp4", s: "61.7 MB", n: "Kad", net: "Kad+Gnutella", st: "4 sources" }
  ];
  var KIDS = [["big_buck_bunny_720p_h264.mov", "BT", "14 peers", "g"], ["Big_Buck_Bunny_720p_h264.mov", "eD2k", "1 source", "o"], ["Big_Buck_Bunny_720p_h264.mov", "Kad", "1 source", "o"]];
  var SOURCES = [
    { name: "BitTorrent swarm", net: "BT", w: 0.42, kb: 190 },
    { name: "eD2k source", net: "eD2k", w: 0.18, kb: 70 },
    { name: "Kad source", net: "Kad", w: 0.14, kb: 55 },
    { name: "Web mirror", net: "HTTP", w: 0.26, kb: 120 }
  ];
  var BLOCKS = 40;

  function scale() { var w = mx.getBoundingClientRect().width; return w / mx.offsetWidth || 1; }
  function cursorTo(target, dx, dy) {
    var c = $("#mx-cursor"), k = scale(), a = mx.getBoundingClientRect(), b = target.getBoundingClientRect();
    var x = (b.left - a.left) / k + (dx || 20), y = (b.top - a.top) / k + (dy || 9);
    c.style.opacity = "1";
    c.style.transform = "translate(" + x + "px," + y + "px)";
  }

  async function loop(token) {
    var rows = $("#mx-rows"), q = $("#mx-q"), go = $("#mx-go"), st1 = $("#mx-st1"), st2 = $("#mx-st2");
    var tS = $("#mx-tab-search"), tT = $("#mx-tab-transfers"), pS = $("#mx-search"), pT = $("#mx-transfers");
    var cursor = $("#mx-cursor");
    for (;;) {
      // ---- reset: an empty search page
      mx.classList.add("fade");
      await sleep(380, token);
      rows.textContent = ""; q.textContent = ""; $("#mx-trows").textContent = "";
      tS.classList.add("is-on"); tT.classList.remove("is-on"); pS.classList.add("is-on"); pT.classList.remove("is-on");
      st1.textContent = "Ready"; st2.textContent = "Downloaded 0 B";
      cursor.style.transition = "none"; cursor.style.opacity = "0"; cursor.style.transform = "translate(560px,250px)";
      void cursor.offsetWidth; cursor.style.transition = "";
      setStep(0);
      mx.classList.remove("fade");
      await sleep(700, token);
      // ---- type the query and search
      var text = "big buck bunny";
      for (var i = 1; i <= text.length; i++) { q.textContent = text.slice(0, i); await sleep(55 + Math.random() * 70, token); }
      await sleep(260, token);
      go.classList.add("is-press"); await sleep(150, token); go.classList.remove("is-press");
      st1.textContent = "Searching every network";
      setStep(1);
      await sleep(500, token);
      // ---- answers arrive; the same file merges into one row
      var byId = {}, count = 0;
      for (var r = 0; r < RESULTS.length; r++) {
        var d = RESULTS[r];
        if (!d.m) {
          var nr = row([{ t: d.f, tree: "" }, { t: d.s, c: "r" }, { t: d.n, c: "net" }, { t: d.st, c: d.c }], "in");
          rows.appendChild(nr); byId[d.id] = nr; count++;
          st1.textContent = count + " results shown";
        } else {
          var tgt = byId[d.m], tmp = row([{ t: d.f, tree: "" }, { t: d.s, c: "r" }, { t: d.n }, { t: "1 source", c: "o" }], "in");
          tgt.parentNode.insertBefore(tmp, tgt.nextSibling);
          if (d.m === "a" && d.n === "eD2k") setStep(2);
          await sleep(420, token);
          tmp.classList.add("merging");
          var net = $(".net", tgt);
          net.textContent = d.net; net.classList.remove("flash"); void net.offsetWidth; net.classList.add("flash");
          $("i.tree", tgt).className = "tree plus";
          var stc = tgt.lastChild; stc.textContent = d.st; stc.className = "g";
          (function (t) { setTimeout(function () { if (t.parentNode) t.parentNode.removeChild(t); }, 520); })(tmp);
        }
        await sleep(d.m ? 420 : 300 + Math.random() * 240, token);
      }
      st1.textContent = count + " results shown";
      await sleep(500, token);
      // ---- open the merged row: where it was found
      var a = byId.a;
      $("i.tree", a).className = "tree minus";
      for (var k = 0; k < KIDS.length; k++) {
        var kr = row([{ t: KIDS[k][0], tree: k === KIDS.length - 1 ? "end" : "line" }, { t: "397 MB", c: "r" }, { t: KIDS[k][1] }, { t: KIDS[k][2], c: KIDS[k][3] }], "kid in");
        var after = a; for (var z = 0; z < k; z++) after = after.nextSibling;
        a.parentNode.insertBefore(kr, after.nextSibling);
        await sleep(110, token);
      }
      await sleep(900, token);
      // ---- double-click it
      cursorTo($(".f", a), 60, 6);
      await sleep(900, token);
      a.classList.add("is-sel");
      await sleep(260, token);
      a.classList.add("dbl");
      st1.textContent = "Download started: Big_Buck_Bunny_720p_h264.mov";
      await sleep(900, token);
      cursorTo(tT, 40, 7);
      await sleep(850, token);
      tT.classList.add("is-press"); await sleep(140, token); tT.classList.remove("is-press");
      // ---- Transfers: one download, fed by several networks
      tS.classList.remove("is-on"); tT.classList.add("is-on"); pS.classList.remove("is-on"); pT.classList.add("is-on");
      cursor.style.opacity = "0";
      setStep(3);
      await transfer(token, st1, st2);
      await sleep(2600, token);
    }
  }

  async function transfer(token, st1, st2) {
    var tr = $("#mx-trows");
    var main = row([{ t: "Big_Buck_Bunny_720p_h264.mov", tree: "minus" }, { t: "BT+eD2k+Kad+HTTP" }, { t: "397 MB", c: "r" }, { t: "" }, { t: "", c: "r" }], "is-green in", "mx-grid-t");
    var mapCell = main.children[3], rateCell = main.children[4];
    var map = el("span", "map"), blocks = [];
    for (var i = 0; i < BLOCKS; i++) { var b = el("i"); map.appendChild(b); blocks.push(b); }
    var pct = el("b", null, "0%"); map.appendChild(pct);
    mapCell.appendChild(map);
    tr.appendChild(main);
    var kids = SOURCES.map(function (s, k) {
      var r = row([{ t: s.name, tree: k === SOURCES.length - 1 ? "end" : "line" }, { t: s.net }, { t: "", c: "r" }, { t: "Connecting", c: "y" }, { t: "", c: "r" }], "kid in", "mx-grid-t");
      tr.appendChild(r);
      return r;
    });
    var done1 = row([{ t: "ubuntu-24.04-desktop-amd64.iso", tree: "" }, { t: "BT" }, { t: "5.7 GB", c: "r" }, { t: "Complete", c: "b" }, { t: "", c: "r" }], "is-done in", "mx-grid-t");
    var done2 = row([{ t: "debian-13.0.0-amd64-netinst.iso", tree: "" }, { t: "BT+HTTP" }, { t: "754 MB", c: "r" }, { t: "Complete", c: "b" }, { t: "", c: "r" }], "is-done in", "mx-grid-t");
    tr.appendChild(done1); tr.appendChild(done2);
    st1.textContent = "1 download from 4 sources";
    await sleep(500, token);
    kids.forEach(function (r) { var c = r.children[3]; c.textContent = "Transferring"; c.className = "g"; });
    var state = blocks.map(function () { return 0; }); // 0 missing, 1 arriving, 2 verified
    var verified = 0, httpNext = 0, got = SOURCES.map(function () { return 0; });
    var lastRate = 0;
    while (verified < BLOCKS) {
      // each source asks for one missing block; the web mirror reads ranges from the front
      var free = []; state.forEach(function (s, k) { if (s === 0) free.push(k); });
      if (free.length) {
        var roll = Math.random(), acc = 0, si = 0;
        for (var s = 0; s < SOURCES.length; s++) { acc += SOURCES[s].w; if (roll <= acc) { si = s; break; } }
        var pick;
        if (SOURCES[si].net === "HTTP") { while (httpNext < BLOCKS && state[httpNext] !== 0) httpNext++; pick = httpNext < BLOCKS ? httpNext : free[0]; }
        else pick = free[Math.floor(Math.random() * free.length)];
        state[pick] = 1; blocks[pick].className = "a"; got[si]++;
        (function (p) {
          timers.push({ at: clock + 380 + Math.random() * 260, fn: function () {
            state[p] = 2; blocks[p].className = "v"; verified++;
          } });
        })(pick);
      }
      var p = Math.round(100 * verified / BLOCKS);
      pct.textContent = p + "%";
      if (clock - lastRate > 500) {
        lastRate = clock;
        var tot = 0;
        kids.forEach(function (r, k) {
          var kb = Math.round(SOURCES[k].kb * (0.75 + Math.random() * 0.5)); tot += kb;
          r.children[4].textContent = kb + " KB/s";
          r.children[2].textContent = Math.round(got[k] * 9.9) + " MB";
        });
        rateCell.textContent = tot + " KB/s";
        st2.textContent = "Downloaded " + Math.round(397 * verified / BLOCKS) + " MB";
      }
      await sleep(free.length ? 125 : 60, token);
    }
    // complete: every block is on the disk and verified
    pct.textContent = "100%";
    await sleep(250, token);
    setStep(4);
    for (var v = 0; v < BLOCKS; v += 4) {
      for (var w = v; w < v + 4 && w < BLOCKS; w++) blocks[w].className = "a";
      await sleep(28, token);
      for (w = v; w < v + 4 && w < BLOCKS; w++) blocks[w].className = "v";
    }
    main.classList.remove("is-green"); main.classList.add("is-done");
    mapCell.textContent = ""; mapCell.className = "b"; mapCell.textContent = "Complete";
    rateCell.textContent = "";
    kids.forEach(function (r) { r.children[3].textContent = "Complete"; r.children[3].className = "b"; r.children[4].textContent = ""; });
    st1.textContent = "1 download complete, every block verified";
    st2.textContent = "Downloaded 397 MB";
  }

  function start() {
    if (reduce.matches) return;
    run++;
    var token = run;
    if (!rafId) { last = 0; rafId = requestAnimationFrame(frame); }
    loop(token).catch(function () {});
  }
  function stop() {
    run++;
    timers = [];
    if (rafId) { cancelAnimationFrame(rafId); rafId = 0; }
    mx.innerHTML = staticHTML;
    mx.classList.remove("fade");
    setStep(0);
  }
  if (reduce.addEventListener) reduce.addEventListener("change", function () { if (reduce.matches) stop(); else start(); });
  start();
})();
