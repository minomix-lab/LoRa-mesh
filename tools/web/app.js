// Панель заглушки сервера: раз в секунду спрашивает /api/state и рисует таблицы.
// Текст вставляется только через textContent, поэтому чужие байты из пакетов
// не могут стать кодом страницы.
"use strict";

const $ = (id) => document.getElementById(id);
let sensorsFilled = false;

function cell(row, text, cls) {
  const td = document.createElement("td");
  td.textContent = text === null || text === undefined ? "" : String(text);
  if (cls) td.className = cls;
  row.appendChild(td);
  return td;
}

function emptyRow(body, cols, text) {
  const tr = document.createElement("tr");
  const td = cell(tr, text, "empty");
  td.colSpan = cols;
  body.appendChild(tr);
}

function showGateway(g) {
  const el = $("gateway");
  if (g.online) {
    el.textContent = "шлюз на связи" + (g.channel ? " (" + g.channel + ")" : "");
    el.className = "badge on";
  } else if (g.last_poll_ago === null) {
    el.textContent = "шлюз ещё не обращался";
    el.className = "badge off";
  } else {
    el.textContent = "шлюз молчит " + g.last_poll_ago + " с";
    el.className = "badge off";
  }
}

function showCommands(list) {
  const body = $("commands");
  body.replaceChildren();
  if (list.length === 0) return emptyRow(body, 7, "команд пока нет");
  for (const c of list) {
    const tr = document.createElement("tr");
    cell(tr, c.id);
    cell(tr, c.device === 65535 ? "всем" : c.device);
    cell(tr, c.text);
    let state = c.state_text;
    if (c.note) state += " - " + c.note;
    if (c.reply) state += " (ответ: " + c.reply + ")";
    cell(tr, state, "st-" + c.state);
    cell(tr, c.tries + " раз");
    cell(tr, c.created);
    const td = cell(tr, "");
    if (c.state === "waiting" || c.state === "sent") {
      const b = document.createElement("button");
      b.className = "small";
      b.textContent = "отменить";
      b.onclick = () => post("/api/cancel", { id: c.id });
      td.appendChild(b);
    }
    body.appendChild(tr);
  }
}

function showRows(rows) {
  const body = $("rows");
  body.replaceChildren();
  if (rows.length === 0) return emptyRow(body, 7, "замеров пока нет");
  for (const r of rows) {
    const tr = document.createElement("tr");
    cell(tr, r.device);
    cell(tr, r.seq);
    cell(tr, r.time + (r.exact ? "" : " (примерно)"));
    cell(tr, r.values.join(", "));
    cell(tr, r.battery);
    cell(tr, r.rssi === null || r.rssi === undefined ? "-" : r.rssi + (r.snr === null || r.snr === undefined ? "" : " / SNR " + r.snr));
    cell(tr, r.source || "-");
    body.appendChild(tr);
  }
}

function showLog(lines) {
  const ul = $("log");
  ul.replaceChildren();
  for (const l of lines) {
    const li = document.createElement("li");
    const t = document.createElement("span");
    t.className = "t";
    t.textContent = l.time;
    li.appendChild(t);
    li.appendChild(document.createTextNode(l.text));
    ul.appendChild(li);
  }
}

function fillSensors(sensors) {
  if (sensorsFilled) return;
  const sel = $("code");
  for (const [code, name] of Object.entries(sensors)) {
    const o = document.createElement("option");
    o.value = code;
    o.textContent = code + " - " + name;
    sel.appendChild(o);
  }
  sensorsFilled = true;
}

async function refresh() {
  try {
    const r = await fetch("/api/state", { cache: "no-store" });
    const s = await r.json();
    fillSensors(s.sensors);
    showGateway(s.gateway);
    showCommands(s.commands);
    showRows(s.measurements);
    showLog(s.log);
    $("stats").textContent = "принято пакетов " + s.stats.packets + ", повторов " +
      s.stats.duplicates + ", испорченных " + s.stats.bad + "; замеров сохранено " +
      s.stats.stored + ", повторов замеров отброшено " + s.stats.sample_duplicates;
  } catch (e) {
    $("gateway").textContent = "нет связи с заглушкой";
    $("gateway").className = "badge off";
  }
}

async function post(url, data) {
  const msg = $("form-msg");
  try {
    const r = await fetch(url, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(data),
    });
    const answer = await r.json();
    if (!r.ok) throw new Error(answer.error || "ошибка " + r.status);
    msg.className = "";
    msg.textContent = answer.id !== undefined ? "команда " + answer.id + " в очереди" : "готово";
  } catch (e) {
    msg.className = "err";
    msg.textContent = "не получилось: " + e.message;
  }
  refresh();
}

function updateForm() {
  const kind = $("kind").value;
  $("value-box").hidden = !(kind === "period" || kind === "measure");
  $("code-box").hidden = kind !== "sensor";
  $("on-box").hidden = kind !== "sensor";
}

// Запасной способ копирования: скрытое поле и команда «копировать» браузера.
function copyByTextarea(text) {
  const ta = document.createElement("textarea");
  ta.value = text;
  ta.setAttribute("readonly", "");
  ta.style.position = "fixed";
  ta.style.left = "-9999px";
  document.body.appendChild(ta);
  ta.select();
  let ok = false;
  try {
    ok = document.execCommand("copy");
  } catch (e) {
    ok = false;
  }
  ta.remove();
  return ok;
}

// Все замеры (не только видимые 300) текстом через табуляцию - с сервера.
async function copyAll() {
  const msg = $("export-msg");
  msg.className = "hint";
  try {
    const r = await fetch("/export.tsv", { cache: "no-store" });
    if (!r.ok) throw new Error("ошибка " + r.status);
    const text = await r.text();
    const count = Math.max(0, text.split("\r\n").length - 2);  // без заголовка и пустой последней
    let ok = false;
    if (navigator.clipboard && window.isSecureContext) {
      try {
        await navigator.clipboard.writeText(text);
        ok = true;
      } catch (e) {
        ok = false;
      }
    }
    if (!ok) ok = copyByTextarea(text);
    if (!ok) throw new Error("браузер не дал доступ к буферу обмена, скачайте CSV");
    msg.textContent = "скопировано замеров: " + count + " - вставьте в Excel или Obsidian (Ctrl+V)";
  } catch (e) {
    msg.className = "hint err";
    msg.textContent = "не получилось: " + e.message;
  }
}

$("copy-all").addEventListener("click", copyAll);
$("kind").addEventListener("change", updateForm);
$("command").addEventListener("submit", (ev) => {
  ev.preventDefault();
  const kind = $("kind").value;
  const data = { device: Number($("device").value), kind: kind };
  if (kind === "period" || kind === "measure") data.value = Number($("value").value);
  if (kind === "sensor") {
    data.code = Number($("code").value);
    data.on = $("on").value === "1";
  }
  post("/api/command", data);
});

updateForm();
refresh();
setInterval(refresh, 1000);
