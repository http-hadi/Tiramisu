import { randomUUID } from 'node:crypto';
import { link, lstat, mkdir, readFile, readdir, unlink, writeFile } from 'node:fs/promises';
import { join } from 'node:path';

const maxBodyBytes = 8192;
const maxMessages = 10000;
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/;
const consoles = new Set(['unknown', 'one', 'one_s', 'one_x', 'series_s', 'series_x']);
const commonFields = new Set(['v', 'id', 'category', 'message', 'app_version', 'console']);
const bugFields = new Set(['game', 'launch_result', 'launch_id']);

function textWithin(value, max) {
  return typeof value === 'string' && value.trim().length > 0 &&
    [...value].length <= max && !/[\u0000-\u0008\u000b-\u001f\u007f\u202a-\u202e\u2066-\u2069]|[\ud800-\udfff]/u.test(value);
}

// The existing crash/launch ingester may add this field to its allowlist.
export function validLaunchId(value) {
  return typeof value === 'string' && uuid.test(value);
}

function normalize(value) {
  if (!value || typeof value !== 'object' || Array.isArray(value) || value.v !== 1 ||
      !validLaunchId(value.id) || !textWithin(value.message, 600) ||
      typeof value.app_version !== 'string' || !/^\d{1,5}(?:\.\d{1,5}){3}$/.test(value.app_version) ||
      !consoles.has(value.console) || !['feature', 'bug'].includes(value.category)) return null;

  const record = {
    v: 1, id: value.id, category: value.category, message: value.message.trim(),
    app_version: value.app_version, console: value.console,
  };
  for (const key of Object.keys(value)) {
    if (commonFields.has(key)) continue;
    if (value.category !== 'bug' || !bugFields.has(key)) return null;
  }
  for (const key of bugFields) {
    if (!Object.hasOwn(value, key)) continue;
    if (key === 'launch_id') {
      if (!validLaunchId(value[key])) return null;
    } else if (!textWithin(value[key], key === 'game' ? 160 : 64) || /[\n\t]/.test(value[key])) {
      return null;
    }
    record[key] = value[key];
  }
  return record;
}

function reply(response, status) {
  if (response.destroyed || response.writableEnded) return;
  response.writeHead(status, {
    'Cache-Control': 'no-store',
    'Content-Type': 'application/json; charset=utf-8',
    'X-Content-Type-Options': 'nosniff',
    ...(status === 429 ? { 'Retry-After': '60' } : {}),
    ...(status === 405 ? { Allow: 'POST' } : {}),
    ...(status === 413 || status === 408 ? { Connection: 'close' } : {}),
  });
  response.end(JSON.stringify({ accepted: status === 200 || status === 201 }));
}

async function readBody(request, response) {
  const chunks = [];
  let length = 0;
  const timer = setTimeout(() => {
    reply(response, 408);
    request.destroy();
  }, 10000);
  timer.unref();
  try {
    for await (const chunk of request.iterator({ destroyOnReturn: false })) {
      length += chunk.length;
      if (length > maxBodyBytes) {
        reply(response, 413);
        return null;
      }
      chunks.push(chunk);
    }
    const decoded = new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks, length));
    return JSON.parse(decoded);
  } catch {
    return null;
  } finally {
    clearTimeout(timer);
  }
}

function createLimiter(clock) {
  let start = clock();
  let total = 0;
  const clients = new Map();
  return address => {
    const now = clock();
    if (now - start >= 60000) {
      start = now;
      total = 0;
      clients.clear();
    }
    if (total >= 90) return false;
    const seen = clients.get(address) ?? 0;
    if (seen >= 24) return false;
    clients.set(address, seen + 1);
    ++total;
    return true;
  };
}

// Mount behind the existing HTTPS listener. The inbox must be outside every
// static directory. Use one writer process per inbox.
export async function createFeedbackHandler({ inbox, clock = () => performance.now() }) {
  await mkdir(inbox, { recursive: true, mode: 0o700 });
  const directory = await lstat(inbox);
  if (!directory.isDirectory() || (directory.mode & 0o077) !== 0) {
    throw new Error('Feedback inbox must be a private directory');
  }
  const allow = createLimiter(clock);
  let stored = (await readdir(inbox)).filter(name => uuid.test(name.slice(0, -5)) &&
                                             name.endsWith('.json')).length;

  return async (request, response) => {
    if (request.method !== 'POST') return reply(response, 405);
    if (request.headers.origin || request.headers['content-type']?.split(';')[0].trim() !==
        'application/json' || request.headers['content-encoding']) return reply(response, 415);
    if (Number(request.headers['content-length']) > maxBodyBytes) return reply(response, 413);
    if (!allow(request.socket.remoteAddress ?? 'unknown')) return reply(response, 429);
    const record = normalize(await readBody(request, response));
    if (!record) return reply(response, 400);

    const filename = join(inbox, record.id + '.json');
    const temporary = join(inbox, '.' + randomUUID() + '.tmp');
    const body = JSON.stringify(record);
    async function replyToExisting() {
      try {
        const existing = JSON.parse(await readFile(filename, 'utf8'));
        delete existing.received_at;
        return reply(response, JSON.stringify(existing) === body ? 200 : 409);
      } catch (error) {
        return reply(response, error.code === 'ENOENT' ? 503 : 500);
      }
    }
    if (stored >= maxMessages) return replyToExisting();
    ++stored;
    let written = false;
    try {
      const saved = { ...record, received_at: new Date().toISOString() };
      await writeFile(temporary, JSON.stringify(saved) + '\n', { flag: 'wx', mode: 0o600 });
      await link(temporary, filename);
      written = true;
      return reply(response, 201);
    } catch (error) {
      if (error.code === 'EEXIST') return replyToExisting();
      return reply(response, 503);
    } finally {
      if (!written) --stored;
      await unlink(temporary).catch(() => {});
    }
  };
}

export async function listFeedback(inbox, category) {
  if (!['feature', 'bug'].includes(category)) throw new Error('Choose feature or bug');
  const records = [];
  for (const name of await readdir(inbox)) {
    if (!name.endsWith('.json') || !uuid.test(name.slice(0, -5))) continue;
    const row = JSON.parse(await readFile(join(inbox, name), 'utf8'));
    if (row.category === category) records.push(row);
  }
  return records.sort((a, b) => b.received_at.localeCompare(a.received_at) || a.id.localeCompare(b.id));
}
