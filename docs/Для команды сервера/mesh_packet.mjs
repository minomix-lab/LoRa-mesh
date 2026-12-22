// Разбор и сборка бинарных пакетов сети LoRaMesh на JavaScript (Node.js, без
// зависимостей). Образец: берите целиком или переписывайте под себя.
// Проверка на примерах: node mesh_packet.mjs   (рядом нужен test_vectors.json)

export const TYPE = { DATA: 2, COMMAND: 4, RESULT: 5, USER: 6 };
export const RESULT_STATUS = ["done", "unsupported", "bad_value", "busy"];

// код датчика: [название, байт на значение, со знаком, делитель, единица]
export const SENSORS = {
  1: ["температура", 2, true, 100, "°C"],
  2: ["влажность", 2, false, 100, "%"],
  3: ["давление", 2, false, 10, "гПа"],
  4: ["освещённость", 2, false, 1, "лк"],
  5: ["углекислый газ", 2, false, 1, "ppm"],
  6: ["шум", 1, false, 1, "дБ"],
  7: ["напряжение", 2, false, 1000, "В"],
  64: ["влажность почвы", 1, false, 1, "%"],
  65: ["свет", 1, false, 1, "%"],
};

export function decodeHeader(b) {
  if (b.length < 7 || b.length > 255) throw new Error("неверная длина пакета");
  const type = b[1] & 0x0f, role = b[1] >> 4;
  if (![2, 4, 5, 6].includes(type) || role > 2) throw new Error("неверный вид пакета или роль");
  return {
    net: b[0], type, role, device: b.readUInt16LE(2), seq: b.readUInt16LE(4), hops: b[6] & 0x0f,
    timeExact: (b[6] & 0x20) !== 0, lowBattery: (b[6] & 0x40) !== 0,
  };
}

// receivedMs - время приёма (received_at), нужно, когда время в пакете неточное.
export function decodeData(b, receivedMs) {
  const header = decodeHeader(b);
  if (header.type !== TYPE.DATA || b.length < 15) throw new Error("это не пакет замеров");
  const time = b.readUInt32LE(8), step = b[12] * 10, count = b[13];
  const first = header.timeExact ? time : Math.floor(receivedMs / 1000) - time;
  const samples = Array.from({ length: count }, (_, i) => ({ unix: first + i * step, values: {} }));
  let pos = 15;
  for (let s = 0; s < b[14]; s++) {
    if (pos >= b.length) throw new Error("пакет оборван");
    let code = b[pos++];
    if (code & 0x80) {
      if (pos >= b.length) throw new Error("пакет оборван");
      code = ((code & 0x7f) << 8) | b[pos++];
    }
    const def = SENSORS[code];
    if (!def) throw new Error(`неизвестный код датчика ${code}`);
    const [, width, signed, scale] = def;
    if (pos + width * count > b.length) throw new Error("пакет оборван");
    for (const sample of samples) {
      const raw = b.readUIntLE(pos, width);
      const none = raw === 2 ** (8 * width) - 1; // все байты FF - замера нет
      sample.values[code] = none ? null : (signed ? b.readIntLE(pos, width) : raw) / scale;
      pos += width;
    }
  }
  if (pos !== b.length) throw new Error("лишние байты в конце пакета");
  return { header, battery: b[7], samples }; // battery: 0 - от сети, 1-254 - уровень, 255 - неизвестно
}

export function decodeResult(b) {
  const header = decodeHeader(b);
  if (header.type !== TYPE.RESULT || b.length < 11 || b.length !== 11 + b[10]) throw new Error("неверный результат команды");
  if (b[9] > 3) throw new Error("неизвестный статус");
  return { header, commandId: b.readUInt16LE(7), status: RESULT_STATUS[b[9]], data: b.subarray(11) };
}

// Данные результата команды 5 «прислать состояние».
export function decodeState(d) {
  if (d.length !== 28 || d[0] !== 1) return null;
  return {
    role: d[1], batteryMv: d.readUInt16LE(2) || null, uptimeSec: d.readUInt32LE(4),
    resets: d.readUInt16LE(8) === 0xffff ? null : d.readUInt16LE(8),
    sent: d.readUInt32LE(10), lost: d.readUInt32LE(14), waiting: d.readUInt16LE(18),
    measurePeriodSec: d.readUInt32LE(20), sendPeriodSec: d.readUInt32LE(24),
  };
}

// packetSeq - новый при КАЖДОЙ выдаче, commandId - один и тот же при повторах.
export function encodeCommand({ net = 1, packetSeq, device, commandId, ttlMin = 30, code, value = Buffer.alloc(0), hops = 4 }) {
  const c = code < 128 ? [code] : [0x80 | (code >> 8), code & 0xff];
  const b = Buffer.alloc(12);
  b[0] = net;
  b[1] = TYPE.COMMAND | (2 << 4); // вид «команда», роль «шлюз»
  b.writeUInt16LE(0, 2);          // отправитель 0 - сервер
  b.writeUInt16LE(packetSeq & 0xffff, 4);
  b[6] = hops;
  b.writeUInt16LE(device, 7);     // 65535 - всем
  b.writeUInt16LE(commandId, 9);
  b[11] = ttlMin;
  const out = Buffer.concat([b, Buffer.from([...c, value.length]), value]);
  if (value.length > 255 || out.length > 255) throw new Error("команда длиннее 255 байт");
  return out;
}

export const u16 = (v) => { const b = Buffer.alloc(2); b.writeUInt16LE(v); return b; };

if (process.argv[1]?.endsWith("mesh_packet.mjs")) {
  const fs = await import("node:fs");
  const assert = (await import("node:assert/strict")).default;
  const v = JSON.parse(fs.readFileSync(new URL("./test_vectors.json", import.meta.url), "utf8"));
  const raw = (x) => Buffer.from(x.base64, "base64");
  const received = Date.parse("2026-12-21T10:05:00Z");
  for (const m of v.measurements) {
    const d = decodeData(raw(m), received), e = m.decoded;
    assert.equal(d.header.device, e.header.device);
    assert.equal(d.header.seq, e.header.seq);
    assert.equal(d.samples[0].unix, d.header.timeExact ? e.first_time : received / 1000 - e.first_time);
    for (const s of e.sensors) assert.deepEqual(d.samples.map((x) => x.values[s.code]), s.values);
  }
  for (const r of v.results) {
    const d = decodeResult(raw(r));
    assert.equal(d.commandId, r.decoded.id);
    assert.equal(d.status, RESULT_STATUS[r.decoded.status]);
  }
  assert.equal(decodeState(decodeResult(raw(v.results[2])).data).sendPeriodSec, 300);
  const values = { 17: u16(600), 18: u16(300), 20: Buffer.from([64, 0]) };
  const codes = { 17: 1, 18: 2, 20: 3, 21: 4, 19: 5, 22: 6 };
  for (const c of v.commands) {
    const b = encodeCommand({ packetSeq: c.packet_seq, device: c.device, commandId: c.command_id,
      code: codes[c.command_id], value: values[c.command_id] });
    assert.equal(b.toString("base64"), c.base64, c.name);
  }
  assert.throws(() => decodeData(raw(v.measurements[0]).subarray(0, 20), received));
  console.log("Все примеры сошлись");
}
