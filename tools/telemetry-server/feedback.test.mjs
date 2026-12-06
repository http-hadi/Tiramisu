import assert from 'node:assert/strict';
import { randomUUID } from 'node:crypto';
import { chmod, mkdtemp, readdir, rm, stat } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { createFeedbackHandler, listFeedback } from './feedback.mjs';

test('feedback ingestion groups submissions and keeps its inbox private', async t => {
  const inbox = await mkdtemp(join(tmpdir(), 'tiramisu-feedback-'));
  t.after(() => rm(inbox, { recursive: true, force: true }));
  await chmod(inbox, 0o755);
  await assert.rejects(createFeedbackHandler({ inbox }), /private directory/);
  await chmod(inbox, 0o700);

  let now = 0;
  const handler = await createFeedbackHandler({ inbox, clock: () => now });
  const server = createServer((request, response) => {
    if (request.url === '/ingest/feedback') return handler(request, response);
    response.writeHead(404).end();
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => new Promise(resolve => server.close(resolve)));
  const url = 'http://127.0.0.1:' + server.address().port + '/ingest/feedback';
  const post = async (data, options = {}) => {
    const body = typeof data === 'string' ? data : JSON.stringify(data);
    const response = await fetch(url, {
      method: 'POST', body, ...options,
      headers: { 'Content-Type': 'application/json', ...options.headers },
    });
    await response.arrayBuffer();
    return response.status;
  };

  const feature = {
    v: 1, id: randomUUID(), category: 'feature', message: '<favorites> 🎮',
    app_version: '0.2.39.0', console: 'series_s',
  };
  const bug = {
    ...feature, id: randomUUID(), category: 'bug', game: 'Example',
    launch_result: 'Code 0x0000007f', launch_id: randomUUID(),
  };

  const reads = await fetch(url);
  assert.equal(reads.status, 405);
  await reads.arrayBuffer();
  assert.equal(await post(feature, { headers: { Origin: 'https://example.com' } }), 415);
  assert.equal(await post({ ...feature, anon_id: randomUUID() }), 400);
  assert.equal(await post({ ...feature, launch_id: bug.launch_id }), 400);
  assert.equal(await post({ ...bug, launch_id: '../../invalid' }), 400);
  assert.equal(await post({ ...feature, id: '../outside' }), 400);
  assert.equal(await post({ ...feature, message: ' ' }), 400);
  assert.equal(await post({ ...feature, message: '\u0000' }), 400);
  assert.equal(await post({ ...feature, message: '🕹'.repeat(601) }), 400);
  assert.equal(await post('x'.repeat(8193)), 413);
  assert.deepEqual((await Promise.all([post(feature), post(feature)])).sort(), [200, 201]);
  assert.equal(await post({ ...feature, message: 'another message under the same ID' }), 409);
  assert.equal(await post(bug), 201);
  const secondFeature = { ...feature, id: randomUUID(), message: 'Second request' };
  assert.equal(await post(secondFeature), 201);

  assert.deepEqual((await listFeedback(inbox, 'bug')).map(x => x.launch_id), [bug.launch_id]);
  const features = await listFeedback(inbox, 'feature');
  assert.deepEqual(new Set(features.map(x => x.id)), new Set([secondFeature.id, feature.id]));
  assert.ok(features[0].received_at >= features[1].received_at);
  assert.equal(features.find(x => x.id === feature.id).message, feature.message);
  assert.equal((await stat(join(inbox, feature.id + '.json'))).mode & 0o077, 0);
  assert.deepEqual((await readdir(inbox)).sort(),
      [feature.id + '.json', secondFeature.id + '.json', bug.id + '.json'].sort());

  let rateLimited = false;
  for (let attempt = 0; attempt < 25; ++attempt) {
    if (await post(feature) === 429) {
      rateLimited = true;
      break;
    }
  }
  assert.equal(rateLimited, true);
  now = 60000;
  assert.equal(await post(feature), 200);
});
