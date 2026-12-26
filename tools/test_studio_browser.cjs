// SPDX-License-Identifier: GPL-2.0-or-later
// Developer test: install Playwright + Chromium, then node --test tools/test_studio_browser.cjs.
const assert = require('node:assert/strict');
const path = require('node:path');
const {test, before, after} = require('node:test');
const {chromium} = require('playwright');

const studio = 'http://studio.test/cb1/';
const assets = path.join(__dirname, '../system/cb1-studio');
let browser;
before(async () => { browser = await chromium.launch({executablePath: process.env.CHROMIUM_PATH}); });
after(async () => { await browser?.close(); });

async function fixture(t) {
  const page = await browser.newPage({viewport: {width: 1366, height: 768}});
  page.setDefaultTimeout(7000);
  const errors = [];
  page.on('pageerror', e => errors.push(e.message));
  t.after(async () => { await page.close(); assert.deepEqual(errors, []); });

  const profile = {id: '21', revision: '4', route: 3, name: "L'été HDR", targetNits: 1000,
    curveEnabled: false, tweaks: {}, advanced: {autoPeak: true, tonalRanges: []}};
  const circuit = {key: 'dv-dv-master', source: 'Dolby Vision', label: 'Master Reference',
    route: 3, advanced: true, staticTweaks: ['contrast']};
  const player = {playing: true, serial: '8', time: 5, duration: 600, title: 'Test',
    audio: [], subtitles: [{index: 0, name: 'English'}], chapters: [], canSeek: true};
  const requests = [];
  const failures = new Map();
  await page.route(studio + '**', async route => {
    const file = route.request().url().slice(studio.length);
    if (file === 'login') return route.fulfill({json: {ok: true}});
    if (file !== 'api') {
      const asset = file === 'remote/' ? 'remote.html' : file || 'index.html';
      return route.fulfill({path: path.join(assets, asset)});
    }
    const {op, command, start} = route.request().postDataJSON();
    const key = command || op;
    requests.push(key);
    const status = failures.get(key);
    if (failures.delete(key)) return route.fulfill({status});
    const ok = data => route.fulfill({json: {version: 1, ok: true, ...data}});
    const playback = {generation: '8', revision: '6', circuit: circuit.key, state: 'presented',
      effectiveId: '0', effectiveProfileRevision: '0'};
    switch (key) {
      case 'studioState': return ok({enabled: true, player, playback, observation: playback,
        target: {available: true, circuit: circuit.key, peak: 1000, white: 100, black: 0.005, route: 3}});
      case 'catalogue': return ok({profiles: [profile], circuits: [circuit],
        assignments: {[circuit.key]: profile.id}, descriptors: {
          contrast: {stage: 'luminance', minimum: -10, maximum: 10, step: 1, neutral: 0, label: 'Contrast'}},
        profileRules: {[circuit.key]: {mode: 'static', revision: '7', bands: [], above: 'static', unknown: '0'}}});
      case 'profile': return ok({profile});
      case 'capabilities': return ok({available: true});
      case 'previewQuick': return ok({points: [[0, 0], [1000, 1000]]});
      case 'liveStart': return ok({token: 'test', seq: '1', ...playback, adjusted: true});
      case 'liveHeartbeat':
      case 'liveReceipt': return ok({...playback, adjusted: true});
      case 'circuitChoices': return ok({...playback, serial: player.serial, source: circuit.source,
        output: 'Dolby Vision', current: 1,
        options: [{value: 1, label: circuit.label, circuit: circuit.key, enabled: true}]});
      case 'remoteState': return ok({player, volume: 40, muted: false, passthrough: false});
      case 'library': return ok({items: [{title: 'Film ' + start, item: start + 1}], total: 2});
      case 'open': await new Promise(resolve => setTimeout(resolve, 350)); return ok();
      default: return ok({available: false});
    }
  });
  return {page, failures, requests, profile, player};
}

