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

async function fixture(t, {palette = 1, omniphony = false, videoInfo} = {}) {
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
    if (file !== 'api' && file !== 'remote/api') {
      const asset = file === 'remote/' ? 'remote.html' : file || 'index.html';
      return route.fulfill({path: path.join(assets, asset)});
    }
    const {op, command, start, kind, item} = route.request().postDataJSON();
    if (op.startsWith('remote')) assert.equal(file, 'remote/api');
    if (file === 'remote/api') assert.ok(['remoteAction','remoteService','remoteState','playback'].includes(op));
    const key = command || op;
    requests.push(key);
    const status = failures.get(key);
    if (failures.delete(key)) return route.fulfill({status});
    const ok = data => route.fulfill({json: {version: 1, ok: true, ...data}});
    const playback = {generation: '8', revision: '6', circuit: circuit.key, state: 'presented',
      effectiveId: '0', effectiveProfileRevision: '0'};
    switch (key) {
      case 'studioState': return ok({enabled: true, palette, omniphony, player, playback, videoInfo, observation: playback,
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
      case 'remoteState': return ok({palette, player, volume: 40, muted: false, passthrough: false});
      case 'library':
        if (kind === 'continue') return ok({items: [
          {kind:'episode', show:'A show', item:7, title:'Pilot', season:1, episode:1, resume:321, duration:1800}]});
        if (kind === 'tvshow') return ok({items:[{kind, item:12, title:'A show'}], total:1});
        if (kind === 'season') return ok({items:[{kind, item:2, showId:12, title:'Season one', season:1}], total:1});
        if (kind === 'episode' && !item) return ok({items:[
          {kind, item:7, show:'A show', title:'Pilot', season:1, episode:1, resume:321, duration:1800}], total:1});
        if (item) return ok({plot: 'A compact synopsis'});
        return ok({items: [{kind, title: 'Film ' + start, item: start + 1}], total: 2});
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
  await page.route(studio + '**api', async route => {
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
  await page.waitForRequest(r => r.url() === studio + 'remote/api' && r.postDataJSON().op === 'remoteState');
  const done = page.waitForResponse(r => r.url() === studio + 'remote/api' && r.request().postDataJSON().op === 'remoteAction');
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
  const reveal = page.locator('#login-reveal');
  assert.equal(await reveal.locator('svg').count(), 1);
  for (const type of ['text', 'password']) {
    await reveal.click();
    assert.equal(await page.getAttribute('#studio-password', 'type'), type);
    assert.equal(await page.inputValue('#studio-password'), 'test');
  }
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
  await page.getByText('A compact synopsis').waitFor();
  await page.dblclick('[data-do=open]');
  await page.waitForSelector('dialog', {state: 'hidden'});
  assert.equal(requests.filter(key => key === 'open').length, 1);
});

test('Remote browses seasons and resumes an episode from the mixed shelf', async t => {
  const {page} = await fixture(t);
  await page.setViewportSize({width:360,height:800});
  await page.addInitScript(() => localStorage.setItem('cb1-studio-language', 'fr_fr'));
  await page.goto(studio + 'remote/');
  await page.click('main [data-do=library]');
  await page.click('[data-do=tvshow]');
  await page.locator('#results').getByText('A show').click();
  await page.locator('#results').getByText('Season one').click();
  await page.locator('#results').getByText('Pilot').click();
  await page.locator('.synopsis').getByText('A compact synopsis').waitFor();
  for (let i=0; i<3; ++i) await page.click('dialog [data-do=return]');
  assert.equal(await page.getAttribute('html', 'lang'), 'fr');
  await page.getByText('Reprendre la lecture').waitFor();
  await page.click('[data-do=recent-0]');
  const request = page.waitForRequest(r => r.method()==='POST' && r.postDataJSON().command==='open');
  await page.click('[data-do=resume]');
  const data = (await request).postDataJSON();
  assert.deepEqual([data.kind,data.item,data.resume], ['episode',7,true]);
});

test('Remote leaves the controls when Kodi disables the shared setting', async t => {
  const {page, failures} = await fixture(t);
  await page.goto(studio + 'remote/');
  await page.click('[data-do=tracks]');
  failures.set('remoteState', 404);
  await page.waitForSelector('#reconnect:not([hidden])');
  assert.equal(await page.locator('input[type=password]').count(), 0);
  assert.equal(await page.isVisible('dialog'), false);
  assert.match(await page.textContent('#reconnect'), /CB1 Studio & Remote/);
});

test('Remote keeps LG optional and targets the paired display', async t => {
  const {page} = await fixture(t);
  await page.setViewportSize({width: 390, height: 844});
  const tv = {enabled: false, paired: false, online: false, pending: false, port: 'HDMI_2'};
  const address = '192.168.1.10';
  const context = [address, 'hdmi2', 'cinema'];
  const changes = [];
  await page.route(studio + 'remote/api', async route => {
    const req = route.request().postDataJSON();
    if (req.op !== 'remoteService' || req.command === 'poster') return route.fallback();
    const {command, value} = req;
    if (command === 'configure') tv[req.name] = value;
    if (command === 'discover') return route.fulfill({json: {ok: true, devices: [address]}});
    if (command === 'pair' && value === address) tv.pending = true;
    if (command === 'status' && tv.pending) {
      Object.assign(tv, {paired: true, pending: false, online: true, address, model: 'LG',
        muted: false, volume: 16, context, input: 'HDMI_2', inputs: ['HDMI_1', 'HDMI_2'],
        picture: {backlight: {value: 55, min: 0, max: 100}, sharpness: {value: 5, min: 0, max: 50}}});
    }
    if (command === 'picture') {
      changes.push(req);
      tv.picture[req.name].value = value;
    }
    if (command === 'volume') tv.volume = value;
    return route.fulfill({json: {...tv, ok: true}});
  });
  await page.goto(studio + 'remote/');
  await page.click('[data-do=settings]');
  assert.equal(await page.isVisible('main [data-do=power]'), false);
  await page.check('[data-config=enabled]');
  await page.waitForSelector('#devices button');
  assert.match(await page.innerText('#devices'), /192\.168\.1\.10/);
  await page.click('#devices button');
  await page.click('dialog [data-do=tv]');
  await page.press('[data-control=backlight]', 'ArrowRight');
  await page.waitForSelector('.picture output:text-is("56")');
  assert.equal(changes.length, 1);
  assert.deepEqual(changes[0].context, context);
  assert.equal(changes[0].expected, 55);
  await page.click('[data-do=fine]');
  await page.waitForSelector('[data-control=sharpness]');
  await page.click('[data-do=return]');
  await page.waitForSelector('[data-do=fine]');
  await page.click('[data-do=close]');
  await page.click('[data-do=upVol]');
  await page.waitForSelector('.volume output:text-is("17")');
  await page.click('[data-do=settings]');
  await page.uncheck('[data-config=enabled]');
  await page.waitForSelector('main [data-do=power]', {state: 'hidden'});
  assert.equal(tv.enabled, false);
});

test('LG discovery is optional and a manual LAN address survives failed pairing', async t => {
  const {page} = await fixture(t);
  await page.setViewportSize({width: 360, height: 740});
  await page.addInitScript(() => localStorage.setItem('cb1-studio-language', 'fr_FR'));
  const tv = {enabled: false, pending: false, paired: false, address: ''};
  const attempts = [];
  let scans = 0;
  await page.route(studio + 'remote/api', async route => {
    const {op, command, value} = route.request().postDataJSON();
    if (op !== 'remoteService' || command === 'poster') return route.fallback();
    if (command === 'configure') tv.enabled = value;
    if (command === 'discover') {
      scans++;
      if (scans === 1) return route.fulfill({json: {ok: true, devices: []}});
      return route.fulfill({json: {ok: false, reason: 'service-unavailable'}});
    }
    if (command === 'pair') {
      attempts.push(value);
      if (attempts.length === 1) return route.fulfill({json: {ok: false, reason: 'tv-offline'}});
      tv.pending = true;
    }
    if (command === 'cancelPair') tv.pending = false;
    return route.fulfill({json: {ok: true, ...tv}});
  });
  await page.goto(studio+'remote/');
  await page.click('[data-do=settings]');
  await page.waitForSelector('[data-config=enabled]');
  assert.equal(scans, 0);
  await page.check('[data-config=enabled]');
  await page.getByText(/Aucune TV trouvée/).waitFor();
  await page.hover('#pair button');
  assert.equal(await page.locator('#pair button').evaluate(el => getComputedStyle(el).backgroundColor),
    'rgb(211, 230, 251)'); // Ink, the default palette
  if (process.env.CB1_UI_SCREENSHOTS)
    await page.screenshot({path: path.join(process.env.CB1_UI_SCREENSHOTS, 'lg-pairing.png')});
  assert.equal(scans, 1);
  const field = page.getByLabel('Adresse IP de la TV');
  await field.fill('10.0.0.36');
  await page.click('[data-do=discover]');
  await page.getByText(/Recherche indisponible/).waitFor();
  assert.equal(await field.inputValue(), '10.0.0.36');
  for (const invalid of ['127.0.0.1','192.168.0.300','8.8.8.8','172.32.0.1','192.168.0.1:3001']) {
    await field.fill(invalid);
    await page.click('#pair button');
    assert.equal(await field.evaluate(el => el.validity.valid), false);
  }
  assert.deepEqual(attempts, []);
  await field.fill('172.16.0.35');
  await field.press('Enter');
  await page.waitForSelector('#feedback:text-is("TV indisponible")');
  assert.equal(await field.inputValue(), '172.16.0.35');
  await page.click('#pair button');
  await page.getByText(/Acceptez la demande/).waitFor();
  assert.deepEqual(attempts, ['172.16.0.35','172.16.0.35']);
  await page.click('[data-do=cancelPair]');
  assert.equal(await field.inputValue(), '172.16.0.35');
  assert.equal(await page.evaluate(() => document.querySelector('dialog section').scrollWidth <=
    document.querySelector('dialog section').clientWidth), true);
});

test('Studio and Remote follow the Kodi palette and Studio tab hover changes only inactive text', async t => {
  const cases = [
    ['Vert', '#72e79d', '#72e79d', '#344655'],
    ['Ink', '#e4e9f1', '#8aaaca', '#29435f'],
    ['Altair', '#d9b778', '#d9b778', '#293f5f'],
    ['Frost', '#71e7d2', '#8cb4e1', '#234969'],
    ['Boreal', '#65e8c9', '#65e8c9', '#17546a']
  ];
  for (const [id, [name, accent, track, focus]] of cases.entries()) {
    await t.test(name, async t => {
      const {page} = await fixture(t, {palette: id, omniphony: true});
      const rgb = hex => 'rgb(' + hex.slice(1).match(/../g).map(pair => parseInt(pair,16)).join(', ') + ')';
      await page.goto(studio);
      await page.waitForSelector('#profile-name');
      const readTab = el => {
        const s = getComputedStyle(el);
        return [s.color, s.borderBottomStyle === 'none' ? null : s.borderBottomColor, s.backgroundColor, s.boxShadow];
      };
      const checkTab = async (selector, selected) => {
        const button = page.locator(selector);
        const normal = await button.evaluate(readTab);
        if (selected) assert.deepEqual(normal.slice(0,2), [rgb(accent), rgb(accent)]);
        assert.deepEqual(normal.slice(2), ['rgba(0, 0, 0, 0)', 'none']);
        await button.hover();
        const hovered = await button.evaluate(readTab);
        if (selected) assert.deepEqual(hovered, normal);
        else {
          const text = await button.evaluate(el => getComputedStyle(el).getPropertyValue('--text').trim());
          assert.notEqual(hovered[0], normal[0]);
          assert.deepEqual(hovered, [rgb(text), ...normal.slice(1)]);
        }
      };
      await checkTab('[data-tab=tone]', true);
      await checkTab('[data-tab=color]', false);
      await page.click('#studio-navigation');
      assert.equal(await page.locator('#enabled:checked').evaluate(el => getComputedStyle(el).backgroundColor), rgb(track));
      await page.click('[data-page=omniphony]');
      await checkTab('[data-otab="0"]', true);
      await checkTab('[data-otab="1"]', false);
      await page.setViewportSize({width:390,height:844});
      await page.goto(studio);
      await page.click('#analyzer-toggle');
      await checkTab('.scope-tabs button[aria-controls=analyzer-history]', false);
      await page.goto(studio+'remote/');
      await page.waitForSelector('main [data-do=toggle]');
      assert.equal(await page.locator('main .timeline .line').evaluate(el =>
        getComputedStyle(el).getPropertyValue('--fill').trim()), track);
      const quick = page.locator('main .tools [data-do=quick]');
      await quick.hover();
      assert.equal(await quick.evaluate(el => getComputedStyle(el).backgroundColor), rgb(focus));
      if (name === 'Altair' || name === 'Boreal')
        assert.equal(await quick.locator('svg').evaluate(el => getComputedStyle(el).color), rgb(accent));
    });
  }
});

test('Studio keeps the output gamut above the mobile preview', async t => {
  const videoInfo = {
    input: {format:'Dolby Vision',profile:8,profileDetail:'8.1',gamut:'BT.2020'},
    output: {format:'Dolby Vision LLDV',width:3840,height:2160,hz:24,connector:'HDMI',
      linkSource:'readback',linkFormat:'YCbCr 4:2:2',linkBits:12,linkGamut:'BT.2020'}
  };
  const {page} = await fixture(t, {videoInfo});
  await page.setViewportSize({width:390,height:844});
  await page.goto(studio);
  await page.click('#mobile-image');
  await page.click('#mobile-player');
  await page.waitForSelector('#onscreen-info[data-presented="true"]');
  assert.equal(await page.textContent('#onscreen-output-format'), 'Dolby Vision LLDV');
  assert.equal(await page.textContent('#onscreen-output-detail'), 'YCbCr 4:2:2 · 12-bit · BT.2020');
  const info = await page.locator('#onscreen-info').boundingBox();
  assert.ok(info.y + info.height <= (await page.locator('.onscreen-stage').boundingBox()).y);
});

test('Omniphony edits the reference room, keeps the physical output locked and restores the room', async t => {
  const {page} = await fixture(t, {omniphony:true});
  const positions = {L:[-2,2,1.12],R:[2,2,1.12],C:[0,2,1.12],LFE:[2.4,2,.27],
    SL:[-2.6,-.6,1.12],SR:[2.6,-.6,1.12],BL:[-2,-2.8,1.12],BR:[2,-2.8,1.12]};
  const top = {TFL:[-1,1.5,2.7],TFR:[1,1.5,2.7],TBL:[-1,-1.5,2.7],TBR:[1,-1.5,2.7]};
  const presets = [{layout:'7.1',size:[6,7,3],positions},
    {layout:'7.1.4',size:[6,7,3],positions:{...positions,...top}}];
  const state = {serial:'8', generation:'1', active:3, default:0, input:'TrueHD', output:'TrueHD', passthrough:true};
  let reference = {revision:'0'}, seq = 0, writes = 0;
  await page.route(studio+'api', route => {
    const {op,tuning} = route.request().postDataJSON();
    const reply = data => route.fulfill({json:{ok:true,version:1,...state,...data}});
    if (op === 'omniStatus') return reply({});
    if (op === 'omniLayouts') return reply({presets,reference});
    if (op === 'omniSaveReference') {
      assert.equal(tuning.revision,reference.revision);
      reference = {...tuning,revision:String(++writes)};
      return reply({reference});
    }
    if (op === 'omniLevels') {
      const room = state.passthrough ? reference.room : null;
      const channels = Object.keys(room?.positions||positions).slice(0,state.passthrough ? 16 : 6);
      return reply({seq:++seq,rate:48000,referenceMix:state.passthrough,objects:[],audible:0,rms:.1,
        geometry:room?{...room,models:reference.models}:null,meters:channels.map(channel=>({channel,peak:.2}))});
    }
    return route.fallback();
  });
  await page.goto(studio);
  await page.click('#studio-navigation');
  await page.click('[data-page=omniphony]');
  await page.click('#audio-reference');
  await page.click('[data-cabinet=bookshelf]');
  await page.click('#audio-room-save');
  await page.waitForSelector('#audio-layout-editor',{state:'hidden'});
  assert.equal(reference.room,undefined,'appearance alone never selects a different audio layout');
  assert.deepEqual(reference.models,{L:'bookshelf'});
  await page.click('#audio-reference');
  await page.selectOption('#audio-room-preset','7.1.4');
  await page.selectOption('#audio-room-channel','TFL');
  assert.equal(await page.getAttribute('[data-cabinet=satellite]','aria-pressed'),'true');
  await page.click('[data-projection="1"]');
  const box = await page.locator('#audio-room-preview').boundingBox();
  const scale = Math.min((box.width-64)/6,(box.height-64)/7);
  const x = box.x+box.width/2-scale, y=box.y+box.height/2-1.5*scale;
  await page.mouse.move(x,y);
  await page.mouse.down();
  await page.mouse.move(x-0.4*scale,y+0.3*scale,{steps:5});
  await page.mouse.up();
  const field = page.locator('[data-position="0"]');
  assert.ok(Math.abs(Number(await field.inputValue())+1.4)<.05);
  await page.fill('[data-size="0"]','8');
  await page.keyboard.press('Tab');
  await page.fill('[data-position="2"]','9');
  await page.keyboard.press('Tab');
  assert.equal(await page.inputValue('[data-position="2"]'),'3');
  await page.click('#audio-room-save');
  await page.waitForSelector('#audio-preview .om-meter:nth-child(12)');
  assert.deepEqual(reference.room.size,[8,7,3]);
  assert.equal(reference.room.positions.TFL[2],3);
  assert.equal(await page.locator('#audio-scale').innerText().then(s=>s.includes('7.1.4')),true);
  await page.click('#audio-reference');
  await page.click('[data-footprint="6,6"]');
  assert.equal(await page.inputValue('[data-size="0"]'),'6');
  assert.equal(await page.inputValue('[data-size="1"]'),'6');
  await page.click('[data-footprint="5,8"]');
  assert.equal(await page.inputValue('[data-size="0"]'),'5');
  assert.equal(await page.inputValue('[data-size="1"]'),'8');
  assert.equal(await page.inputValue('[data-size="2"]'),'3');
  assert.equal(await page.inputValue('#audio-room-preset'),'7.1.4');
  await page.fill('[data-size="1"]','10');
  await page.keyboard.press('Tab');
  assert.equal(await page.locator('[data-footprint][aria-pressed=true]').count(),0);
  await page.click('#audio-room-reset');
  await page.click('#audio-room-cancel');
  assert.equal(writes,2);
  await page.click('#audio-reference');
  await page.waitForSelector('#audio-layout-editor[open]');
  state.passthrough=false; state.generation='2'; state.output='PCM 5.1';
  await page.waitForSelector('#audio-layout-editor',{state:'hidden'});
  await page.waitForSelector('#audio-reference',{state:'hidden'});
  await page.waitForFunction(()=>document.querySelector('#audio-scale').textContent.startsWith('5.1'));
  state.passthrough=true; state.generation='3'; state.output='TrueHD';
  await page.click('#audio-reference');
  await page.waitForSelector('#audio-layout-editor[open]');
  assert.equal(await page.inputValue('#audio-room-preset'),'7.1.4');
  assert.equal(await page.inputValue('[data-size="0"]'),'8');
  assert.equal(writes,2);
});

test('Headphones keep the saved virtual room out of Direct and measured BRIR playback', async t => {
  const {page} = await fixture(t, {omniphony:true});
  const state = {serial:'7',generation:'1',active:2,default:0,route:2,input:'TrueHD',output:'PCM 2.0'};
  const controls = {mode:'direct',source:'saf',radius:87.5,left:0,right:0,tracking:'off',reverb:false,reflections:false};
  const room = {layout:'3.0',size:[6,6,3],positions:{L:[-2,2,1.12],R:[2,2,1.12],C:[0,2,1.12]}};
  let seq=0, brir=true, saved={controls,processing:{},room};
  await page.route(studio+'api', route => {
    const {op,tuning} = route.request().postDataJSON();
    const reply = data => route.fulfill({json:{ok:true,version:1,...state,...data}});
    if(op==='omniStatus')return reply({});
    if(op==='omniTuning'||op==='omniSaveTuning'){
      if(tuning)saved=tuning;
      return reply({tuning:saved,channels:[],brir});
    }
    if(op==='omniLevels')return reply({seq:++seq,rate:48000,brir:true,virtualSpeakers:false,
      meters:[{channel:'L',peak:.1},{channel:'R',peak:.2}],objects:[],audible:0,rms:.1});
    return route.fallback();
  });
  await page.goto(studio);
  await page.click('#studio-navigation');
  await page.click('[data-page=omniphony]');
  const source='#audio-tuning select:has(option[value=brir])';
  const mode='#audio-tuning select:has(option[value=cascaded])';
  const plan=async count=>{
    assert.equal(await page.locator('#audio-plan [data-speaker]').count(),count);
    assert.equal(await page.isVisible('#audio-edit-layout'),count!==0);
    assert.equal(await page.isVisible('#audio-selection'),count!==0);
    if(!count)assert.deepEqual(await page.locator('#audio-plan text').allTextContents().then(a=>a.slice(-2)),['L','R']);
  };
  await page.waitForSelector(mode);
  assert.equal(await page.inputValue(mode),'direct');
  await plan(0);
  await page.selectOption(source,'brir');
  await plan(0);
  assert.match(await page.innerText('#audio-arrangement'),/BRIR/);
  await page.selectOption(source,'saf');
  assert.equal(await page.inputValue(mode),'direct');
  await page.selectOption(mode,'cascaded');
  await plan(3);
  await page.selectOption(source,'brir');
  await plan(0);
  await page.selectOption(source,'saf');
  await plan(3);
  await page.selectOption(source,'brir');
  await page.click('#audio-apply');
  await page.waitForSelector('#audio-apply',{state:'hidden'});
  assert.deepEqual(saved.room,room);
  assert.equal(saved.controls.source,'brir');
  await page.click('[data-otab="1"]');
  await page.waitForFunction(()=>document.querySelector('#audio-layout').textContent==='BRIR');
  assert.ok(await page.isHidden('#audio-keys span:first-child'));

  brir=false;
  await page.reload();
  await page.click('#studio-navigation');
  await page.click('[data-page=omniphony]');
  await page.waitForSelector(source);
  await plan(0);
  assert.match(await page.innerText('#audio-arrangement'),/Unavailable/);
  await page.selectOption(source,'saf');
  assert.equal(await page.inputValue(mode),'direct');
  assert.ok(await page.isEnabled('#audio-apply'));
});

test('Omniphony zooms the scene, resumes orbit after a pinch and resets the camera', async t => {
  const {page} = await fixture(t, {omniphony: true});
  const monitor = {serial: '8', generation: '1', active: 3};
  let seq = 0;
  await page.route(studio + 'api', route => {
    const {op} = route.request().postDataJSON();
    const reply = data => route.fulfill({json: {ok: true, version: 1, ...monitor, ...data}});
    if (op === 'omniStatus') return reply({input:'TrueHD', output:'TrueHD', default:3, requested:3});
    if (op === 'omniLevels') return reply({seq: ++seq, rate:48000, meters:[{channel:'L',peak:.1}],
      rms:.05, objects:[], audible:0});
    return route.fallback();
  });
  await page.goto(studio);
  await page.click('#studio-navigation');
  await page.click('[data-page=omniphony]');
  await page.click('[data-otab="1"]');
  await page.waitForSelector('#audio-live:not(:empty)');
  const canvas = page.locator('#audio-room');
  const view = () => canvas.evaluate(el => el.toDataURL());
  const box = await canvas.boundingBox();
  const x = Math.round(box.x + box.width/2), y = Math.round(box.y + box.height/2);
  const live = await page.locator('#audio-live').boundingBox();
  assert.equal(await page.evaluate(([x,y]) => document.elementFromPoint(x,y).id,
    [x,live.y + live.height/2]), 'audio-room', 'the gap between the scene controls passes gestures through');
  const original = await view();
  await canvas.dispatchEvent('wheel', {clientX:x, clientY:y, deltaY:-120, cancelable:true});
  const zoomed = await view();
  assert.ok(zoomed !== original, 'wheel zooms');
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x+30, y-15);
  await page.mouse.up();
  assert.ok(await view() !== zoomed, 'drag still rotates after a wheel zoom');
  await canvas.dblclick();
  assert.ok(await view() === original, 'double-click restores the initial framing');

  const cdp = await page.context().newCDPSession(page);
  await cdp.send('Emulation.setTouchEmulationEnabled', {enabled:true, maxTouchPoints:2});
  const finger = (id, offset) => ({id, x:x + offset, y});
  const touch = (type, ...touchPoints) => cdp.send('Input.dispatchTouchEvent', {type, touchPoints});
  await touch('touchStart', finger(1,-40), finger(2,40));
  await touch('touchMove', finger(1,-40), finger(2,80));
  await touch('touchEnd', finger(1,-40));
  const pinched = await view();
  assert.ok(pinched !== original, 'moving the second finger zooms');
  await touch('touchMove', finger(2,110));
  await touch('touchEnd');
  assert.ok(await view() !== pinched, 'the remaining finger rotates');
  await page.click('#audio-reset');
  assert.ok(await view() === original, 'the reset button also clears zoom');
});

test('Responsive Studio preserves all tabs and puts the analyzer at the bottom', async t => {
  const {page, player, requests} = await fixture(t);
  const screens = process.env.CB1_UI_SCREENSHOTS;
  for (const [width, height] of [[1440,900],[820,1180],[390,844]]) {
    await page.setViewportSize({width,height});
    await page.goto(studio);
    await page.waitForSelector('#profile-name');
    await page.waitForSelector('#playback-trigger');
    assert.equal(await page.textContent('#playback-input'), player.title);
    const menuButton = page.locator('#studio-navigation');
    assert.equal((await menuButton.textContent()).trim(), '');
    assert.ok(await menuButton.getAttribute('aria-label'));
    assert.ok(await menuButton.locator('svg').isVisible());
    assert.ok((await menuButton.boundingBox()).width >= 44);
    await menuButton.click();
    const language=await page.locator('#studio-language').boundingBox();
    const logout=await page.locator('#sign-out').boundingBox();
    assert.ok(language.x+language.width<=logout.x && Math.abs(language.y-logout.y)<1);
    await page.keyboard.press('Escape');
    await page.click('#playback-trigger');
    const fields=await page.locator('#playback-menu .playback-field:visible').evaluateAll(rows=>
      rows.map(row=>row.children[1].getBoundingClientRect().x));
    assert.ok(fields.length>=2 && Math.max(...fields)-Math.min(...fields)<1);
    await page.keyboard.press('Escape');
    const checkWidth = async () => {
      assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= document.documentElement.clientWidth + 2));
    };
    for (const tab of ['tone','luminance','color','calibration']) {
      const tabButton = page.locator('[data-tab='+tab+']');
      await tabButton.click();
      await tabButton.hover();
      assert.equal(await tabButton.evaluate(el=>getComputedStyle(el).backgroundColor),'rgba(0, 0, 0, 0)');
      assert.equal(await tabButton.evaluate(el=>getComputedStyle(el).borderBottomColor),await tabButton.evaluate(el=>getComputedStyle(el).color));
      assert.equal(await page.isVisible('#graph-panel'),tab==='tone');
      assert.equal(await page.isVisible('#tone-controls'),tab==='tone');
      assert.equal(await page.isVisible('#tweak-panel'),tab!=='tone');
      await checkWidth();
      if (screens) await page.screenshot({path:path.join(screens,'v28-'+width+'-'+tab+'.png')});
    }
    await page.click('[data-tab=tone]');
    await page.click('#profile-more');
    for (const button of ['#export-json','#remove-profile','#restore','#save-as'])
      assert.equal(await page.isVisible(button),true);
    await page.keyboard.press('Escape');
    const shortcuts=page.locator('.scope-shortcuts button:visible');
    assert.equal(await shortcuts.count(),width>900?4:0);
    if(width>900){
      assert.ok(!requests.includes('videoAnalyzer'));
      const targets=['analyzer-histogram-scale','analyzer-scale','waveform-view','analyzer-domain'];
      for(const [index,id] of targets.entries()){
        await shortcuts.nth(index).click();
        assert.equal(await shortcuts.count(),0);
        assert.equal(await page.evaluate(()=>document.activeElement.id),id);
        assert.equal(await page.locator('.analyzer-chart:visible').count(),4);
        await page.click('#analyzer-toggle');
      }
    }
    await page.click('#analyzer-toggle');
    assert.equal(await page.isVisible('#analyzer-body'),true);
    const tabs = await page.isVisible('.scope-tabs');
    assert.equal(await page.isVisible('.analyzer-chart:first-child header h3'), !tabs);
    assert.ok(await page.isVisible('#analyzer-histogram-scale'));
    assert.ok(await page.evaluate(() => {
      const first = document.querySelector('#analyzer-highlight-mask');
      const peak = document.querySelector('#analyzer-input-peak');
      return Boolean(first.compareDocumentPosition(peak) & Node.DOCUMENT_POSITION_FOLLOWING);
    }));
    if (screens) await page.screenshot({path:path.join(screens,'v28-'+width+'-analyzer.png')});
    await page.click('#analyzer-toggle');
    assert.equal(await page.isVisible('#analyzer-body'),false);
    if (width <= 900) {
      const area = await page.locator('#video-analyzer').boundingBox();
      assert.ok(area.y + area.height <= height + 2 && area.y + area.height >= height - 3);
    }
    for (const panel of ['assignments','playback-settings','display','logs','system']) {
      await page.click('#studio-navigation');
      await page.click('[data-page='+panel+']');
      await page.waitForSelector('#'+panel,{state:'visible'});
      await checkWidth();
      if (screens) await page.screenshot({path:path.join(screens,'v28-'+width+'-'+panel+'.png')});
    }
  }
});

test('Remote keeps the compact strip and the native context action in idle and playback', async t => {
  const {page,player,requests} = await fixture(t);
  player.canPause = true;
  const screens = process.env.CB1_UI_SCREENSHOTS;
  await page.setViewportSize({width:390,height:844});
  await page.goto(studio+'remote/');
  await page.waitForSelector('main [data-do=toggle]');
  assert.equal(await page.locator('main nav button[data-do=pad] span').isVisible(),false);
  assert.equal(await page.locator('main [data-do=toggle]').evaluate(el=>getComputedStyle(el).backgroundColor),'rgba(0, 0, 0, 0)');
  const checkTransport = async container => {
    const sizes = await page.locator(container+' .transport :is([data-do=toggle],[data-do=stop]) path')
      .evaluateAll(paths => paths.map(path => {
        const {width, height} = path.getBoundingClientRect();
        return [width, height, getComputedStyle(path).strokeWidth];
      }));
    assert.equal(sizes.length, 2);
    assert.deepEqual(sizes[0],sizes[1]);
  };
  for (const [width,height] of [[1440,900],[844,390],[390,844]]) {
    await page.setViewportSize({width,height});
    await checkTransport('main');
    if (screens) await page.screenshot({path:path.join(screens,'v28-'+width+'-remote.png')});
  }
  await page.click('main [data-do=pad]');
  await page.waitForSelector('dialog .wheel');
  await checkTransport('dialog');
  await page.click('dialog [data-do=context]');
  await page.click('dialog [data-do=close]');
  player.playing=false;
  await page.waitForSelector('main .wheel');
  assert.equal(await page.locator('main nav button[data-do=context]').count(),0);
  const done=page.waitForRequest(r=>r.url()===studio+'remote/api'&&r.postDataJSON().op==='remoteAction'&&r.postDataJSON().action==='context');
  await page.locator('main [data-do=ok]').click({delay:650});
  await done;
  if (screens) await page.screenshot({path:path.join(screens,'v28-390-idle.png')});
});
test('Remote keeps the poster and icon controls when Omniphony is available', async t => {
  const {page,player} = await fixture(t);
  player.audio = [{index: 0, name: 'English'}];
  await page.route(studio+'remote/api', route => {
    const {op,command} = route.request().postDataJSON();
    const reply = data => route.fulfill({json: {ok: true, version: 1, ...data}});
    if (op === 'remoteState')
      return reply({player, volume: 40, muted: false, omniphony: true});
    if (command === 'poster')
      return reply({poster: 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVQIW2P4//8/AwAI/AL+KDvqeAAAAABJRU5ErkJggg=='});
    return route.fallback();
  });
  await page.setViewportSize({width: 390, height: 844});
  await page.goto(studio+'remote/');
  await page.waitForSelector('main .art img:not(.wash)');
  assert.equal(await page.locator('main .tools button:visible').count(), 4);
  assert.equal(await page.locator('main .tools button span, main nav button span:visible').count(), 0);
  assert.ok(await page.isVisible('main [data-do=tracks] [data-icon=dialogue]'));
  assert.ok(await page.locator('main .art img:not(.wash)').evaluate(image => image.clientWidth >= innerWidth * .9));
  await page.setViewportSize({width: 844, height: 390});
  assert.ok(await page.locator('main .art img:not(.wash)').evaluate(image => image.clientWidth < innerWidth / 2));
  await page.click('main [data-do=tracks]');
  assert.ok(await page.isVisible('[data-do=tracksTab-render]'));
});

test('Remote keeps the selected track panel open when changing or resetting delay', async t => {
  const {page,player} = await fixture(t);
  player.audio=[{index:0,name:'English'}];
  await page.setViewportSize({width:390,height:844});
  await page.goto(studio+'remote/');
  await page.click('main [data-do=tracks]');
  for (const key of ['audio','subs']) {
    await page.click('[data-do=tracksTab-'+key+']');
    const pane=page.locator('dialog [data-track='+key+']');
    const original=await pane.elementHandle();
    for (const suffix of ['Later','Earlier','Reset']) {
      const action=key+suffix;
      const request=page.waitForRequest(r=>r.url()===studio+'remote/api'&&r.postDataJSON().action===action);
      await pane.locator('[data-do='+action+']').click();
      assert.equal((await request).postDataJSON().serial,player.serial);
      assert.ok(await original.isVisible());
    }
  }
});

test('Dynamic source graph, base picker and adjustment sliders remain available on a phone', async t => {
  const {page,profile} = await fixture(t);
  profile.advanced.baseCurve='dynamic-compression';
  profile.advanced.dynamicCompression={thresholdNits:25,strength:.8};
  profile.advanced.autoPeak=false;
  profile.advanced.tonalRanges=[
    {name:'Midtones',type:'around',anchorNits:120,gainStops:.5,widthStops:2,shape:'standard',enabled:true},
    {name:'Shadows',type:'lowShelf',anchorNits:5,gainStops:.5,widthStops:1.5,shape:'standard',enabled:true}
  ];
  await page.route(studio+'api', async route=>{
    const req=route.request().postDataJSON();
    if(req.op!=='previewQuick')return route.fallback();
    const base=[[0,0],[120,120],[500,400],[1000,600]];
    const points=[[0,0],[120,155],[500,455],[1000,600]];
    return route.fulfill({json:{ok:true,version:1,scope:'source-to-output-luminance',
      points,sourcePoints:points,basePoints:base,outputPoints:[[0,0],[120,155],[600,600]],
      sourcePeakNits:1000,resolvedPeakNits:600,gainScale:1,dynamicPeakNits:[850,80],
      bases:[{key:'dynamic-compression',enabled:true},{key:'hdr-compressor',enabled:true}]}});
  });
  await page.setViewportSize({width:390,height:844});
  await page.goto(studio);
  await page.waitForSelector('#profile-name');
  await page.waitForSelector('#curve-graph .dtm-base-line');
  assert.equal(await page.isVisible('#legend-dtm-base'),true);
  const themeState = await page.evaluate(() => {
    const root = document.documentElement;
    const saved = root.dataset.palette;
    const marks = ['Vert', 'Ink', 'Altair', 'Frost', 'Boreal'].map(name => {
      root.dataset.palette = name;
      const stroke = getComputedStyle(document.querySelector('#curve-graph .curve-line')).stroke;
      const stops = Array.from(document.querySelectorAll('#curve-spectrum stop'), s => getComputedStyle(s).stopColor);
      return {stroke, stops, fixed: getComputedStyle(document.body).backgroundAttachment.split(',').every(layer => layer.trim() === 'fixed')};
    });
    root.dataset.palette = saved;
    return marks;
  });
  assert.equal(themeState[0].stroke, 'rgb(169, 215, 243)');
  assert.equal(themeState[2].stroke, 'rgb(235, 200, 135)');
  for (const i of [3, 4]) {
    assert.match(themeState[i].stroke, /#curve-spectrum/);
    assert.equal(new Set(themeState[i].stops).size, 3);
    assert.ok(themeState[i].fixed);
  }
  assert.notDeepEqual(themeState[3].stops, themeState[4].stops);
  assert.equal(await page.locator('#curve-graph .dtm-filter-fill').count(),1);
  assert.deepEqual(await page.locator('#curve-graph .axis-caption').allTextContents(),['Nits output','Nits input']);
  assert.ok((await page.locator('.mobile-view-segments').boundingBox()).height<=34);
  assert.equal(await page.locator('#base-compressor-icon svg path').getAttribute('d'),'M2 20C8 14 9 8 15 6Q18 5 22 5');
  // The graph must remain readable while a simulated peak is being edited.
  await page.click('#simulate-peak');
  await page.waitForSelector('#curve-graph .simulated-dot');
  const firstPeak=await page.locator('.simulated-dot').getAttribute('cx');
  const preview=page.waitForRequest(r=>r.url()===studio+'api'&&r.postDataJSON().op==='previewQuick'&&
    r.postDataJSON().dynamicPeakNits?.[0]===450);
  await page.locator('#simulated-peak').fill('450');
  await preview;
  await page.waitForFunction(x=>document.querySelector('.simulated-dot')?.getAttribute('cx')!==x,firstPeak);
  assert.equal(await page.isVisible('#graph-tools'),false);
  assert.ok(await page.isVisible('#fold-base'));
  await page.click('#fold-base');
  assert.equal(await page.getAttribute('#fold-base','aria-expanded'),'false');
  assert.equal(await page.isVisible('#dynamic-compression-controls'),false);
  for(const id of ['#base-curve','#output-peak-nits','#simulated-peak','.tonal-row .fold-band'])
    assert.ok(await page.locator(id).first().isVisible());
  await page.click('#fold-base');
  assert.ok(await page.isVisible('#dynamic-compression-controls'));
  assert.ok(await page.evaluate(()=>document.querySelector('#peak-simulation').getBoundingClientRect().top>=
    document.querySelector('#curve-graph').getBoundingClientRect().bottom));
  await page.setViewportSize({width:1440,height:900});
  // The moving selection is a separate layer behind the buttons.
  for(const id of ['frame-crop','frame-fit']){
    const option=page.locator('#'+id);
    await option.hover();
    await option.click();
    assert.equal(await option.getAttribute('aria-pressed'),'true');
    assert.ok(await option.evaluate(button=>{
      const group=button.parentElement;
      const marker=getComputedStyle(group,'::before');
      return parseFloat(getComputedStyle(button).borderRadius)>=button.offsetHeight/2 &&
        (marker.content==='none'||parseFloat(marker.borderRadius)>=parseFloat(marker.height)/2);
    }));
  }
  await page.click('#fold-base');
  assert.equal(await page.isVisible('#dynamic-compression-controls'),false);
  assert.equal(await page.isVisible('#adaptation-speed-control'),false);
  for(const id of ['#base-curve','#output-peak-nits','#simulated-peak','.tonal-row .fold-band'])
    assert.ok(await page.locator(id).first().isVisible());
  assert.equal(await page.locator('#simulated-peak').inputValue(),'450');
  assert.equal(await page.isDisabled('#save-profile'),true);
  await page.click('#simulate-peak');
  assert.equal(await page.locator('.simulated-curve').count(),0);
  await page.click('#fold-base');
  assert.ok(await page.isVisible('#dynamic-compression-controls'));
  await page.setViewportSize({width:390,height:844});
  await page.click('#add-tonal');
  assert.equal(await page.locator('#add-filter-menu:popover-open [data-add-filter]').count(),7);
  await page.keyboard.press('Escape');
  assert.equal(await page.locator('.tonal-row').count(),2);
  await page.click('#mobile-graph-settings');
  for(const control of ['#graph-source','#graph-output','#input-peak-auto','#input-peak-manual','#graph-input-zoom','#graph-near-black'])
    assert.equal(await page.isVisible(control),true);
  await page.keyboard.press('Escape');
  await page.click('#base-curve');
  await page.waitForSelector('#base-curve-options:popover-open');
  assert.ok(await page.locator('#base-curve-options svg').count()>0);
  assert.match(await page.locator('#base-curve-options').evaluate(menu=>
    getComputedStyle(menu,'::backdrop').backdropFilter), /blur/);
  await page.keyboard.press('Escape');
  for(const id of ['#dynamic-compression-range-thresholdNits','#dynamic-compression-range-strength']){
    assert.equal(await page.isVisible(id),true);
    const rect=await page.locator(id).boundingBox();
    assert.ok(rect.x>=0&&rect.x+rect.width<=390);
  }
  await page.waitForSelector('.tonal-row');
  const folded=page.locator('.tonal-row .fold-band[aria-expanded=false]').first();
  if(await folded.count())await folded.click();
  const sliders=page.locator('.tonal-row input[type=range]');
  assert.ok(await sliders.count()>0);
  assert.ok(await sliders.first().isVisible());
  for(const slider of await page.locator('.tonal-row input[type=range]:visible').all()){
    const aligned=await slider.evaluate(input=>{
      const label=input.closest('.tonal-cell').querySelector('.tonal-field-label').getBoundingClientRect();
      const rail=input.getBoundingClientRect();
      const value=input.closest('.tonal-cell').querySelector('.tonal-value').getBoundingClientRect();
      return label.bottom<=rail.top && value.bottom<=rail.top && value.left>=label.right-1;
    });
    assert.ok(aligned);
  }
  if(process.env.CB1_UI_SCREENSHOTS){
    if(await folded.count()===1)await page.locator('.tonal-row .fold-band[aria-expanded=true]').first().click();
    await page.screenshot({path:path.join(process.env.CB1_UI_SCREENSHOTS,'v28-390-dynamic.png'),fullPage:true});
  }
  await page.click('#add-tonal');
  await page.click('[data-add-filter="shadowLift"]');
  await page.waitForSelector('[data-range="2"] .fold-band[aria-expanded=true]');
  await page.click('#add-tonal');
  assert.equal(await page.locator('#add-filter-menu [data-add-filter="shadowLift"]').count(),0);
  await page.click('[data-add-filter="compressor"]');
  await page.waitForSelector('[data-range="3"] .fold-band[aria-expanded=true]');
  assert.equal(await page.isVisible('#add-tonal'),false);
});

test('SDR gamma shares the peak row and the curve wash follows the palette', async t => {
  const {page, profile, player} = await fixture(t);
  player.playing = false;
  await page.addInitScript(id => localStorage.setItem('cb1-studio-last-profile',id), profile.id);
  Object.assign(profile, {route: 2, targetNits: 100, gamma: 2.2});
  Object.assign(profile.advanced, {baseCurve: 'hdr-to-sdr', conversionPreset: true, autoPeak: false});
  await page.goto(studio);
  const gamma = page.locator('#sdr-output-gamma');
  await gamma.waitFor();
  await page.waitForSelector('#curve-wash stop', {state:'attached'});
  for (const width of [1440,390]) {
    await page.setViewportSize({width,height:844});
    const peak = await page.locator('#output-peak-nits').boundingBox();
    const box = await gamma.boundingBox();
    assert.ok(peak.x + peak.width <= box.x && Math.abs(peak.y - box.y) < 5);
  }
  const step = n => page.locator('[data-base-control="sdr-output-gamma"][data-base-step="'+n+'"]');
  const accepted = value => page.waitForFunction(expected => {
    const field = document.getElementById('sdr-output-gamma');
    return !field.disabled && field.value === expected;
  }, value);
  await step(1).click();
  await accepted('2.3');
  await step(-1).click();
  await accepted('2.2');
  await gamma.selectOption('2.8');
  await accepted('2.8');
  assert.ok(await step(1).isDisabled());
  await gamma.selectOption('0');
  await accepted('0');
  assert.ok(await step(-1).isDisabled());
  const marks = await page.evaluate(() => ['Ink','Vert','Altair','Frost','Boreal'].map(name => {
    document.documentElement.dataset.palette = name;
    const style = selector => getComputedStyle(document.querySelector(selector));
    return [style('#curve-wash stop').stopColor,style('.curve-line').stroke,
      getComputedStyle(document.querySelector('#output-controls'),'::before').borderLeftColor];
  }));
  for (const [wash,stroke] of marks) assert.equal(wash,stroke);
  for (const i of [0,2]) assert.equal(new Set(marks.map(row => row[i])).size,5);
});

test('Base values fit before the rail, and expansion uses percentages end to end', async t => {
  const {page, profile} = await fixture(t);
  await page.route(studio+'locales/fr_fr.po',route=>route.fulfill({body:''}));
  await page.addInitScript(()=>localStorage.setItem('cb1-studio-language','fr_fr'));
  profile.targetNits = 10000;
  Object.assign(profile.advanced, {baseCurve:'hdr-compressor', conversionPreset:true,
    autoPeak:false, compressor:{thresholdNits:9999, ratio:4, kneeStops:0.5}});
  await page.goto(studio);
  await page.locator('#compressor-thresholdNits').waitFor();
  assert.equal(await page.locator('label[for=compressor-thresholdNits]').innerText(), 'Seuil');
  assert.equal(await page.locator('label[for=compressor-kneeStops]').innerText(), 'Coude');
  for(const width of [1920,1536,1366,1024,390,320]){
    await page.setViewportSize({width,height:1000});
    const peak = await page.locator('.output-peak-fields').evaluate(fields => {
      const rect = selector => fields.querySelector(selector).getBoundingClientRect();
      const label = rect('label'), number = rect('input'), unit = rect('.recipe-value span');
      const heading = document.getElementById('base-mapping-heading').getBoundingClientRect();
      return {offset: label.left + label.width / 2 - (number.left + unit.right) / 2,
        top: label.top - heading.top, fits: fields.querySelector('input').scrollWidth <= number.width + 1};
    });
    assert.ok(peak.fits && Math.abs(peak.offset) <= 1, JSON.stringify({width,peak}));
    if (width >= 1536) assert.ok(Math.abs(peak.top) <= 1, JSON.stringify({width,peak}));
    const rows = await page.locator('#compressor-controls .compressor-field').evaluateAll(fields =>
      fields.map(row=>{
        const value=row.querySelector('input[type=number]');
        const rail=row.querySelector('input[type=range]').getBoundingClientRect();
        const reading=row.querySelector('.recipe-value').getBoundingClientRect();
        const plus=row.querySelector('[data-base-step="1"]').getBoundingClientRect();
        const edge=row.getBoundingClientRect().right;
        return {fits:value.scrollWidth<=value.clientWidth+1, gap:edge-plus.right,
          left:reading.right<=rail.left, above:reading.bottom<=rail.top};
      }));
    assert.equal(rows.length,3);
    for(const row of rows){
      assert.ok(row.fits && row.gap>=9, JSON.stringify({width,row}));
      assert.ok(width>=1366?row.left:row.left||row.above);
    }
  }
  profile.advanced.baseCurve='cb1-dynamic-expansion';
  delete profile.advanced.compressor;
  profile.advanced.dynamicExpansion={startRatio:0.05,strength:0.5,limitHighlights:true};
  await page.reload();
  const field = page.locator('#dynamic-expansion-start');
  await field.waitFor();
  const range = page.locator('#dynamic-expansion-range-start');
  assert.equal(await range.inputValue(),'5');
  const updated = page.waitForRequest(r=>r.url()===studio+'api'&&r.postDataJSON().op==='previewQuick'&&
    JSON.stringify(r.postDataJSON()).includes('"startRatio":0.37'));
  await range.fill('37');
  await updated;
  await page.waitForFunction(()=>!document.querySelector('#dynamic-expansion-start').disabled);
  assert.equal(await field.inputValue(),'37');
  await field.fill('100');
  await field.press('Enter');
  await page.waitForFunction(()=>document.querySelector('#dynamic-expansion-range-start').value==='100');
  assert.ok(await page.locator('[data-base-control="dynamic-expansion-start"][data-base-step="1"]').isDisabled());
});

test('Remote keeps the slider anchored when switching LG and Kodi volume', async t => {
  const {page, player} = await fixture(t);
  await page.route(studio + 'remote/api', async route => {
    const {op, command} = route.request().postDataJSON();
    if (op === 'remoteState')
      return route.fulfill({json: {ok: true, player, volume: 100, muted: false, passthrough: false}});
    if (op === 'remoteService' && ['config', 'status'].includes(command))
      return route.fulfill({json: {ok: true, enabled: true, paired: true, online: true, volume: 7, muted: false}});
    return route.fallback();
  });
  await page.goto(studio + 'remote/');
  const bar = page.locator('main > .volume');
  const source = bar.locator('[data-do=speaker]');
  await bar.locator('output:text-is("7")').waitFor();
  for (const [width, height] of [[320, 640], [390, 844], [844, 390]]) {
    await page.setViewportSize({width, height});
    const layout = () => bar.evaluate(el => [...el.children].map(c => {
      const {x, width} = c.getBoundingClientRect();
      return [x, width];
    }));
    const tv = await layout();
    assert.ok(tv.at(-1)[0] + tv.at(-1)[1] <= width);
    await source.click();
    assert.equal(await bar.locator('output').innerText(), '100');
    assert.deepEqual(await layout(), tv);
    await source.click();
    assert.equal(await bar.locator('output').innerText(), '7');
    assert.deepEqual(await layout(), tv);
  }
});

test('music keeps its own renderer and exposes queue controls instead of movie tracks', async t => {
  const {page,player}=await fixture(t,{omniphony:true});
  await page.setViewportSize({width:390,height:844});
  const writes=[];
  const status={serial:'8',musicDefault:1,default:0,input:'',active:0,requested:0};
  await page.route(studio+'**/api', async route=>{
    const req=route.request().postDataJSON();
    const ok=data=>route.fulfill({json:{ok:true,version:1,...data}});
    if(req.op==='omniSet'){
      writes.push(req);
      status.musicDefault=req.mode;
      return ok(status);
    }
    if(req.op==='omniStatus')return ok(status);
    if(req.op==='remoteState')return ok({player,omniphony:true,palette:1,volume:54,muted:false});
    if(req.op==='remoteAction'){writes.push(req);return ok({});}
    return route.fallback();
  });
  await page.goto(studio);
  await page.waitForSelector('#profile-name');
  await page.click('#studio-navigation');
  await page.click('[data-page=omniphony]');
  await page.selectOption('#audio-media','music');
  await page.click('[data-odefault="2"]');
  await page.waitForFunction(()=>document.querySelector('[data-odefault="2"] em')?.hidden===false);
  assert.equal(writes.length,1);
  assert.equal(writes[0].scope,'musicDefault');
  assert.equal(writes[0].expected,1);
  assert.equal(status.default,0);
  Object.assign(player,{music:true,audio:[{codec:'FLAC',index:0}],position:0,total:2,queue:[{index:0,label:'First'},{index:1,label:'Second'}]});
  await page.goto(studio+'remote/');
  await page.waitForSelector('[data-do=musicRender]');
  assert.equal(await page.locator('main [data-do=info]').count(),0);
  await page.click('main [data-do=chapters]');
  const picked=page.waitForRequest(r=>r.method()==='POST'&&r.postDataJSON()?.action==='song');
  await page.click('[data-do=song-1]');
  await picked;
  assert.equal(writes.at(-1).action,'song');
  assert.equal(writes.at(-1).value,1);
  assert.equal(writes.at(-1).serial,player.serial);
});
