// Run synchronously on both tools. Restore controls and draw the same chips
// and slider fills before first paint that the modules use after startup.
const LizardControls = (() => {
  const $ = (id) => document.getElementById(id);
  const presets = new URLSearchParams(location.search);
  const send = document.body.classList.contains("sender"), page = send ? "send" : "recv";
  function remember(details, key) {
    try { const v = localStorage.getItem(key); if (v !== null) details.open = v === "1"; } catch {}
    details.addEventListener("toggle", () => { try { localStorage.setItem(key, details.open ? "1" : "0"); } catch {} });
  }

  // URL values last for one load. User changes update the saved preference.
  function persist(el, key) {
    const apply = (v) => {
      if (v === null) return;
      if (el.tagName === "SELECT" && ![...el.options].some((o) => o.value === v && (!o.disabled || o.hidden))) return;
      el.value = v;
    };
    try { apply(localStorage.getItem(key)); } catch {}
    apply(presets.get(el.id));
    el.addEventListener("change", () => { try { localStorage.setItem(key, el.value); } catch {} });
  }

  // ai: slider(el): a range input's fill (ui.css input[type=range], the apps' Bar) kept at its value: --f, the value's
  // ai: fraction of its range, set at each input and at each assignment of value by a page (an own-property setter over
  // ai: the prototype's), so a value a page sets fills as one dragged does.
  function slider(el) {
    const d = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value");
    const fill = () => { const lo = +el.min || 0, hi = el.max === "" ? 100 : +el.max, v = +d.get.call(el); el.style.setProperty("--f", String(hi > lo ? Math.max(0, Math.min(1, (v - lo) / (hi - lo))) : 0)); };
    Object.defineProperty(el, "value", { configurable: true, get() { return d.get.call(this); }, set(v) { d.set.call(this, v); fill(); } });
    el.addEventListener("input", fill);
    el.slide = fill;   // A camera can change the bounds of its zoom slider.
    fill();
  }

  // A select remains the value. Mirror options, including the automatically
  // selected device, as buttons whenever the value or available choices change.
  function chips(sel) {
    const box = document.createElement("div");
    box.className = "chips"; sel.after(box);
    box.setAttribute("role", "radiogroup");
    const title = sel.closest("label")?.firstChild?.textContent.trim();
    if (title) box.setAttribute("aria-label", title);
    const draw = () => {
      const cur = sel.selectedOptions[0], shown = [...sel.options].filter((o) => !o.hidden);
      const lit = cur && cur.hidden ? shown.find((o) => o.text === cur.text) : cur;
      while (box.children.length > shown.length) box.lastElementChild.remove();
      while (box.children.length < shown.length) box.append(document.createElement("button"));
      shown.forEach((o, i) => {
        const b = box.children[i], on = o === lit && !("none" in o.dataset);
        b.type = "button";
        b.className = on ? "chip on" : "chip";
        b.setAttribute("role", "radio");
        b.setAttribute("aria-checked", String(on));
        if (b.textContent !== o.text) b.textContent = o.text;
        b.disabled = sel.disabled || o.disabled;
        b.title = o.title;
        b.dataset.value = o.value;
      });
    };
    box.addEventListener("click", (e) => {
      const b = e.target.closest(".chip");
      if (!b || !box.contains(b) || b.disabled || b.classList.contains("on")) return;
      sel.value = b.dataset.value;
      sel.dispatchEvent(new Event("input", { bubbles: true }));
      sel.dispatchEvent(new Event("change", { bubbles: true }));
    });
    for (const k of ["value", "selectedIndex"]) {
      const d = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, k);
      Object.defineProperty(sel, k, { configurable: true, get() { return d.get.call(this); }, set(v) { d.set.call(this, v); draw(); } });
    }
    new MutationObserver(draw).observe(sel, { childList: true, subtree: true, attributes: true, characterData: true });
    sel.addEventListener("change", draw);
    draw();
  }

  // Keep the user's preferred width when a narrow window temporarily
  // constrains the column. Its minimum fits the six fields and both gutters.
  const floor = 288, clamp = (v) => Math.max(floor, Math.min(v, innerWidth * .6));
  let width = 320;
  const resize = () => document.documentElement.style.setProperty("--side", clamp(width) + "px");
  // Read old page-specific preferences until the user next moves the edge.
  try {
    const read = (name) => localStorage.getItem("tools:" + name) ?? localStorage.getItem(page + ":" + name);
    document.body.classList.toggle("collapsed", read("collapsed") === "1");
    const w = +read("side");
    if (w > 0) width = w;
  } catch {}
  resize();
  window.addEventListener("resize", resize);
  for (const d of document.querySelectorAll("#settings>details")) remember(d, page + ":" + d.id);
  for (const el of document.querySelectorAll("#settings select, #settings input")) {
    if (!("view" in el.dataset) && el.id !== "cam" && el.id !== "lock" && el.id !== "zoom") persist(el, el.dataset.shared || page + ":" + el.id);
  }
  if (send) {
    if ($("stats").value === "1") {
      const r = $("ring"), value = r.value;
      r.replaceChildren(...[64, 128, 256].map((n) => new Option(n, n))); r.value = value;
    }
    $("sizeOut").textContent = $("size").value + "%";
    for (const id of ["spacing", "margin"]) $(id + "Out").textContent = $(id).value + " modules";
    if ($("codes").value !== "2") {
      $("spacingRow").classList.add("greyed"); $("spacing").disabled = true; $("spacing").dataset.greyed = "1";
    }
    LizardBand.restore(presets);
  } else {
    document.body.classList.toggle("stats", $("stats").value === "1");
    function stops(select, range, output) {
      range.max = select.options.length - 1;
      range.value = select.selectedIndex;
      const label = () => {
        const value = select.options[+range.value].text.replace(" x ", " × ");
        output.textContent = value;
        range.setAttribute("aria-valuetext", value);
      };
      range.addEventListener("input", label);
      range.addEventListener("change", () => {
        select.selectedIndex = +range.value;
        select.dispatchEvent(new Event("change", { bubbles: true }));
      });
      select.addEventListener("change", () => { range.value = select.selectedIndex; label(); });
      label();
    }
    stops($("res"), $("resolution"), $("resOut"));
    stops($("fileGb"), $("limit"), $("limitOut"));
    const batch = () => { $("batchOut").textContent = $("batch").value; };
    $("batch").addEventListener("input", batch);
    $("batch").addEventListener("change", batch);
    batch();
  }
  for (const el of document.querySelectorAll('#settings input[type="range"]')) slider(el);
  for (const sel of document.querySelectorAll("select[data-chips]")) chips(sel);
  return {
    floor,
    get width() { return width; },
    set width(v) { width = clamp(v); resize(); },
  };
})();
