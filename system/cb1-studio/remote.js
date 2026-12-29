// SPDX-License-Identifier: GPL-2.0-or-later
'use strict';

const paths = {
  down: 'M6 9l6 6 6-6',
  refresh: 'M20 5v6h-6M20 11a8 8 0 1 0-1.6 6',
  up: 'M6 15l6-6 6 6',
  left: 'M15 6l-6 6 6 6',
  right: 'M9 6l6 6-6 6',
  chev: 'M7 10l5 5 5-5',
  back: 'M9 5l-6 6 6 6M3 11h11a6.5 6.5 0 0 1 6.5 6.5V19',
  home: 'M3 10.3 10.8 3.5q1.2-1 2.4 0l7.8 6.8V19a2 2 0 0 1-2 2h-4.5v-6a1 1 0 0 0-1-1h-3a1 1 0 0 0-1 1v6H5a2 2 0 0 1-2-2Z',
  more: 'M5 12h.1M12 12h.1M19 12h.1',
  close: 'M6 6l12 12M6 18L18 6',
  pause: 'M5 5h4v14H5zM15 5h4v14h-4z',
  play: 'M6 4l14 8-14 8Z',
  stop: 'M7 5h10q2 0 2 2v10q0 2-2 2H7q-2 0-2-2V7q0-2 2-2Z',
  prev: 'M5 5v14M19 5L8 12l11 7z',
  next: 'M19 5v14M5 5l11 7-11 7z',
  less: 'M5 12h14',
  add: 'M5 12h14M12 5v14',
  volume: 'M3 9h4l5-4v14l-5-4H3zM16 9q3 3 0 6M19 6q6 6 0 12',
  mute: 'M3 9h4l5-4v14l-5-4H3zM16 10l5 5M21 10l-5 5',
  screen: 'M4.5 4h15Q22 4 22 6.5V15q0 2.5-2.5 2.5h-15Q2 17.5 2 15V6.5Q2 4 4.5 4ZM8 21h8',
  input: 'M10 4h11v16H10M2 12h13M10 7l5 5-5 5',
  remote: 'M8 2h8q2 0 2 2v16q0 2-2 2H8q-2 0-2-2V4q0-2 2-2M12 6a2.5 2.5 0 1 0 .01 0M10 15h.2M14 15h.2M10 18h.2M14 18h.2',
  adjust: 'M3 7h3m5 0h10M3 17h10m5 0h3M8.5 4.5a2.5 2.5 0 1 0 .01 0M15.5 14.5a2.5 2.5 0 1 0 .01 0',
  kbd: 'M4 5h16a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2M6 9h.1M10 9h.1M14 9h.1M18 9h.1M6 12h.1M10 12h.1M14 12h.1M18 12h.1M8 15h8',
  film: 'M3 4h18v16H3ZM7 4v16M17 4v16M3 9h4M3 15h4M17 9h4M17 15h4',
  tick: 'M4 12l5 5L20 6',
  settings: 'M10 2h4l.7 2.6 2 .9 2.3-1.2 2.5 3.8-1.9 1.8v4.2l1.9 1.8-2.5 3.8-2.3-1.2-2 .9L14 22h-4l-.7-2.6-2-.9L5 19.7l-2.5-3.8 1.9-1.8V9.9L2.5 8.1 5 4.3l2.3 1.2 2-.9zM12 8.5a3.5 3.5 0 1 0 .01 0',
  back10: 'M2.6 3.2v5h5M2.9 8A9.85 9.85 0 1 1 3.1 16.8',
  fwd10: 'M21.4 3.2v5h-5M21.1 8A9.85 9.85 0 1 0 20.9 16.8',
  power: 'M12 2v9M6 5a9 9 0 1 0 12 0',
  search: 'M17 10a7 7 0 1 1-14 0 7 7 0 1 1 14 0M15.2 15.2L21 21',
  infoTV: 'M4 3h16q2 0 2 2v11q0 2-2 2H4q-2 0-2-2V5q0-2 2-2M9 21h6M12 10v4M12 7h.01',
  dialogue: 'M5 3.5h14A2.5 2.5 0 0 1 21.5 6v9a2.5 2.5 0 0 1-2.5 2.5h-8L6 21v-3.5H5A2.5 2.5 0 0 1 2.5 15V6A2.5 2.5 0 0 1 5 3.5ZM7 8.5h10M7 12.5h6',
  library: 'M7 2.5h10M4.5 5.5h15M4.5 8.5h15A2.5 2.5 0 0 1 22 11v7.5a2.5 2.5 0 0 1-2.5 2.5h-15A2.5 2.5 0 0 1 2 18.5V11a2.5 2.5 0 0 1 2.5-2.5ZM10 12.25v5l4.5-2.5Z',
  save: 'M5 3h11l5 5v13H3V3Zm2 0v6h9V3M7 21v-8h10v8',
  quick: 'M3 8h13l-3.5-3.5M21 16H8l3.5 3.5M3 16h.1M21 8h.1'
};
const $ = selector => document.querySelector(selector);
const each = (selector, fn) => document.querySelectorAll(selector).forEach(fn);
const safe = value => String(value ?? '').replace(/[&<>"']/g, c =>
  ({'&':'&amp;', '<':'&lt;', '>':'&gt;', '"':'&quot;', "'":'&#39;'})[c]);
// Remote uses English independently of the language selected in Studio.
const t = en => en;

function icon(key) {
  if (key === 'omniphony')
    return '<svg data-icon="omniphony" aria-hidden="true" viewBox="0 0 48 48"><path d="M5 17V13L24 3 43 13V17M5 31V35L24 45 43 35V31M5 13 12 16.57M43 13 36 16.57M24 45V35" stroke-width="2.7"/><path d="M3 24H8C14 24 14 29.7 18.5 29.7C23 29.7 25 18.3 29.5 18.3C34 18.3 34 24 40 24H45" stroke-width="3"/></svg>';
  if (key === 'analyzer')
    return '<svg aria-hidden="true" viewBox="0 0 30 24"><path d="M3 9v6 M9 5v14 M15 2v20 M21 5v14 M27 9v6"/></svg>';
  return `<svg aria-hidden="true" data-icon="${key}" viewBox="0 0 24 24"><path d="${paths[key]}"/>${
    key.endsWith('10') ? '<text x="12" y="16">10</text>' : key==='screen' ? '<text x="12" y="13.5">LG</text>' : ''}</svg>`;
}
function button(action, key, label, caption = false, extra = '') {
  return `<button type="button" data-do="${action}" title="${safe(label)}" aria-label="${safe(label)}" ${extra}>${
    key ? icon(key) : ''}${caption || !key ? '<span>'+safe(label)+'</span>' : ''}</button>`;
}
const fmt = seconds => {
  const s = Math.max(0, Math.floor(seconds || 0));
  return (s >= 3600 ? Math.floor(s/3600)+':' : '') +
    [Math.floor(s/60)%60,s%60].map(n => String(n).padStart(2,'0')).join(':');
};
const main = $('main'), sheet = $('dialog'), body = $('dialog section');

let state = {}, player = {}, tv = {}, screen = '', trail = [];
let pairAddress = '';
let timer, messageTimer, active = true, updating = false, refreshingTV = false;
let progressTimer, sampledAt = 0, openingUntil = 0, queuedDelay;
let serviceReady = false, volumeTarget = '', titleKey, nextTV = 0;
const paired = () => tv.enabled && tv.paired;
const errors = {
  'stale-player': t('Playback changed','La lecture a changé'),
  'keyboard-unavailable': t('Open the Kodi keyboard first','Ouvrez d’abord le clavier dans Kodi'),
  'passthrough': t('Volume controlled by the receiver','Volume géré par l’ampli'),
  'not-supported': t('Unavailable on this TV','Indisponible sur ce téléviseur'),
  'picture-changed': t('TV settings changed. Refresh first.','Les réglages ont changé. Actualisez la page.'),
  'not-confirmed': t('Change not confirmed by TV','Modification non confirmée par la TV'),
  'forget-first': t('Forget the previous TV before pairing another one.','Oubliez la TV précédente avant d’en associer une autre.'),
  'pair-refused': t('Pairing declined','Association refusée'),
  'tv-changed': t('Check the TV and pair again','Vérifiez la TV et renouvelez l’association'),
  'mac-required': t('Enter the TV MAC address to wake it','Ajoutez l’adresse MAC de la TV pour la réveiller'),
  'tv-offline': t('TV unavailable','TV indisponible'),
  'analyzer-unavailable': t('Analyzer unavailable','Analyseur indisponible'),
  'stale-settings':t('The default has changed. Check it and try again.','Le choix par défaut a changé. Vérifiez-le avant de réessayer.'),
  'settings-error':t('Could not save the default.','Impossible d’enregistrer le choix par défaut.'),
  'invalid-request': t('Check the value','Vérifiez la valeur'),
  'service-unavailable': t('Check the CB1 Remote service in Kodi','Vérifiez le service CB1 Remote dans Kodi')
};
function notify(message) {
  const feedback = $('#feedback');
  feedback.textContent = message;
  feedback.showPopover();
  clearTimeout(messageTimer);
  messageTimer = setTimeout(() => feedback.hidePopover(), 3200);
}
function report(error) {
  if (active || error.message !== 'unavailable')
    notify(errors[error.message] || t('Unable to complete the action','Action impossible'));
}
function reconnecting(waiting) {
  if (main.inert === waiting) return;
  main.inert = body.inert = waiting;
  $('#reconnect').hidden = !waiting;
  const message = t('Reconnecting to Kodi…','Reconnexion à Kodi…');
  $('#reconnect span').textContent = waiting ? message : '';
  if (sheet.open) {
    const heading = $('#heading');
    if (waiting) {
      heading.dataset.title = heading.textContent;
      heading.textContent = message;
    } else if (heading.dataset.title) heading.textContent = heading.dataset.title;
  }
  if (waiting) release();
}
function unavailable(message) {
  active = false;
  clearTimeout(timer);
  clearTimeout(progressTimer);
  closeSheet();
  reconnecting(false);
  main.hidden = true;
  main.innerHTML = '';
  player = state = tv = {};
  pairAddress = '';
  displayedTV = undefined;
  serviceReady = false;
  volumeTarget = '';
  titleKey = undefined;
  query = '';
  results = [];
  $('#reconnect').hidden = false;
  $('#reconnect span').textContent = message;
}
async function post(payload) {
  const response = await fetch('/cb1/remote/api', {
    method:'POST', credentials:'omit', cache:'no-store',
    headers:{'Content-Type':'application/json'},
    body:JSON.stringify(payload), signal:AbortSignal.timeout(6000)
  });
  if ([401,403,404].includes(response.status)) {
    unavailable(response.status === 404
      ? t('Enable CB1 Studio & Remote in Kodi Settings.', 'Activez CB1 Studio & Remote dans les paramètres de Kodi.')
      : t('Connect to Kodi’s local network.', 'Connectez-vous au réseau local de Kodi.'));
    throw Error('unavailable');
  }
  const data = await response.json();
  if (!response.ok || !data.ok) throw Error(data.reason || 'disconnected');
  return data;
}
// Rendering uses the signed-in Studio session only on its own endpoint.
async function studioAudio(payload) {
  const response = await fetch('/cb1/api', {
    method:'POST', credentials:'same-origin', cache:'no-store',
    headers:{'Content-Type':'application/json',Authorization:''},
    body:JSON.stringify(payload), signal:AbortSignal.timeout(6000)
  });
  if ([401,403].includes(response.status)) throw Error('login-required');
  const data = await response.json();
  if (!response.ok || !data.ok) throw Error(data.reason || 'disconnected');
  return data;
}
// Kodi accepts one GUI request at a time, including the periodic player read.
let ownerTail = Promise.resolve();
function api(op, args = {}) {
  if (op === 'playback') nextFullState = 0;
  const request = {version:1,op,...args};
  if (op === 'remoteService') return post(request);
  const next = ownerTail.then(() => {
    if (op === 'remoteState' && document.hidden) return;
    if (!active || (main.inert && op !== 'remoteState')) throw Error('disconnected');
    if (op === 'omniStatus' || op === 'omniSet') return studioAudio(request);
    return post(request);
  });
  ownerTail = next.catch(() => {});
  return next;
}
const service = (command, args) => api('remoteService',{command,...args});
const native = (action, value) => api('remoteAction',{serial:player.serial,action,value});
const playback = (action, value) => api('playback',{serial:player.serial,action,value});

const labels = {
  back:t('Back','Retour'), home:t('Home','Accueil'), tracks:t('Tracks','Pistes'),
  pad:t('Remote control','Télécommande'), keyboard:t('Keyboard','Clavier'),
  library:t('Kodi library','Bibliothèque Kodi'), chapters:t('Chapters','Chapitres'),
  settings:t('Settings','Réglages'), tv:t('LG TV','TV LG'), fine:t('Fine adjustments','Réglages fins'),
  spaces:'CB1 Remote', audio:'Audio', subs:t('Subtitles','Sous-titres'), info:'Player Info',
  render:t('Rendering','Rendu'), movieAudio:t('Rendering for this movie','Rendu pour ce film'),
  quick:'Quick Switch', analyzer:t('Signal Analyzer','Analyseur de signal'), omniphony:'Omniphony', close:t('Close','Fermer')
};
const hasRenderer = () => state.omniphony && !!player.audio?.length;
const tools = () => `<div class="tools">${button('info','infoTV',labels.info)}${
  button('quick','quick',labels.quick)}${button('analyzer','analyzer',labels.analyzer)}${button('omniphony','omniphony',labels.omniphony)}</div>`;
const wheel = () => `<div class="wheel" role="group" aria-label="Kodi">
  ${['up','right','down','left'].map((key,i) => button(key,key,t(
    ['Up','Right','Down','Left'][i],['Haut','Droite','Bas','Gauche'][i]))).join('')}
  ${button('ok','','OK')}</div>`;
const transport = () => `<div class="transport">
  ${button('minus10','back10','−10 s')}${button('stop','stop',t('Stop','Arrêter'))}
  ${button('toggle','pause','Pause')}${button('plus10','fwd10','+10 s')}</div>`;
const navigation = (context = true) => button('back','back',labels.back,true)+
  button('home','home',labels.home,true)+(context ? button('context','more',t('Menu','Menu'),true) : '');
const volumeBar = () => `<div class="volume">
  ${button('mute','volume',t('Mute','Couper le son'))}
  ${button('downVol','less','−')}<input type="range" min="0" max="100" aria-label="Volume">
  ${button('upVol','add','+')}<output></output>
  ${button('speaker','','Kodi')}</div>`;
const libraryKey = () => button('library','library',t('Library','Bibliothèque'),true);
function render() {
  main.innerHTML = `<header>
    <button class="brand" data-do="spaces"><span>CB1</span> Remote ${icon('chev')}</button>
    ${button('keyboard','kbd',labels.keyboard)}${button('settings','settings',labels.settings)}
    ${button('power','power',labels.tv,false,'hidden')}</header>
    <article class="${player.playing ? 'movie' : 'idle'}">
    ${player.playing ? `<div class="art"><div>${icon('film')}</div></div>
      <div class="title"><h1></h1>${tools()}</div>
      <div class="timeline"><div class="line"><input type="range" min="0" step="1" aria-label="${t('Seek','Position')}"><div></div></div>
      <div class="times"><time></time><div>${button('previous','prev',t('Previous chapter','Chapitre précédent'))}
        ${button('chapters','','1')}${button('next','next',t('Next chapter','Chapitre suivant'))}</div><time></time></div></div>
      ${transport()}` : `<div class="idle-title"><h1>${t('Kodi home','Accueil Kodi')}</h1><p>${t('Nothing playing','Aucune lecture')}</p></div>${wheel()}`}
    </article>
    ${volumeBar()}
    <nav>${libraryKey()}${player.playing ? button('pad','remote',labels.pad,true)+
      button('tracks','dialogue',labels.tracks,true) : navigation(false)}
    ${button('tv','screen',labels.tv,true,'hidden')}</nav>`;
  if (player.playing) {
    $('.title h1').textContent = player.title || 'Kodi';
    const marks = $('.line div');
    for (const chapter of player.chapters || []) {
      if (!player.duration || chapter.time <= 0 || chapter.time >= player.duration) continue;
      const mark = document.createElement('i');
      mark.style.left = (chapter.time/player.duration*100)+'%';
      marks.append(mark);
    }
  }
  main.hidden = false;
}
// Only estimate the on-screen clock between Kodi samples. Commands still use the player serial.
function position() {
  if (!player.playing || player.paused || !player.duration) return player.time;
  return Math.min(player.duration, player.time + (performance.now()-sampledAt)/1000);
}
const chapterIndex = (time = position()) => (player.chapters || []).findLastIndex(c => c.time <= time+.05);
function fill(el) {
  el.style.setProperty('--level', ((+el.value-el.min)/(el.max-el.min)*100)+'%');
}
function source() {
  if (paired() && (state.passthrough || volumeTarget !== 'kodi')) return 'tv';
  return 'kodi';
}
function updateVolume() {
  const lg = source() === 'tv', data = lg ? tv : state;
  const blocked = lg ? !tv.online || !Number.isFinite(tv.volume) : state.passthrough;
  each('.volume', bar => {
    const range = bar.querySelector('input'), target = bar.querySelector('[data-do=speaker]');
    if (range.dataset.busy) return;
    if (blocked) {
      target.textContent = lg ? t('LG TV unavailable','TV LG indisponible') : 'Passthrough';
    } else {
      target.textContent = lg ? labels.tv : 'Kodi';
      range.value = Math.round(data.volume);
      fill(range);
      bar.querySelector('output').textContent = range.value;
    }
    target.disabled = !paired() || state.passthrough;
    target.hidden = !paired() && !blocked;
    bar.classList.toggle('blocked',!!blocked);
    for (const item of bar.querySelectorAll('button:not([data-do=speaker]),input')) item.disabled = !!blocked;
    const mute = bar.querySelector('[data-do=mute]');
    mute.disabled ||= typeof data.muted !== 'boolean';
    const key = data.muted || blocked ? 'mute' : 'volume';
    if (mute.firstElementChild.dataset.icon !== key) mute.innerHTML = icon(key);
    mute.setAttribute('aria-pressed',!!data.muted);
  });
}
function refresh() {
  each('main [data-do=tv],main [data-do=power]', b => b.hidden = !paired());
  const power = $('main [data-do=power]');
  if (!power) return;
  power.setAttribute('aria-pressed',!!tv.online);
  power.disabled = busyTV;
  updateVolume();
  refreshProgress();
  if (!player.playing) return;
  each('[data-do=toggle]', b => {
    b.disabled = !player.canPause;
    const label = player.paused ? t('Play','Lecture') : 'Pause';
    if (b.title !== label) {
      b.title = label;
      b.setAttribute('aria-label',label);
      b.innerHTML = icon(player.paused ? 'play' : 'pause');
    }
  });
  each('[data-do=minus10],[data-do=plus10]', b => b.disabled = !player.canSeek);
  each('.tools [data-do=analyzer]', b => {b.disabled=state.analyzer===false;});
  each('.tools [data-do=omniphony]', b => {b.hidden=!state.omniphony;});
  each('.tools button', b => b.setAttribute('aria-pressed',state.overlay === b.dataset.do || (state.overlay === 'compact' && b.dataset.do === 'analyzer')));
}
function refreshProgress() {
  clearTimeout(progressTimer);
  if (!player.playing || !active || document.hidden || main.inert) return;
  const time = position();
  const seek = $('.timeline input');
  if (!seek.dataset.busy) {
    seek.disabled = !player.canSeek || !player.duration;
    seek.max = Math.ceil(player.duration);
    seek.value = time;
    fill(seek);
    $('.times time').textContent = fmt(time).padStart(8,'00:');
  }
  $('.times time:last-child').textContent = '−'+fmt(player.duration-time).padStart(8,'00:');
  const i = chapterIndex(time);
  $('.times div').hidden = !player.chapters?.length || !player.canSeek;
  const jump = $('[data-do=chapters]');
  jump.textContent = t('Chapter ','Chap. ')+ Math.max(i+1,1)+' / '+(player.chapters?.length||0);
  jump.setAttribute('aria-label',jump.textContent);
  jump.title = player.chapters?.[i]?.name || jump.textContent;
  $('[data-do=previous]').disabled = i <= 0;
  $('[data-do=next]').disabled = i >= (player.chapters?.length || 0)-1;
  if (!player.paused && time < player.duration)
    progressTimer = setTimeout(refreshProgress,1000);
}

let searchTimer, searchId = 0, kind = 'movie', results = [], query = '';
function closeSheet() {
  trail = [];
  shelf.length = 0;
  selected = null;
  recent = [];
  query = '';
  screen = '';
  searchId++;
  clearTimeout(searchTimer);
  if (sheet.open) sheet.close();
  body.replaceChildren();
}
function goBack() {
  if (shelf.length) return previousShelf();
  if (trail.length) openSheet(trail.pop(), false);
  else closeSheet();
}
function openSheet(name, push = true) {
  if (push && screen && screen !== name) trail.push(screen);
  screen = name;
  sheet.className = name;
  $('dialog header').innerHTML = (trail.length ? button('return','left',labels.back) : '')+
    '<h2 id="heading">'+labels[name]+'</h2>'+button('close','close',labels.close);
  showBody();
  if (!sheet.open) sheet.showModal();
  if (name === 'keyboard' && state.keyboard) $('#sendText').focus();
  if (name === 'keyboard' || name === 'tracks') schedule(0);
  if (name === 'settings' && $('#devices')) discoverTVs();
}
let trackTab = 'audio';
function tracks() {
  const keys = ['audio','subs'];
  if (hasRenderer()) keys.push('render');
  else if (trackTab === 'render') trackTab = player.audio.length ? 'audio' : 'subs';
  const tabs = keys.map(key => button('tracksTab-'+key,'',labels[key],false,
    'aria-pressed="'+(trackTab === key)+'"')).join('');
  return '<div class="segments">'+tabs+'</div>'+keys.map(key => {
    const hidden = key === trackTab ? '' : 'hidden';
    if (key === 'render') return `<div data-track="render" ${hidden}>…</div>`;
    const audio = key === 'audio', items = audio ? player.audio : player.subtitles;
    return `<div data-track="${key}" ${hidden}>${
      audio ? (hasRenderer() ? button('movieAudio','adjust',labels.movieAudio,true) : '') : row('subOff',t('Off','Désactivés'))}
      ${items.map(item => row(key+'-'+item.index,item.name,[item.language,item.codec,
        item.channels && item.channels+' ch',item.forced && t('Forced','Forcés'),item.sdh && 'SDH'].filter(Boolean).join(' · '))).join('')}
      ${items.length ? `<div class="row">${t('Delay','Décalage')}${button(key+'Earlier','less','−')}
        <output data-delay="${key}"></output>${button(key+'Later','add','+')}</div>
        ${button(key+'Reset','',t('Reset delay','Réinitialiser le décalage'))}` : ''}</div>`;
  }).join('');
}
function syncTracks() {
  const audio = 'audio-'+player.currentAudio;
  const subs = player.subtitleEnabled && player.currentSubtitle >= 0 ? 'subs-'+player.currentSubtitle : 'subOff';
  each('.tracks button.row', button => {
    const selected = button.dataset.do === audio || button.dataset.do === subs;
    if (button.getAttribute('aria-pressed') === String(selected)) return;
    button.setAttribute('aria-pressed',selected);
    button.querySelector('path').setAttribute('d',paths[selected ? 'tick' : 'right']);
  });
  each('.tracks output[data-delay]', output => {
    const delay = output.dataset.delay === 'audio' ? player.audioDelay : player.subtitleDelay;
    const text = Math.round(delay*1000)+' ms';
    if (output.textContent !== text) output.textContent = text;
  });
}
const renderers = ['Kodi',t('Omniphony · Speakers','Omniphony · Enceintes'),t('Omniphony · Headphones','Omniphony · Casque')];
function rendererControls(info) {
  const {active,requested,busy,switchable,output} = info;
  const waiting = t('Waiting for audio','En attente du signal audio');
  if (info.serial !== player.serial || !info.input) return '<p>'+waiting+'</p>';
  const locked = busy || !switchable;
  const formats = [active === 0 && state.passthrough ? 'Passthrough' : 'PCM / Passthrough',
    ({6:'PCM 5.1',8:'PCM 7.1'})[info.roomChannels] || 'PCM', 'PCM 2.0'];
  const choices = [0,2,1].map(mode => `<button data-do="renderer-${mode}" aria-pressed="${active === mode}"
    ${locked ? 'disabled' : ''}><span>${renderers[mode]}</span><small>${
      safe(mode === active && output && !state.passthrough ? output : formats[mode])}</small></button>`).join('');
  const note = busy ? waiting : info.reason ? t('Omniphony unavailable · Kodi is handling audio','Omniphony indisponible · Kodi assure le rendu audio') :
    !switchable ? t('This playback cannot switch audio renderer.','Impossible de changer le rendu audio pendant cette lecture.') : '';
  const row = (label,value) => `<div class="render-line"><span>${label}</span><b>${safe(value)}</b></div>`;
  const correction = active === 1 ? row(t('Room correction','Correction de pièce'),
    info.room ? t('Active','Active') : t('Inactive','Inactive')) : '';
  const actions = active === info.default || busy || active !== requested ?
    row(t('Default choice','Choix par défaut'),renderers[info.default]) :
    button('renderer-save','save',t('Use as default','Utiliser par défaut'),true)+
    (switchable ? button('renderer-reset','',t('Return to ','Revenir à ')+renderers[info.default]) : '');
  const device = active === 1 && info.roomDevice;
  const signal = [device,active === 0 && state.passthrough && 'Passthrough',output].filter(Boolean).join(' · ');
  return row(t('Only for this movie','Ce film uniquement'),info.input)+choices+
    (note ? '<p role="status">'+note+'</p>' : '')+correction+
    row(t('Output','Sortie'),signal || '—')+'<div class="render-actions">'+actions+'</div>';
}

async function syncRenderer(action) {
  const panel = $('[data-track=render]');
  if (!panel || panel.hidden || panel.inert || document.hidden) return;
  if (!action && panel.denied) return;
  const write = action && action !== 'retry';
  if (!write && panel.reading) return;
  let args;
  if (write) {
    const info = panel.info;
    if (!info || info.serial !== player.serial) return;
    args = action === 'save' ? {scope:'default',expected:info.default,mode:info.active} :
      {scope:'movie',serial:info.serial,mode:action === 'reset' ? info.default : +action};
    panel.inert = true;
  } else panel.reading = true;
  try {
    const info = await api(write ? 'omniSet' : 'omniStatus',args);
    if (!panel.isConnected || panel.hidden || (!write && panel.inert)) return;
    panel.info = info;
    panel.denied = false;
    const html = rendererControls(info);
    if (html !== panel.markup) {
      panel.innerHTML = html;
      panel.markup = html;
    }
  } catch (error) {
    if (!panel.isConnected || panel.hidden || (!write && panel.inert)) return;
    panel.info = panel.markup = null;
    panel.denied = error.message === 'login-required';
    panel.innerHTML = (panel.denied ?
      `<a href="/cb1/">${t('Sign in to CB1 Studio','Se connecter à CB1 Studio')}${icon('right')}</a>` :
      '<p>'+t('Audio rendering unavailable','Rendu audio indisponible')+'</p>')+
      button('renderer-retry','refresh',t('Refresh','Actualiser'),true);
    if (write && !panel.denied) report(error);
  } finally {
    if (write) {
      panel.inert = false;
      schedule(120);
    } else panel.reading = false;
  }
}
function libraryCover(src) {
  const valid = typeof src === 'string' && /^data:image\/jpeg;base64,[a-zA-Z0-9+/]+=*$/.test(src);
  return '<span class="library-cover" aria-hidden="true">'+
    (valid ? '<img alt="" decoding="async" src="'+src+'">' : icon('film'))+'</span>';
}
function row(action, title, detail = '', selected = false, cover = '') {
  return `<button class="row" data-do="${action}">${cover}<span>${safe(title)}
    ${detail ? '<small>'+safe(detail)+'</small>' : ''}</span>${icon(selected ? 'tick' : 'right')}</button>`;
}
function showBody() {
  switch (screen) {
    case 'spaces':
      body.innerHTML = `<button class="row" data-do="close">${icon('remote')}CB1 Remote</button>
        <a class="row" href="/cb1/">${icon('adjust')}CB1 Studio ${icon('right')}</a>`;
      break;
    case 'keyboard':
      body.innerHTML = `<form id="typing"><label for="sendText">${t('Type in Kodi','Saisie sur Kodi')}</label><input maxlength="256" type="text" id="sendText" required
        autocomplete="off" placeholder="${t('Type in Kodi','Écrire dans Kodi')}">
        <button class="primary">${t('Send to Kodi','Envoyer à Kodi')}</button></form>
        <p id="keyboardNote">${errors['keyboard-unavailable']}</p>`;
      break;
    case 'pad':
      body.innerHTML = tools()+wheel()+'<div class="nav-tools">'+libraryKey()+navigation()+'</div>'+transport()+volumeBar();
      break;
    case 'chapters':
      body.innerHTML = player.chapters.map((c,i) => row('ch-'+i,
        c.name || t('Chapter ','Chapitre ')+(i+1), fmt(c.time), i === chapterIndex())).join('');
      break;
    case 'library':
      body.innerHTML = `<label class="search">${icon('search')}<input id="query" type="search" maxlength="120"
        value="${safe(query)}" aria-label="${t('Search your library','Rechercher dans la bibliothèque')}"
        placeholder="${t('Search','Rechercher')}"></label>
        <div id="recent"></div>
        <div class="segments">${button('movie','',t('Movies','Films'))}
          ${button('tvshow','',t('TV shows','Séries'))}
          ${button('episode','',t('Episodes','Épisodes'))}</div><div id="results"></div>`;
      search();
      loadRecent($('#recent'));
      break;
    case 'tracks': body.innerHTML = tracks(); syncTracks(); break;
    case 'settings': body.innerHTML = settings(); break;
    case 'tv': case 'fine': body.innerHTML = picture(screen === 'fine'); break;
  }
  body.scrollTop = 0;
  each('dialog input[type=range]',fill);
  refresh();
  enableKeyboard();
}
function enableKeyboard() {
  if (screen !== 'keyboard') return;
  $('#keyboardNote').hidden = state.keyboard;
  $('#typing button').disabled = !state.keyboard;
}
function rerender() {
  if (!screen) return;
  const scroll = body.scrollTop;
  showBody();
  body.scrollTop = scroll;
}
const shelf = [];
let recent = [], selected;
function progress(item) {
  if (!item.resume || !(item.duration > item.resume)) return '';
  return '<progress value="'+Number(item.resume)+'" max="'+Number(item.duration)+'"></progress>';
}
function episodeNo(item) {
  return item.kind === 'episode' ? 'S'+item.season+' · E'+item.episode : '';
}
function detail(item) {
  if (item.kind === 'season' || item.kind === 'tvshow')
    return [item.year, item.episode && item.episode+(item.episode === 1 ? ' episode' : ' episodes')].filter(Boolean).join(' · ');
  return [episodeNo(item) && item.show,episodeNo(item),item.year,item.duration && fmt(item.duration),
    item.resume && t('Resume at ','Reprendre à ')+fmt(item.resume)].filter(Boolean).join(' · ');
}
async function loadRecent(target) {
  try {
    const data = await service('library',{kind:'continue'});
    if (!target.isConnected || !data.items.length) return;
    recent = data.items;
    target.innerHTML = '<h3>'+t('Continue watching','Reprendre la lecture')+'</h3><div class="recent-strip">'+
      recent.map((item,i) => '<button data-do="recent-'+i+'">'+libraryCover(item.cover)+
        '<span><strong>'+safe(item.show || item.title)+'</strong><small>'+
        safe([episodeNo(item),fmt(item.resume)].filter(Boolean).join(' · '))+'</small>'+
        progress(item)+'</span></button>').join('')+'</div>';
  } catch {
    // Browsing is still available when Kodi has no playback history.
  }
}
function search(delay = 0) {
  const id = ++searchId;
  clearTimeout(searchTimer);
  each('.segments button', b => b.setAttribute('aria-pressed', b.dataset.do === kind));
  results = [];
  $('#recent').hidden = !!query.trim();
  body.scrollTop = 0;
  $('#results').textContent = '…';
  searchTimer = setTimeout(() => loadItems(id),delay);
}
async function loadItems(id) {
  const target = $('#results');
  if (screen !== 'library' || searchId !== id || !target) return;
  const start = results.length;
  const parent = shelf.at(-1)?.item;
  const filter = !parent ? {kind,query:query.trim()} : parent.kind === 'tvshow'
    ? {kind:'season',showId:parent.item}
    : {kind:'episode',showId:parent.showId,season:parent.season};
  try {
    const data = await service('library',{...filter,start});
    if (screen !== 'library' || searchId !== id || !target.isConnected) return;
    if (!start) target.replaceChildren();
    target.querySelector('[data-do=more]')?.remove();
    const entries = data.items.map((item,i) => {
      const title = item.kind === 'season' ? seasonName(item) : item.title;
      return row('item-'+(i+start),title,detail(item),item.watched,libraryCover(item.cover || parent?.cover));
    });
    results.push(...data.items);
    if (!results.length) target.textContent = t('No results','Aucun résultat');
    if (data.items.length && data.total > results.length) entries.push(button('more','',t('More','Suite')));
    target.insertAdjacentHTML('beforeend',entries.join(''));
  } catch (error) {
    if (id !== searchId || !target.isConnected) return;
    const message = errors[error.message] || t('Library unavailable','Bibliothèque indisponible');
    if (start) notify(message);
    else {
      target.textContent = message;
      target.insertAdjacentHTML('beforeend',button('more','',t('Retry','Réessayer')));
    }
  }
}
function seasonName(item) {
  return item.title || (item.season === 0 ? t('Specials','Hors-série') : t('Season ','Saison ')+item.season);
}
function previousShelf() {
  const previous = shelf.pop();
  searchId++;
  selected = null;
  screen = 'library';
  results = previous.results;
  $('dialog header').replaceChildren(...previous.header);
  body.replaceChildren(...previous.nodes);
  body.scrollTop = previous.scroll;
  previous.focus?.focus({preventScroll:true});
  if (!results.length && $('#results')?.textContent === '…') loadItems(searchId);
  if ($('#recent') && !recent.length) loadRecent($('#recent'));
}
async function selectItem(item) {
  if (!item || screen !== 'library') return;
  const header = $('dialog header'), id = ++searchId;
  clearTimeout(searchTimer);
  shelf.push({item,results,scroll:body.scrollTop,focus:document.activeElement,
    header:[...header.childNodes],nodes:[...body.childNodes]});
  results = [];
  selected = item;
  const series = item.kind === 'tvshow', season = item.kind === 'season';
  const playable = !series && !season;
  screen = playable ? 'item' : 'library';
  const title = season ? seasonName(item) : item.title;
  header.innerHTML = button('return','left',labels.back)+'<h2 id="heading">'+
    safe((episodeNo(item) || season) ? item.show : series ? t('TV shows','Séries') : t('Movie','Film'))+
    '</h2>'+button('close','close',labels.close);
  const art = item.cover || shelf.at(-2)?.item.cover;
  body.innerHTML = '<div class="feature">'+libraryCover(art)+'<div><h2>'+safe(title)+'</h2>'+
    '<small>'+safe(detail({...item,show:'',resume:0}))+'</small><small class="genres"></small>'+
    progress(item)+'</div></div><p class="synopsis"></p>'+
    (playable ? (player.playing ? '<small>'+t('Replaces ','Remplace ')+safe(player.title)+'</small>' : '')+
      '<div class="play-choices">'+
      (item.resume ? button('resume','play',t('Resume at ','Reprendre à ')+fmt(item.resume),true) : '')+
      button('open',item.resume ? 'refresh' : 'play',item.resume ? t('Start over','Depuis le début') : t('Play','Lire'),true)+'</div>'
      : '<h3>'+(series ? t('Seasons','Saisons') : t('Episodes','Épisodes'))+'</h3><div id="results">…</div>');
  body.scrollTop = 0;
  if (!playable) loadItems(id);
  if (season) return;
  const genres = $('.genres'), synopsis = $('.synopsis'), poster = $('.feature .library-cover');
  try {
    const data = await service('library',{kind:item.kind,item:item.item});
    genres.textContent = [data.genre, data.rating > 0 && '★ '+Number(data.rating).toFixed(1)].filter(Boolean).join(' · ');
    if (data.cover) poster.outerHTML = libraryCover(data.cover);
    const plot = data.plot || '';
    if (plot.length > 260) {
      const first = plot.slice(0,240).replace(/\s+\S*$/, '');
      synopsis.innerHTML = safe(first)+'… <button type="button">More</button>';
      synopsis.querySelector('button').onclick = () => { synopsis.textContent = plot; };
    } else synopsis.textContent = plot;
  } catch (error) {
    if (id === searchId) notify(errors[error.message] || t('Details unavailable','Détails indisponibles'));
  }
}
const option = (v, label, active) => `<option value="${safe(v)}"${active ? ' selected' : ''}>${safe(label)}</option>`;
const toggle = (name, label) => `<label class="row">${label}<input type="checkbox" data-config="${name}"
    role="switch" ${tv[name] ? 'checked' : ''}></label>`;
async function discoverTVs() {
  const devices = $('#devices');
  const scan = $('[data-do=discover]');
  if (!devices || scan.disabled) return;
  scan.disabled = true;
  devices.textContent = t('Searching the local network…','Recherche sur le réseau local…');
  try {
    const {devices: addresses} = await service('discover');
    if (!devices.isConnected) return;
    devices.innerHTML = addresses.map(ip => row('pair-'+ip, 'LG webOS', ip)).join('') ||
      t('No TV found. Check that it’s on and connected to the same network.',
        'Aucune TV trouvée. Vérifiez qu’elle est allumée et sur le même réseau.');
  } catch {
    devices.textContent = t('Search unavailable. Enter the TV’s IP address.',
      'Recherche indisponible. Saisissez l’adresse IP de la TV.');
  } finally {
    scan.disabled = false;
  }
}
async function pairTV(address) {
  if (busyTV) return;
  const field = $('#address');
  field.value = address;
  const octets = address.split('.');
  const valid = octets.length === 4 && octets.every(n => /^(0|[1-9][0-9]{0,2})$/.test(n) && +n <= 255);
  const local = octets[0] === '10' || (octets[0] === '192' && octets[1] === '168') ||
    (octets[0] === '172' && +octets[1] >= 16 && +octets[1] <= 31);
  field.setCustomValidity(valid && local ? '' :
    t('Enter the TV’s local IPv4 address.','Saisissez l’adresse IPv4 locale de la TV.'));
  if (!field.reportValidity()) return;
  pairAddress = address;
  field.disabled = true;
  $('#pair button').disabled = true;
  return changeTV('pair', {value:address});
}
function settings() {
  let html = serviceReady ? toggle('enabled',t('Control an LG TV','Contrôler une TV LG')) :
    row('checkService',t('Reconnect','Reconnecter'),errors['service-unavailable']);
  if (tv.enabled) {
    if (tv.pending) {
      html += '<h3>'+safe(['LG webOS',pairAddress || tv.address].filter(Boolean).join(' · '))+'</h3>'+
        '<p>'+t('Accept the request on the TV.','Acceptez la demande sur la TV.')+'</p>'+
        row('cancelPair',t('Cancel','Annuler'));
    } else if (!paired() || tv.revoked) {
      html += `<div class="lg-search"><h3>LG webOS</h3>
        <button type="button" data-do="discover">${icon('refresh')}${t('Search','Rechercher')}</button></div>
        <div id="devices" role="status"></div>
        <label for="address">${t('TV IP address','Adresse IP de la TV')}</label>
        <form id="pair"><input id="address" placeholder="192.168.1.20" required
          autocomplete="off" inputmode="decimal" value="${safe(pairAddress || tv.address)}">
          <button class="primary">${t('Pair','Associer')}</button></form>`;
    } else {
      const ports = tv.inputs?.length ? tv.inputs : ['HDMI_1','HDMI_2','HDMI_3','HDMI_4'];
      html += row('tv',tv.model || labels.tv,tv.address)+'<h3>HDMI · '+t('Power sync over IP','Synchronisation par IP')+'</h3>'+
        `<label class="row">${t('Kodi HDMI port','Prise HDMI de Kodi')}<select data-config="port">${
          [...new Set([...ports,tv.port])].map(p => option(p,p.replace('_',' '),p === tv.port)).join('')}</select></label>
          <label class="row">${t('TV MAC address','Adresse MAC TV')}<input data-config="mac" maxlength="17"
            type="text" placeholder="AA:BB:CC:DD:EE:FF" value="${safe(tv.mac)}"></label>
          <p>${t('Wake requires Wake on LAN and the TV MAC address.','Le réveil nécessite Wake on LAN et l’adresse MAC de la TV.')}</p>`+
        toggle('wake',t('Turn on with Kodi','Allumer au démarrage de Kodi'))+
        toggle('source',t('Switch to Kodi on wake','Basculer sur Kodi au réveil'))+
        toggle('sleep',t('Turn off with Kodi on its HDMI port','Éteindre avec Kodi si son entrée est active'))+
        toggle('shortcut',t('Win + H · Wake TV and show Kodi','Win + H · Réveiller la TV et passer sur Kodi'));
    }
    if (paired()) html += row('forget',t('Forget this TV','Oublier la TV'));
  }
  return html;
}
const controls = {
  backlight:t('OLED pixel brightness','Luminosité des pixels OLED'), contrast:t('Contrast','Contraste'),
  brightness:t('Black level','Niveau de noir'), color:t('Colour depth','Profondeur de couleur'),
  tint:t('Tint','Teinte'), sharpness:t('Sharpness','Netteté'), pictureMode:t('Picture mode','Mode image'),
  truMotionJudder:'TruMotion · De-Judder',truMotionBlur:'TruMotion · De-Blur',
  colorTemperature:t('Colour temperature','Température de couleur'),colorGamut:'Gamut',
  peakBrightness:t('Peak brightness','Pic de luminosité'),dynamicToneMapping:'Dynamic Tone Mapping',
  realCinema:'Real Cinema',noiseReduction:t('Noise reduction','Réduction du bruit'),truMotionMode:'TruMotion'
};
const pictureLabels = {
  dolbyHdrCinema:t('Dolby Vision Cinema','Dolby Vision Cinéma'),
  dolbyHdrCinemaBright:t('Dolby Vision Cinema Home','Dolby Vision Accueil cinéma'),
  dolbyHdrStandard:'Dolby Vision Standard',
  on:t('On','Activé'),off:t('Off','Désactivé'),auto:'Auto',
  high:t('High','Élevé'),medium:t('Medium','Moyen'),low:t('Low','Faible'),
  wide:t('Wide','Étendu'),native:t('Native','Natif')
};
// Bind edits to the mode and value shown when the panel opened.
let displayedTV;
function picture(fine) {
  displayedTV = tv;
  if (!paired()) return row('settings',labels.settings);
  let html = '<p>'+safe(tv.model || labels.tv)+' · '+safe(tv.input?.replace('_',' ') ||
    (tv.online ? tv.mode || t('Connected','Connectée') : t('Offline','Hors ligne')))+'</p>';
  html += row('input',t('Switch TV to Kodi','Passer la TV sur Kodi'),tv.port.replace('_',' '));
  if (tv.online) {
    const keys = Object.keys(controls).filter(k => tv.picture[k]);
    const quick = ['pictureMode','backlight','contrast'];
    if (tv.inputs.length) html += `<label class="row">HDMI<select id="hdmi">${option('', '—', !tv.input)}
      ${tv.inputs.map(p => option(p,p.replace('_',' '),tv.input === p)).join('')}</select></label>`;
    for (const key of (fine ? keys : quick)) {
      const c = tv.picture[key];
      if (!c) continue;
      const field = c.options ? `<select data-control="${key}">${c.options.map(v =>
        option(v,pictureLabels[v] || v.replace(/([a-z])([A-Z])/g,'$1 $2'),v === c.value)).join('')}</select>` :
        `<input type="range" min="${c.min}" max="${c.max}" value="${c.value}" data-control="${key}"><output>${c.value}</output>`;
      html += c.options ? `<label class="row picture">${controls[key]}${field}</label>` :
        `<div class="row picture"><label for="picture-${key}">${controls[key]}</label>${
          button('pictureStep-'+key+'-down','less','− '+controls[key])}${
          field.replace('<input ', '<input id="picture-'+key+'" ')}${
          button('pictureStep-'+key+'-up','add','+ '+controls[key])}</div>`;
    }
    if (!fine && keys.some(k => !quick.includes(k))) html += row('fine',labels.fine);
    if (!keys.length) html += '<p>'+t('Picture controls unavailable in this mode','Réglages d’image indisponibles dans ce mode')+'</p>';
    if (tv.undo) html += row('undo',t('Undo last adjustment','Annuler le dernier réglage'));
  }
  return html + row('status',t('Refresh','Actualiser'));
}

let busyTV = false, configRevision = 0;
async function syncTV() {
  if (!active || document.hidden || refreshingTV || busyTV) return;
  const revision = configRevision, pending = tv.pending, online = tv.online;
  const wasReady = serviceReady, wasRevoked = tv.revoked, wasPaired = paired();
  refreshingTV = true;
  try {
    let data = await service(paired() || pending ? 'status' : 'config');
    if (!active || document.hidden || revision !== configRevision) return;
    serviceReady = true;
    if (data.enabled && data.paired && !data.pending && (!paired() || pending)) {
      tv = data;
      data = await service('status');
      if (!active || document.hidden || revision !== configRevision) return;
    }
    tv = data;
    if (tv.pending) nextTV = Date.now()+900;
    else if (paired()) nextTV = Date.now()+5000;
  } catch (error) {
    if (revision !== configRevision) return;
    tv.online = false;
    if (!wasReady && screen === 'settings') report(error);
    if (pending) {
      tv.pending = false;
      report(error);
    }
  } finally {
    refreshingTV = false;
  }
  if (!active || revision !== configRevision) return;
  if (paired() && !tv.pending && !tv.revoked) pairAddress = '';
  if (screen === 'settings' && (wasReady !== serviceReady || pending !== tv.pending ||
      wasPaired !== paired() || wasRevoked !== tv.revoked)) {
    rerender();
    if ((!wasReady || wasRevoked !== tv.revoked) && $('#devices')) discoverTVs();
  }
  if (['tv','fine'].includes(screen) && online !== tv.online) rerender();
  refresh();
}
async function changeTV(command, args) {
  if (busyTV) return;
  busyTV = true;
  configRevision++;
  refresh();
  const previous = tv;
  try {
    if (command === 'standby') await native('standby');
    const data = await service(command,args);
    if (!active) return;
    tv = command === 'configure' && data.enabled ? {...previous,...data,online:previous.online} : data;
    serviceReady = true;
    if (command === 'wake' || command === 'input') {
      await native('wake');
      notify(t('Wake requested','Réveil demandé'));
    }
    if (command === 'forget' || !tv.enabled) {
      volumeTarget = '';
      pairAddress = '';
    }
    nextTV = Date.now()+1000;
    if (tv.pending) schedule(1000);
    if (command === 'configure' && data.enabled && data.paired && !previous.enabled) nextTV = 0;
  } catch (error) {
    if (['picture-changed','not-confirmed'].includes(error.message)) {
      tv = await service('status').catch(() => ({...previous,online:false}));
    }
    throw error;
  } finally {
    busyTV = false;
    if (['tv','fine','settings'].includes(screen)) rerender();
    if (command === 'configure' && !previous.enabled && tv.enabled && $('#devices')) discoverTVs();
    refresh();
  }
}
async function volume(name,value,output = source()) {
  if (output !== source()) return;
  if (output === 'tv') return changeTV(name,{value});
  await native(name,value);
  state[name === 'mute' ? 'muted' : 'volume'] = value;
  refresh();
}
async function action(key) {
  if (!active) return;
  const [type,index] = key.split('-');
  if (type === 'return') return goBack();
  if (type === 'close') return closeSheet();
  if (['keyboard','spaces','settings','tv','fine','pad','library','tracks','chapters'].includes(key)) {
    if (key === 'tracks') trackTab = player.audio.length ? 'audio' : 'subs';
    if (key === 'settings' && !serviceReady) await syncTV();
    return openSheet(key);
  }
  if (key === 'checkService') return syncTV();
  if (key === 'discover') return discoverTVs();
  if (type === 'pair') return pairTV(index);
  if (['undo','input','forget','cancelPair','status'].includes(key)) return changeTV(key);
  if (key === 'power') return changeTV(tv.online ? 'standby' : 'wake');
  if (key === 'speaker') {
    volumeTarget = source() === 'tv' ? 'kodi' : 'tv';
    return updateVolume();
  }
  const vol = source() === 'tv' ? tv : state;
  if (key === 'mute') return volume('mute',!vol.muted);
  if (key === 'upVol' || key === 'downVol')
    return volume('volume',Math.max(0,Math.min(100,Math.round(vol.volume)+(key === 'upVol' ? 1 : -1))));
  if (key === 'movieAudio') return action('tracksTab-render');
  if (type === 'tracksTab') {
    trackTab = index;
    each('[data-track]',panel => {
      panel.hidden = panel.dataset.track !== index;
      if (panel.hidden && panel.dataset.track === 'render') {
        panel.info = panel.markup = null;
        panel.denied = false;
        panel.textContent = '…';
      }
    });
    each('.tracks .segments button',b => b.setAttribute('aria-pressed',String(b.dataset.do === key)));
    body.scrollTop = 0;
    if (index === 'render') return syncRenderer();
    return;
  }
  if (type === 'renderer') return syncRenderer(index);
  if (type === 'pictureStep') {
    const input = $(`input[data-control="${index}"]`);
    if (!input || input.disabled) return;
    if (key.endsWith('-up')) input.stepUp(); else input.stepDown();
    input.dispatchEvent(new Event('input',{bubbles:true}));
    input.dispatchEvent(new Event('change',{bubbles:true}));
    return;
  }
  if (['movie','episode','tvshow'].includes(key)) { kind = key; return search(); }
  if (key === 'more') {
    const more = $('[data-do=more]');
    more.disabled = true;
    try { await loadItems(searchId); } finally { more.disabled = false; }
    return;
  }
  if (type === 'item') return selectItem(results[index]);
  if (type === 'recent') return selectItem(recent[index]);
  if (type === 'open' || type === 'resume') {
    const choices = body.querySelectorAll('.play-choices button');
    if (!selected || screen !== 'item' || !choices.length || choices[0].disabled) return;
    choices.forEach(b => b.disabled = true);
    try {
      await service('open',{kind:selected.kind,item:selected.item,resume:type === 'resume'});
      if (choices[0].isConnected) closeSheet();
      openingUntil = performance.now()+5000;
      schedule(120);
    } finally { choices.forEach(b => b.disabled = false); }
  } else if (['previous','next','ch'].includes(type)) {
    const target = type === 'ch' ? +index : chapterIndex()+(type === 'previous' ? -1 : 1);
    if (player.chapters[target]) await native('chapter',player.chapters[target].index);
    if (type === 'ch') closeSheet();
  } else if (key === 'toggle') await playback(player.paused ? 'play' : 'pause');
  else if (key === 'stop') await playback('stop');
  else if (key === 'plus10' || key === 'minus10') await playback('relative',key === 'plus10' ? 10 : -10);
  else if (type === 'audio' || type === 'subs') await playback(type === 'audio' ? 'audio' : 'subtitle',+index);
  else if (key === 'subOff') await playback('subtitleEnabled',false);
  else if (['info','analyzer','omniphony','quick'].includes(key) && state.omniphony) {
    const target = (state.overlay === key || (state.overlay === 'compact' && key === 'analyzer')) ? 'closed' : key;
    await native('overlay',target);
  } else await native(key);
  schedule(120);
}

let repeat, held = false;
function release() { clearTimeout(repeat); }
document.addEventListener('pointerdown', event => {
  release();
  held = false;
  const btn = event.target.closest('.wheel button');
  if (!btn || !event.isPrimary) return;
  btn.setPointerCapture(event.pointerId);
  const step = async () => {
    if (document.hidden || !btn.hasPointerCapture(event.pointerId) || !btn.isConnected) return;
    held = true;
    try {
      await native(btn.dataset.do === 'ok' ? 'context' : btn.dataset.do);
      if (!document.hidden && btn.dataset.do !== 'ok' && btn.hasPointerCapture(event.pointerId)) repeat = setTimeout(step,125);
    } catch (error) { report(error); }
  };
  repeat = setTimeout(step,btn.dataset.do === 'ok' ? 550 : 340);
});
for (const name of ['pointerup','pointercancel','lostpointercapture']) document.addEventListener(name,release);
document.addEventListener('click', event => {
  const b = event.target.closest('[data-do]');
  if (b && !b.disabled && !(held && event.detail && b.closest('.wheel'))) action(b.dataset.do).catch(report);
});
document.addEventListener('input', ({target:el}) => {
  if (el.id === 'address') el.setCustomValidity('');
  if (el.id === 'query') {
    query = el.value;
    return search(250);
  }
  if (el.type !== 'range') return;
  el.dataset.busy = '1';
  fill(el);
  if (el.closest('.timeline')) $('.times time').textContent = fmt(+el.value).padStart(8,'00:');
  else el.parentElement.querySelector('output').textContent = el.value;
  el.dataset.target ||= source();
});
async function change(el) {
  if (el.dataset.config) {
    const value = el.type === 'checkbox' ? el.checked : el.value.trim();
    return changeTV('configure',{name:el.dataset.config,value});
  }
  if (el.id === 'hdmi' && el.value) return changeTV('hdmi',{value:el.value});
  if (el.dataset.control) {
    const name = el.dataset.control, value = el.type === 'range' ? +el.value : el.value;
    return changeTV('picture',{name,value,context:displayedTV.context,expected:displayedTV.picture[name].value});
  }
  if (el.closest('.timeline')) await playback('seek',Math.min(+el.value,player.duration));
  if (el.closest('.volume')) await volume('volume',+el.value,el.dataset.target);
}
document.addEventListener('change', ({target:el}) => {
  change(el).catch(report).finally(() => {
    delete el.dataset.busy;
    delete el.dataset.target;
    schedule(100);
  });
});
sheet.addEventListener('submit', event => {
  event.preventDefault();
  if (event.target.id === 'typing') native('text',$('#sendText').value).then(closeSheet).catch(report);
  if (event.target.id === 'pair') pairTV($('#address').value.trim()).catch(report);
});
sheet.addEventListener('cancel', event => { event.preventDefault(); goBack(); });
sheet.addEventListener('click', event => { if (event.target === sheet) closeSheet(); });
let drag = null;
$('dialog header').addEventListener('pointerdown', event => {
  if (event.target.closest('button')) return;
  event.currentTarget.setPointerCapture(event.pointerId);
  drag = event.clientY;
});
$('dialog header').addEventListener('pointerup', event => {
  if (drag !== null && event.clientY-drag > 52) closeSheet();
  drag = null;
});

let nextFullState = 0;
function schedule(delay) {
  clearTimeout(timer);
  if (!active || document.hidden) return;
  if (updating) queuedDelay = delay;
  else timer = setTimeout(poll,delay);
}
async function poll() {
  if (!active || document.hidden || updating) return;
  updating = true;
  queuedDelay = undefined;
  try {
    const transport = player.playing && (!screen || screen === 'pad') && performance.now()<nextFullState;
    const data = await api('remoteState',transport ? {serial:player.serial,transportOnly:true} : {});
    if (!active || document.hidden || !data) return;
    sampledAt = performance.now();
    if (data.player.transportOnly) {
      if (data.player.serial !== player.serial) { nextFullState = 0; return; }
      data.player = {...player,...data.player};
    } else nextFullState = sampledAt+3000;
    const old = player, hadRenderer = hasRenderer();
    state = data;
    const palette = ['Vert', 'Ink', 'Altair', 'Frost', 'Boreal'][data.palette] || 'Ink';
    if (document.documentElement.dataset.palette !== palette) {
      document.documentElement.dataset.palette = palette;
      $('meta[name="theme-color"]').content =
        getComputedStyle(document.documentElement).getPropertyValue('--bar').trim() || '#14171c';
    }
    player = state.player;
    const key = JSON.stringify([player.playing,player.serial,player.title,player.chapters?.length]);
    if (key !== titleKey) {
      if (['pad','chapters','item'].some(page => screen === page || trail.includes(page)) ||
          (screen === 'tracks' && (!player.playing || player.serial !== old.serial))) closeSheet();
      titleKey = key;
      if (player.playing) openingUntil = 0;
      render();
      if (player.playing) service('poster').then(({poster:src}) => {
        if (titleKey !== key || !active || !src || !/^data:image\/(jpeg|png);base64,/.test(src)) return;
        const image = new Image();
        image.alt = '';
        image.src = src;
        const wash = image.cloneNode();
        wash.className = 'wash';
        $('.art div').replaceChildren(wash, image);
      }).catch(() => {});
    }
    if (screen === 'tracks') {
      // Preserve the pressed button and scroll position across playback updates.
      if (hadRenderer !== hasRenderer() || JSON.stringify(old.audio) !== JSON.stringify(player.audio) ||
          JSON.stringify(old.subtitles) !== JSON.stringify(player.subtitles)) rerender();
      else syncTracks();
      if (trackTab === 'render') syncRenderer();
    }
    if (Date.now() >= nextTV) {
      nextTV = Date.now()+(tv.pending ? 900 : paired() ? 5000 : 30000);
      syncTV();
    }
    reconnecting(false);
    refresh();
    enableKeyboard();
  } catch (error) {
    if (active && !document.hidden && error.message !== 'stale-player') reconnecting(true);
  } finally {
    updating = false;
    const interactive = tv.pending || screen === 'keyboard' || screen === 'tracks' || performance.now()<openingUntil;
    const delay = player.playing ? 320 : 1500;
    schedule(queuedDelay ?? (main.inert ? 3000 : interactive ? 1000 : delay));
  }
}
function start() {
  nextFullState = 0;
  nextTV = 0;
  schedule(0);
}
document.addEventListener('visibilitychange', () => {
  release();
  if (document.hidden) {
    clearTimeout(timer);
    clearTimeout(progressTimer);
  } else start();
});
window.addEventListener('pageshow', event => { if (event.persisted) start(); });
start();