test('Studio and Remote serialize reads and actions on the single Kodi owner', async t => {
  const {page, requests} = await fixture(t);
  const overlaps = [];
  let busy;
  await page.route(studio + 'api', async route => {
    const {op} = route.request().postDataJSON();
    if (!['studioState', 'catalogue', 'circuitChoices', 'remoteState', 'remoteAction'].includes(op))
      return route.fallback();
    if (busy) overlaps.push([busy, op]);
    busy = op;
    await new Promise(resolve => setTimeout(resolve, 180));
    busy = null;
    await route.fallback();
  });
  await page.goto(studio);
  await page.waitForSelector('#profile-name');
  await page.goto(studio + 'remote/');
  await page.waitForSelector('main [data-do=info]');
  await page.waitForRequest(r => r.url() === studio + 'api' && r.postDataJSON().op === 'remoteState');
  const done = page.waitForResponse(r => r.url() === studio + 'api' && r.request().postDataJSON().op === 'remoteAction');
  await page.click('main [data-do=info]');
  await done;
  assert.equal(requests.filter(key => key === 'remoteAction').length, 1);
  assert.deepEqual(overlaps, []);
});

test('Remote return survives login and interrupted reads without overwriting a new revision', async t => {
  const {page, failures, requests, profile} = await fixture(t);
  await page.goto(studio);
  await page.click('[data-tab=luminance]');
  await page.fill('#tweak-number-contrast', '5');
  const menu = async name => {
    await page.click('#studio-navigation');
    await page.click('[data-page=' + name + ']');
  };
  await menu('assignments');
  await page.click('[data-rule-action=peak]');
  await page.fill('[data-rule-max]', '2140');
  await page.click('.brand');
  await page.click('#open-remote');
  await page.click('[data-do=spaces]');
  profile.revision = '5';
  failures.set('catalogue', 503);
  failures.set('profile', 401);
  await page.click('dialog a[href="/cb1/"]');
  await page.fill('#studio-password', 'test');
  failures.set('profile', 503);
  await page.click('#login-submit');
  await page.waitForSelector('#tweak-number-contrast');
  assert.equal(Number(await page.inputValue('#tweak-number-contrast')), 5);
  assert.ok(await page.isDisabled('#save-profile'));
  assert.ok(await page.isEnabled('#save-as'));
  await menu('assignments');
  assert.equal(await page.inputValue('[data-rule-max]'), '2140');
  assert.ok(!requests.some(key => ['update','delete','liveStart','assign','saveProfileRules'].includes(key)));
});

test('a failed save retains the edit without replaying the write', async t => {
  const {page, failures, requests} = await fixture(t);
  await page.goto(studio);
  await page.click('[data-tab=luminance]');
  await page.fill('#tweak-number-contrast', '4');
  await page.locator('#tweak-number-contrast').blur();
  failures.set('update', 503);
  await page.click('#save-profile');
  await page.waitForSelector('#notice.bad');
  assert.equal(Number(await page.inputValue('#tweak-number-contrast')), 4);
  assert.ok(await page.isEnabled('#save-profile'));
  assert.equal(requests.filter(key => key === 'update').length, 1);
});

test('a failed Live Edit restore keeps the editor open without replaying the command', async t => {
  const {page, failures, requests} = await fixture(t);
  await page.goto(studio);
  await page.click('#activate-live');
  await page.waitForSelector('#playback-live');
  await page.click('.brand');
  await page.click('#open-remote');
  failures.set('liveRestore', 503);
  await page.click('#dialog-confirm');
  await page.waitForSelector('#dialog-error');
  assert.equal(page.url(), studio);
  assert.equal(requests.filter(key => key === 'liveRestore').length, 1);
});

test('Remote keeps the list on failure and sends one play request per double tap', async t => {
  const {page, failures, requests, player} = await fixture(t);
  await page.setViewportSize({width: 667, height: 375});
  failures.set('remoteState', 503);
  await page.goto(studio + 'remote/');
  await page.waitForSelector('#reconnect a');
  await page.click('main [data-do=tracks]');
  player.subtitles[0].name = 'Italiano';
  await page.getByText('Italiano').waitFor();
  await page.click('dialog [data-do=close]');
  assert.ok(await page.evaluate(() => document.querySelector('main nav').getBoundingClientRect().bottom <= innerHeight));
  await page.click('main [data-do=library]');
  await page.waitForSelector('[data-do=more]');
  failures.set('library', 503);
  await page.click('[data-do=more]');
  await page.waitForSelector('#feedback:popover-open');
  assert.ok(await page.isVisible('[data-do=item-0]'));
  await page.click('[data-do=more]');
  await page.click('[data-do=item-1]');
  await page.dblclick('[data-do=open-1]');
  await page.waitForSelector('dialog', {state: 'hidden'});
  assert.equal(requests.filter(key => key === 'open').length, 1);
});
