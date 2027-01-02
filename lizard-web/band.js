// Draw the sender's band before first paint from the generated format table.
// Once the codec is ready, use its live layout for custom shares as well.
const LizardBand = (() => {
  const $ = (id) => document.getElementById(id), table = globalThis.LIZARD_BLOCKS;
  const rates = ["4/5", "2/3", "6/7", "3/4", "2/3", "1/2"];
  const keys = ["845", "823", "67", "34", "23", "12"];
  const tones = [.9, .74, .58, .44, .31, .19];
  const percentages = [], delays = [], counts = [], every = [];
  const fps = $("fps"), choices = $("fpsChoices"), sync = $("vsync");
  const presets = [60, 30, 20, 15, 10];
  let hints = table.shares, active = null, codec;
  const total = (values) => values.reduce((a, b) => a + b, 0);
  const whole = () => total(hints) === 1000;
  const validShares = (a) => Array.isArray(a) && a.length === rates.length &&
    a.every((v) => Number.isInteger(v) && v >= 0 && v <= 9990);
  const span = (text, cls) => Object.assign(document.createElement("span"), { textContent: text, className: cls });
  const save = (key, value) => {
    try {
      if (value === null) localStorage.removeItem("send:" + key);
      else localStorage.setItem("send:" + key, value);
    } catch {}
  };
  function field(parent, id, title, share, commit) {
    const box = document.createElement("label");
    box.className = "box";
    const input = Object.assign(document.createElement("input"), {
      id, type: "text", inputMode: share ? "decimal" : "numeric", maxLength: share ? 4 : 2, autocomplete: "off",
    });
    input.dataset.view = "";
    input.setAttribute("aria-label", title);
    const width = () => {
      if (share) input.style.setProperty("--digits", Math.max(1, input.value.length));
    };
    let value = "";
    function show(v) { value = input.value = String(v); width(); }
    input.oninput = width;
    input.onkeydown = (e) => {
      if (e.key === "Enter") { e.preventDefault(); input.blur(); }
      if (e.key === "Escape") { e.preventDefault(); show(value); input.blur(); }
    };
    input.onchange = input.onblur = () => {
      if (input.value === value) return;
      const text = input.value.replace(",", ".");
      const n = Number(text);
      if (share ? /^(?:\d{1,3}(?:\.\d?)?|\.\d)$/.test(text) && text.length <= 4 :
          /^\d{1,2}$/.test(text) && n >= 1 && n <= table.delayMax) {
        show(n);
        commit(share ? Math.round(n * 10) : n);
      } else show(value);
    };
    box.append(input);
    $(parent).append(box);
    return { input, show };
  }
  function draw(version = +$("blocks").value) {
    const subch = table.step * version;
    $("blocksOut").textContent = subch.toLocaleString("en-US") + " subchannels";
    const layout = hints === table.shares ? table.counts[version - table.min] : codec?.countsForShares(subch, hints);
    counts.forEach((cell, i) => {
      cell.textContent = layout?.[i] ?? "";
      cell.classList.toggle("zero", !layout?.[i]);
      delays[i].input.disabled = !hints[i];
    });
    const n = layout && total(layout), out = $("blocksTotal");
    out.textContent = n ? n + (n === 1 ? " block · " : " blocks · ") + (n * table.payload / 1000).toFixed(1) + " KB" : "";
    if (!whole()) out.textContent = total(hints) / 10 + "% of 100%";
    out.classList.toggle("invalid", !whole());
    $("resetShares").disabled = hints === table.shares;
  }
  function edit(values) {
    hints = values;
    save("shares", hints === table.shares ? null : JSON.stringify(hints));
    if (whole()) active = hints === table.shares ? null : hints;
    draw();
    codec?.changed(whole());
  }
  function drawFps() {
    const synced = sync.value === "1";
    fps.hidden = synced;
    choices.hidden = !synced;
    $("fpsOut").hidden = synced;
    $("fpsOut").textContent = fps.value;
    for (const button of choices.children) {
      const selected = button.value === fps.value;
      button.classList.toggle("on", selected);
      button.setAttribute("aria-pressed", String(selected));
    }
  }
  function restore(params) {
    const read = (key) => {
      if (params.has(key)) return params.get(key);
      try { return localStorage.getItem("send:" + key); } catch { return null; }
    };
    try {
      const saved = JSON.parse(read("shares"));
      if (validShares(saved)) hints = saved;
    } catch {}
    if (whole() && hints !== table.shares) active = hints;
    const blocks = $("blocks");
    blocks.min = table.min;
    blocks.max = table.min + table.counts.length - 1;
    const v = +$("subch").value / table.step;
    if (table.counts[v - table.min]) blocks.value = v;
    for (const labels of document.querySelectorAll(".rate-labels")) {
      labels.append(span("8-PSK", "modulation"), span("QPSK", "modulation"), ...rates.map((r) => span(r, "rate")));
    }
    keys.forEach((key, i) => {
      const name = (i < 2 ? "8-PSK " : "QPSK ") + rates[i];
      const cell = span("", "");
      cell.style.setProperty("--ink", tones[i]);
      $("counts").append(cell);
      counts.push(cell);
      const share = field("shares", "share" + key, name + " share (%)", true, (n) => {
        if (hints[i] !== n) edit(hints.with(i, n));
      });
      share.show(hints[i] / 10);
      percentages.push(share);
      const id = "refresh" + key;
      const delay = field("delays", id, name + " refresh", false, (n) => {
        every[i] = n;
        save(id, n);
        codec?.refresh();
      });
      every[i] = Math.max(1, Math.min(table.delayMax, Math.round(+read(id)) || 1));
      delay.show(every[i]);
      delays.push(delay);
    });
    $("resetShares").onclick = () => {
      percentages.forEach((field, i) => field.show(table.shares[i] / 10));
      edit(table.shares);
    };
    for (const rate of presets) {
      const b = Object.assign(document.createElement("button"), { type: "button", className: "chip", value: rate, textContent: rate });
      b.onclick = () => { fps.value = rate; fps.dispatchEvent(new Event("change", { bubbles: true })); };
      choices.append(b);
    }
    // Preserve arbitrary rates saved by the old slider or given in the URL.
    if (!presets.includes(+fps.value)) sync.value = "0";
    sync.addEventListener("change", () => {
      if (sync.value === "1") {
        fps.value = presets.reduce((a, b) => Math.abs(b - fps.value) < Math.abs(a - fps.value) ? b : a);
        fps.dispatchEvent(new Event("change", { bubbles: true }));
      }
      drawFps();
    });
    fps.addEventListener("input", drawFps);
    fps.addEventListener("change", drawFps);
    blocks.addEventListener("input", () => draw());
    drawFps();
    draw();
  }
  return {
    restore, whole, every,
    connect(api) { codec = api; draw(); },
    counts(subch) { return active && codec.countsForShares(subch, active); },
    setVersion(v) { $("blocks").value = v; draw(); },
  };
})();
