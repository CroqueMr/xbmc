/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';

// An observer of VideoPlayer. No browser audio stream or secondary media clock.
window.CB1Audio = function mountAudio(root, api, translate, notice, settings) {
  const t=key=>document.documentElement.lang.startsWith('fr-')&&Object.hasOwn(omniFrench,key)?
    omniFrench[key]:translate(key);
  const modes=['Kodi','Omniphony · Speakers','Omniphony · Headphones'];
  const tabs=['Audio rendering','3D scene','Room correction','Diagnostics'];
  const colours=["#69caff","#d4afff","#ffbe71","#69f4bd","#fa908d","#f1d371","#60dfeb","#99a8ff"];
  const find=id=>root.querySelector('#audio-'+id);
  const text=(id,value)=>{const node=find(id);if(node && node.textContent!==String(value))node.textContent=value;};
  const show=(id,on)=>find(id).hidden=!on;
  const esc=s=>String(s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
  const tr=s=>esc(t(s));
  const buttons=(id,names)=>names.map((name,i)=>'<button data-'+id+'="'+i+'">'+tr(name)+'</button>').join('');
  const db=v=>v>0.00001?(20*Math.log10(v)).toFixed(1):'−∞';
  const fill=v=>Math.max(0,Math.min(100,(60+20*Math.log10(Math.max(.001,v)))*100/60));
  const fmt=v=>v>0?Number(v).toLocaleString(document.documentElement.lang):'—';
  let open=false, page=0, epoch=0, timer=0, info=null, frame=null, pending=false, record=[], nextStatus=0;
  let poseKey='',hadPose=false,recenteredUntil=0;
  let yaw=-24, tilt=27, mode=0, energy=false, drag=null, lastKey='';
  let syncLayout, syncOutput;
  const speakerPos = [
    ['L',-1.99,2.95,1.08],['C',0,3.04,.93],['R',1.99,2.95,1.08],['LFE',2.52,2.77,.27],
    ['SL',-2.67,-.62,1.15],['SR',2.67,-.62,1.15],['BL',-1.93,-2.97,1.12],['BR',1.93,-2.97,1.12],
  ];
  const channelNames={FL:'Front left',FR:'Front right',C:'Centre',LFE:'Subwoofer',SL:'Surround left',
     SR:'Surround right',BL:'Rear left',BR:'Rear right'};
  const speakerKey=k=>({FL:'L',FR:'R'})[k]||k;
  const icon = key=>`<svg class="om-icon" aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor"
    stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"><path d="${{
      0:'M6 4l13 8L6 20z',1:'M5 2h14v20H5z M12 6v.1 M16 14a4 4 0 1 1-8 0 4 4 0 0 1 8 0',
      2:'M3 16v-5a9 9 0 1 1 18 0v5M3 13h5v8H5a2 2 0 0 1-2-2z M21 13h-5v8h3a2 2 0 0 0 2-2z',
      cube:'M2 7l10-5 10 5v10l-10 5-10-5z M2 7l10 5 10-5M12 12v10',
      heat:'M12 2C11 9 4 10 4 15a8 7 0 0 0 16 0c0-3-1-5-3-7l-2 3z',
      trail:'M2 14q4-11 9 0t9-8m-3 3 3-3 2 3', reset:'M4 10A8.3 8.3 0 1 1 6 18M4 5v5h5',
      wave:'M2 10v4m5-9v14m5-17v20m5-15v10m5-7v4', source:'M3 4h18v16H3z M6 4v16 M18 4v16 M3 9h3 M3 15h3 M18 9h3 M18 15h3',
      next:'M5 12h14m-6-6 6 6-6 6', ok:'M4 12l5 5L20 6'
    }[key]}"${key===0?' fill="currentColor"':''}/></svg>`;
  const routeButtons=scope=>`<div class="om-seg om-modes" id="audio-${scope}" hidden>${[0,2,1].map(i=>
    `<button data-${scope}="${i}" aria-label="${tr(modes[i])}">${icon(i)}<span>${tr(modes[i])}</span><span class="om-short">${tr(['Kodi','Speakers','Headphones'][i])}</span></button>`).join('')}</div>`;
  function stat(id,label){return '<div><dt>'+tr(label)+'</dt><dd id="audio-'+id+'">—</dd></div>';}
  function build(){
    const facts=(fields)=>fields.map(([id,label])=>stat(id,label)).join('');
    root.innerHTML=`
      <header class="om-title"><h1><svg aria-hidden="true" viewBox="0 0 48 48"><use href="#omni-symbol"/></svg>${tr('Audio : Omniphony')}</h1>
        <button id="audio-save" class="om-main" hidden>${tr('Set as default')}</button>
        <div id="audio-route" hidden></div></header>
      <div class="om-tabs">${tabs.map((name,i)=>`<button data-otab="${i}" aria-label="${tr(name)}"><span>${tr(name)}</span><span class="om-short">${tr(['Rendering','3D scene','Room','Status'][i])}</span></button>`).join('')}</div>
      <section id="audio-render">
        <div class="om-choice om-title">
          <div><h2 id="audio-scope"></h2><small id="audio-why"></small></div>
          ${routeButtons('omovie')}${routeButtons('odefault')}
        </div>
        <div id="audio-kodi" class="om-split" hidden>
          <div><div class="om-title"><h2>${tr('Kodi output')}</h2></div>
            <div id="audio-settings"></div>
            <p class="om-note">${tr('Kodi retains your decoding and passthrough settings.')}</p>
          </div>
          <div><div class="om-title"><h2>${tr('Signal path')}</h2></div><div class="om-flow">
            ${['source','wave',1].map((k,i)=>`<div>${icon(k)}<span><small>${tr(['Source','Audio rendering','Output'][i])}</small><strong id="audio-step${i}">—</strong></span></div>`).join('')}
          </div></div>
        </div>
        <div id="audio-tuning" hidden></div>
        <div id="audio-tracker" hidden><span id="audio-pose" role="status"></span>
          <button class="om-tool" id="audio-recenter">${tr('Recenter')}</button></div>
        <footer class="om-path"><div><small>${tr('Current track')}</small><strong id="audio-source"></strong></div>${icon('next')}
          <div><small>${tr('Current renderer')}</small><strong id="audio-renderer"></strong></div>${icon('next')}
          <div><small>${tr('Actual output')}</small><strong id="audio-device"></strong></div></footer>
      </section>
      <section id="audio-scene">
        <div class="om-left">
          <div class="om-title"><h2>${tr('Active objects')}</h2><small>${tr('Peak')} · dBFS</small></div>
          <div class="om-count"><strong id="audio-count">—</strong> <small id="audio-total"></small></div>
          <div id="audio-objects"></div><small id="audio-rate"></small>
        </div>
        <div class="om-stage">
          <div class="om-title">
            <div class="om-seg">
              <button data-oview="4">${icon('cube')}${tr('Scene')}</button>
              <button data-oview="3">${icon('heat')}${tr('Energy')}</button>
            </div>
            <strong id="audio-live"></strong>
          </div>
          <div class="om-space">
            <canvas id="audio-room" aria-label="${tr('3D scene')}"></canvas>
            <span id="audio-empty"></span>
          </div>
          <div id="audio-keys" class="om-keys"><span>${tr('Speakers')}</span><span>${tr('Objects')}</span><span>${tr('Listener')}</span><small id="audio-layout"></small></div>
          <div class="om-angle om-title">
            <div class="om-seg">${buttons('oview',['Perspective','Top view','Front view'])}</div>

            <button id="audio-reset" aria-label="${tr('Reset view')}" title="${tr('Reset view')}">${icon('reset')}</button>
            ${sceneTools()}
          </div>
        </div>
        <div class="om-right">
          <div class="om-title"><h2>${tr('PCM output')}</h2><small id="audio-format"></small></div>
          <div class="om-master"><div>${tr('Master')}<strong id="audio-peak"></strong></div><div id="audio-master"></div></div>
          <div class="om-title"><b id="audio-channels"></b><small>dBFS</small></div>
          <div id="audio-meters"></div>
          <div class="om-processing"><b>${tr('Processing')}</b>
            <dl>${facts([['fx','Room correction'],['rms','RMS'],['space','Headroom'],['ms','Latency']])}</dl>
          </div>
        </div>
        <footer class="om-path"><strong id="audio-track"></strong><strong id="audio-sink"></strong></footer>
      </section>
      <section id="audio-correction"></section>
      <section id="audio-diag" class="om-split">
        <div><div class="om-title"><h2>${tr('Signal path')}</h2>
          <button id="audio-report" class="om-tool">${tr('Export JSON')}</button></div><dl>
          ${facts([['version','Omniphony'],['wanted','Requested'],['actual','Renderer'],['codec','Input'],['stream','Output'],['sample','Sample rate'],['delay','Latency'],['declared','Declared objects'],['audible','Active objects'],['reason','Status']])}
          </dl></div>
        <div><div class="om-title"><h2>${tr('Overall level')}</h2><small>dBFS · 5 s</small></div>
          <canvas id="audio-history"></canvas><div class="om-keys"><span>RMS</span><span>${tr('Peak')}</span></div>
        </div>
      </section>
      <p id="audio-error" role="status" hidden></p>`;
    syncLayout=setupTuning();
    syncOutput=kodiControls();
    bindRoom();
    window.CB1Correction?.mount(find('correction'),{api,t,notice});
    setPage(page);
  }
  function select(key,n){
    root.querySelectorAll('[data-'+key+']').forEach(b=>b.setAttribute('aria-pressed', Number(b.dataset[key])===n));
  }
  function updateKey(){
    const keys=find('keys');
    keys.classList.toggle('om-energy',energy);
    const names=energy?['Low','Medium','High']:['Speakers','Objects','Listener'];
    names.forEach((name,i)=>{
      const label=t(name);
      if(keys.children[i].textContent!==label)keys.children[i].textContent=label;
    });
    const layout=frame?.active===2?t('Virtual scene'):({6:'5.1',8:'7.1'})[frame?.meters?.length];
    text('layout',energy?t('Relative energy')+' · '+fmt(opts.seconds)+' s':layout||'');
  }
  function selectView(){
    root.querySelectorAll('[data-oview]').forEach(b=>{
      const id=Number(b.dataset.oview);
      b.setAttribute('aria-pressed',id===mode||id===(energy?3:4));
    });
    updateKey();
    find('room').classList.toggle('om-orbit',mode===0);
  }
  const opts={room:true,grid:true,trails:true,labels:false,depth:true,object:true,axis:false,
    style:0,volume:0,seconds:2,blur:true};
  const layers={
    room:['Room outline','M3 5h18v14H3z M7 9h10v6H7z M3 5l4 4m10 0 4-4M3 19l4-4m10 0 4 4'],
    grid:['Grid','M2 14l10-6 10 6-10 6z M7 11l10 6 M7 17l10-6'],
    trails:['Trails','M2 14q4-11 9 0t9-8m-3 3 3-3 2 3'],
    labels:['Labels','M3 3h8l10 10-8 8L3 11z M8 8a1 1 0 1 0-.1.1z'],
    depth:['Height lines','M4 20h16 M7 16V9 M12 16V4 M17 16v-5'],
    object:['Objects','M2 12Q12-3 22 12Q12 27 2 12 M15 12a3 3 0 1 1-6 0 3 3 0 0 1 6 0'],
    axis:['Axes','M12 2v20M2 12h20M20 12a8 8 0 1 0-16 0 8 8 0 1 0 16 0'],
    more:['Scene settings','M3 7h6m4 0h8M3 17h11m4 0h3 M9 5h4v4H9z M14 15h4v4h-4z']
  };
  function sceneTools(){
    const choices=(key,label,values)=>`<label class="om-row">${tr(label)}<select data-view="${key}">
      ${values.map((name,i)=>`<option value="${i}"${opts[key]===i?' selected':''}>${tr(name)}</option>`).join('')}</select></label>`;
    return `<div class="om-layers">
      ${Object.entries(layers).map(([key,[label,path]])=>`<button data-layer="${key}" ${key==='more'?'aria-haspopup="dialog"':'aria-pressed="'+opts[key]+'"'}
        aria-label="${tr(label)}" id="audio-${key==='trails'?'trail':'layer-'+key}"><svg class="om-icon" aria-hidden="true"
        viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round"
        stroke-linejoin="round"><path d="${path}"/></svg></button>`).join('')}
    </div>
    <dialog id="audio-options" class="om-dialog" aria-labelledby="audio-options-heading">
      <h2 id="audio-options-heading">${tr('3D visualisation')}</h2>
      ${choices('style','Objects',['Spheres','Transparent spheres','Diffuse','Circles'])}
      ${choices('volume','Energy',['Floor and volume','Floor map','Volume field'])}
      <label class="om-row">${tr('History')}<input type="range" min="0.4" max="5" step="0.2" value="${opts.seconds}" data-view="seconds"><output>${opts.seconds} s</output></label>
      <label class="om-row">${tr('Diffuse trails')}<input class="switch" type="checkbox" data-view="blur" ${opts.blur?'checked':''}></label>
      <div class="om-tools"><button class="om-link" id="audio-view-defaults">${tr('Restore defaults')}</button>
      <button class="om-main" id="audio-done">${tr('Done')}</button></div>
    </dialog>`;
  }
  function bindRoom(){
    const canvas=find('room');
    const dialog=find('options');
    const updateProgress=()=>dialog.querySelector("input[type=range]").style.setProperty("--pos",((opts.seconds-.4)/4.6*100)+"%");
    updateProgress();
    const configure=()=>{
      dialog.oninput=e=>{
        const el=e.target;
        if(!el.dataset.view)return;
        opts[el.dataset.view]=el.type==='checkbox'?el.checked:Number(el.value);
        updateKey();updateProgress();dialog.querySelector('output').textContent=fmt(opts.seconds)+' s';
        draw();
      };
      find('done').onclick=()=>dialog.close();
      find('view-defaults').onclick=()=>{
        Object.assign(opts,initial);
        for(const el of dialog.querySelectorAll('[data-view]')){
          if(el.type==='checkbox')el.checked=opts[el.dataset.view];
          else el.value=opts[el.dataset.view];
        }
        updateKey();updateProgress();dialog.querySelector('output').textContent=fmt(opts.seconds)+' s';
        for(const btn of root.querySelectorAll('[data-layer][aria-pressed]'))
          btn.setAttribute('aria-pressed',opts[btn.dataset.layer]);
        draw();
      };
    };
    configure();
    canvas.onpointerdown=e=>{
      if(mode||!e.isPrimary||e.button!==0)return;
      drag=[e.clientX,e.clientY,yaw,tilt];canvas.setPointerCapture(e.pointerId);
    };
    canvas.onpointermove=e=>{
      if(!drag||mode||!e.isPrimary)return;
      yaw=drag[2]+(e.clientX-drag[0])*.48;
      tilt=cl(drag[3]-(e.clientY-drag[1])*.45,3,88);draw();
    };
    canvas.onlostpointercapture=canvas.onpointercancel=canvas.onpointerup=()=>{drag=null;};
  }
  const initial={...opts};
  function setPage(next){
    page=next;select('otab',page);selectView();
    ['render','scene','correction','diag'].forEach((id,i)=>show(id,i===page));
    displayLevels();
    if(info)refreshLabels();
    clearTimeout(timer);
    if(open)timer=setTimeout(()=>poll(++epoch),0);
  }
  function caption(){
    if(!info)return t('Waiting for audio');
    if(info.busy)return t('Waiting for audio');
    if(info.reason)return t('Omniphony unavailable · Kodi is handling audio');
    if(!info.input)return t('Nothing playing');
    if(!info.switchable)return t('This playback cannot switch audio renderer.');
    return info.active?t(info.active===info.default?'Default audio renderer':'Only for this movie'):t('Kodi is handling audio');
  }
  function kodiControls(){
    const area=find('settings');
    let data, generation=0, writing=false, reading=false, validUntil=0, items=[];
    const render=()=>{
      if(!area.isConnected)return;
      const expanded=!!area.querySelector('details[open]');
      const rows=(data?.groups||[]).flatMap(g=>g.items||[]);
      items=rows.filter(i=>i.visible!==false&&i.id.startsWith('audiooutput.')).map(settings.localise);
      const row=item=>`<label class="om-row"><strong>${tr(settings.label(item))}</strong>${settings.control(item)
        .replace('id="setting-','id="audio-setting-').replace('data-setting=', 'data-output=')}</label>`;
      const pass=items.find(i=>i.id==='audiooutput.passthrough')?.value;
      const optional=i=>i.id==='audiooutput.passthroughdevice'||/\w+passthrough$/.test(i.id);
      const formats=items.filter(optional);
      area.innerHTML=items.map(i=>optional(i)?'':row(i)).join('')+
        (pass&&formats.length?`<details${expanded?' open':''}><summary>${tr('Passthrough formats')}</summary>${formats.map(row).join('')}</details>`:'');
      if(!items.length)area.textContent=t('Unavailable');
    };
    area.onchange=async e=>{
      const el=e.target,item=items.find(i=>i.id===el.dataset.output);
      if(!item||writing||item.enabled===false)return;
      // A delayed read must not undo the user's choice. Kodi still verifies the previous value.
      ++generation;
      writing=true;area.inert=true;
      try{
        const value=settings.parse(item,item.kind==='boolean'?el.checked:el.value);
        data=await api('settingsApply',{id:item.id,value,expected:item.value,context:data.context});
        nextStatus=0;
      }catch{notice(t('Could not apply the audio settings.'),true);}
      finally{area.inert=false;writing=false;validUntil=0;render();}
    };
    return async visible=>{
      if(!visible){validUntil=0;return;}
      if(writing||reading||performance.now()<validUntil||area.contains(document.activeElement))return;
      const request=generation;
      reading=true;
      try{
        const next=await api('settingsRead');
        if(request!==generation||!area.isConnected||area.contains(document.activeElement))return;
        if(!data||JSON.stringify(data.groups)!==JSON.stringify(next.groups)){
          data=next;render();
        }else data=next;
      }catch{if(request===generation){data=null;render();}}
      finally{if(request===generation)validUntil=performance.now()+4000;reading=false;}
    };
  }
  function refreshLabels(){
    const a=info, playing=!!a.input, current=playing?a.active:a.default;
    const output=settings.output(a);
    const fallback=!!(a.busy||a.reason||playing&&!a.switchable);
    text('scope',t(playing?'For this movie':'Default audio renderer'));
    text('why',fallback?caption():playing?t('Default')+' · '+t(modes[a.default]):t('Nothing playing'));
    text('route',playing?[a.input,output].filter(Boolean).join('   ›   '):t('Nothing playing'));
    show('route',page!==0);
    show('save',playing&&page===0);
    show('omovie',playing);show('odefault',!playing);
    select('omovie',playing?a.active:-1);select('odefault',a.default);
    root.querySelectorAll('[data-omovie]').forEach(b=>b.disabled=pending||a.busy||!a.switchable);
    root.querySelectorAll('[data-odefault]').forEach(b=>b.disabled=pending||!!a.busy);
    const saved=a.active===a.default&&a.active===a.requested;
    const save=find('save');
    if(save.dataset.saved!==String(saved)){
      save.dataset.saved=String(saved);
      save.innerHTML=saved?icon('ok')+tr('Default selection'):tr('Set as default');
    }
    save.disabled=pending||a.busy||!playing||a.active!==a.requested||saved;
    for(const id of ['source','codec','track','step0'])text(id,a.input||'—');
    for(const id of ['device','stream','step2'])text(id,output||'—');
    for(const id of ['renderer','actual','step1'])text(id,playing?t(modes[a.active]):'—');
    text('sink',playing?[t(modes[a.active]),output].filter(Boolean).join(' · '):'—');
    text('fx',a.active===1?t(a.room?'On':'Off'):'—');
    const edit=page===0&&current!==0;
    show('kodi',current===0);
    show('tuning',edit);
    syncOutput(page===0&&!current);
    if(edit)syncLayout(current===2?2:(a.renderChannels===8||a.roomChannels===8?8:6));
    show('tracker',a.active===2&&!!a.tracking);
    const pose=['','Waiting for head movement','Head tracking active','Head tracking signal lost'];
    const key=[a.serial,a.generation,a.active].join('/');
    if(poseKey!==key){poseKey=key;hadPose=false;recenteredUntil=0;}
    if(a.tracking===2)hadPose=true;
    else recenteredUntil=0;
    const label=a.tracking===1&&hadPose?pose[3]:pose[a.tracking];
    text('pose',t(performance.now()<recenteredUntil?'Head tracking recentered.':
      label||'Head tracking unavailable'));
    find('recenter').disabled=pending||a.busy||a.tracking!==2;
    text('version',a.renderer);
    text('wanted',t(modes[a.requested]));
    text('reason',caption());
    window.CB1Correction?.update?.(a,page===2);
  }
  function updateLevels(next){
    const key=[next.serial,next.generation,next.active].join('/');
    if(lastKey!==key||Number(next.seq)<Number(frame?.seq))clearScope();
    lastKey=key;
    if(next.seq===frame?.seq)return;
    const valid=next.active&&next.rate&&Number(next.seq)>0;
    const index=name=>speakerPos.findIndex(s=>s[0]===name);
    next.meters.sort((a,b)=>index(a.channel)-index(b.channel));
    frame=next;
    if(valid){
      const time=performance.now();
      const last=record.at(-1);
      const points=new Map();
      for(const o of next.objects){
        if(!o.active)continue;
        const x=cl(o.x,-1,1),y=cl(o.y,-1,1),z=cl(o.z,-1,1);
        points.set(o.index,[2.9*x,3.3*y,1.12+z*(z>0?1.83:1.12),o.peak]);
      }
      record.push({time,peak:Math.max(0,...next.meters.map(x=>x.peak)),rms:next.rms,
        points,meters:next.meters,continuous:last&&time-last.time<=350});
      while(record.length&&time-record[0].time>5000)record.shift();
    }else record=[];
    displayLevels();
  }
  function displayLevels(){
    const valid=record.length>0;
    const rate=valid?fmt(frame.rate/1000)+' kHz':'—';
    const delay=valid?(1000*frame.latency/frame.rate).toFixed(2)+' ms':'—';
    const n=valid?frame.meters.length:0;
    const layout=n===2?'2.0':n===6?'5.1':n===8?'7.1':n?String(n):'';
    const peak=record.at(-1)?.peak;
    const active=valid?frame.objects.filter(o=>o.active):[];
    text('sample',valid?fmt(frame.rate)+' Hz':'—');
    text('delay',delay);text('ms',delay);
    text('declared',valid?frame.objects.length:'—');text('audible',valid?frame.audible:'—');
    text('count',valid?frame.audible:'—');
    text('total',valid?t('of {count} declared').replace('{count}',frame.objects.length):'');
    text('rate',valid?t('Instant levels')+' · '+rate:'');
    text('format',valid?[layout,rate].filter(Boolean).join(' · '):'');
    updateKey();
    text('live',valid?'●  '+t('Live'):'');
    text('empty',valid?'':info?.active?t('Waiting for audio'):caption());
    find('scene').classList.toggle('om-dense',active.length>10);
    meters('objects',active,valid?(frame.objects.length?'No active objects':'Channel-based audio'):'');
    meters('meters',valid?frame.meters:[],'');
    meters('master',valid?[{channel:'Master',peak}]:[],'');
    text('channels',t(frame?.active===2?'Headphone output':'Speakers'));
    text('peak',valid?db(peak)+' dBFS':'—');
    text('rms',valid?db(frame.rms)+' dBFS':'—');
    text('space',valid&&peak>0?(-20*Math.log10(peak)).toFixed(1)+' dB':'—');
    draw();
  }
  function meters(id,items,fallback){
    const node=find(id);
    const key=items.length?frame.active+'/'+items.map(item=>item.channel??item.index).join('/'):fallback;
    if(node.dataset.layout!==key){
      node.dataset.layout=key;
      node.classList.toggle('om-many',items.length>10);
      node.replaceChildren();
      if(!items.length&&fallback)node.textContent=t(fallback);
      for(const row of items){
        const div=document.createElement('div');
        const tag=frame.active===2&&row.channel?t(row.channel):row.channel??String(row.index).padStart(2,'0');
        div.className='om-meter';
        if(row.index!==undefined){
          div.dataset.object=String(row.index);
          div.style.setProperty('--pin',colours[row.index%colours.length]);
        }
        div.innerHTML='<span>'+esc(tag)+'</span><b><i></i></b><small></small>';
        node.append(div);
      }
    }
    const now=record.at(-1)?.time;
    items.forEach((v,i)=>{
      const row=node.children[i];
      let hold=v.peak;
      for(let j=record.length-1;j>=0&&now-record[j].time<500;j--){
        const r=record[j];
        const value=id==='master'?r.peak:v.channel?r.meters[i]?.peak:r.points.get(v.index)?.[3];
        if(value>hold)hold=value;
        if(!r.continuous)break;
      }
      row.style.setProperty('--level',fill(v.peak)+'%');
      row.style.setProperty('--hold',fill(hold)+'%');
      row.lastChild.textContent=db(v.peak);
    });
  }
  function clearScope(){
    frame=null;record=[];lastKey='';
    if(open&&find('objects'))displayLevels();
  }
  const cl=(n,min,max)=>Math.max(min,Math.min(max,n));
  const hex=(colour,opacity)=>colour+Math.round(cl(opacity,0,1)*255).toString(16).padStart(2,'0');
  function draw(){
    if(!open)return;
    if(page===1)drawRoom();
    if(page===3)drawHistory();
  }
  function drawHistory(){
    const histo=surface('history');
    if(!histo)return;
    const style=getComputedStyle(root);
    const muted=style.getPropertyValue('--muted'),accent=style.getPropertyValue('--hi'),blue=style.getPropertyValue('--scope-input');
    const ctx=histo.c,W=histo.w,H=histo.h;
    ctx.font='11px system-ui';ctx.fillStyle=muted;
    const at=v=>H-14-(H-24)*fill(v)/100;
    for(let d=0;d<=60;d+=20){
      const y=10+(H-24)*d/60;ctx.fillText(String(-d),1,y+4);
      ctx.globalAlpha=.18;ctx.fillRect(28,y,W-29,1);ctx.globalAlpha=1;
    }
    for(const [name,col] of [['peak',accent],['rms',blue]]){
      ctx.beginPath();ctx.strokeStyle=col;ctx.lineWidth=1.6;
      let prev=-1e9;
      for(const b of record){
        const x=W-2-(W-30)*(record.at(-1).time-b.time)/5000;
        if(b.time-prev>350)ctx.moveTo(x,at(b[name]));else ctx.lineTo(x,at(b[name]));
        prev=b.time;
      }
      ctx.stroke();
    }
  }
  function surface(id){
    const canvas=find(id),w=canvas.clientWidth,h=canvas.clientHeight;
    if(!w||!h)return null;
    const scale=Math.min(2,window.devicePixelRatio||1);
    if(canvas.width!==Math.round(w*scale)||canvas.height!==Math.round(h*scale)){
      canvas.width=Math.round(w*scale);canvas.height=Math.round(h*scale);
    }
    const c=canvas.getContext('2d');
    c.setTransform(scale,0,0,scale,0,0);
    c.clearRect(0,0,w,h);
    return {c,w,h};
  }
  // The positions share Kodi's coordinate frame. A new track or seek starts a fresh history.
  function drawRoom() {
    const surfaceData = surface('room');
    if (!surfaceData || !record.length) return;
    const {
      w,
      h,
      c: g
    } = surfaceData, pi = Math.PI, rad = pi / 180;
    const palette = getComputedStyle(root);
    const accent = palette.getPropertyValue('--hi').trim();
    const top = mode === 1,
      front = mode === 2;
    const a = mode ? 0 : yaw * rad,
      b = top ? pi / 2 : front ? 0 : tilt * rad;
    const ca = Math.cos(a),
      sa = Math.sin(a),
      cb = Math.cos(b),
      sb = Math.sin(b);
    const bounds = [2.9, 3.3, 2.95];
    const current = record.at(-1),
      headphones = frame.active === 2;
    g.lineCap = 'round';
    g.lineJoin = 'round';
    const path = (pts, fill, col, l = 1, dash = []) => {
      if (!pts.length) return;
      g.beginPath();
      g.moveTo(pts[0][0], pts[0][1]);
      for (let i = 1; i < pts.length; i++) g.lineTo(pts[i][0], pts[i][1]);
      if (fill) {
        g.closePath();
        g.fillStyle = fill;
        g.fill()
      }
      if (col) {
        g.setLineDash(dash);
        g.strokeStyle = col;
        g.lineWidth = l;
        g.stroke();
        if (dash.length) g.setLineDash([])
      }
    };
    const dot = (p, r, fill, col, l = 1) => {
      if (r <= 0) return;
      g.beginPath();
      g.arc(p[0], p[1], r, 0, pi * 2);
      if (fill) {
        g.fillStyle = fill;
        g.fill()
      }
      if (col) {
        g.strokeStyle = col;
        g.lineWidth = l;
        g.stroke()
      }
    };
    const glow = (p, r, col, a) => {
      if (!(r > 0)) return;
      let grad = g.createRadialGradient(p[0], p[1], 0, p[0], p[1], r);
      grad.addColorStop(0, hex(col, a));
      grad.addColorStop(.4, hex(col, a * .5));
      grad.addColorStop(1, hex(col, 0));
      dot(p, r, grad)
    };

    function coords(x, y, z) {
      const X = ca * x + sa * y,
        Y = ca * y - sa * x,
        Z = z - bounds[2] / 2,
        dep = cb * Y - sb * Z,
        f = top || front ? 1 : 1 / (1 + dep / 18);
      return [X * f, (-Y * sb - Z * cb) * f, dep]
    }
    let corners = [
        [-2.9, 3.3, 0],
        [2.9, 3.3, 0],
        [2.9, -3.3, 0],
        [-2.9, -3.3, 0]
      ],
      vertices = corners.concat(corners.map(([x, y]) => [x, y, bounds[2]])),
      prj = vertices.map(q => coords(...q)),
      xs = prj.map(q => q[0]),
      ys = prj.map(q => q[1]);
    let xmin = Math.min(...xs),
      xmax = Math.max(...xs),
      ymin = Math.min(...ys),
      ymax = Math.max(...ys);
    const U = cl(Math.min(w / 680, (h - 10) / 432), .62, 1.32),
      margin = 16 * U,
      scale = Math.min((w - 2 * margin) / (xmax - xmin), (h - 2 * margin) / (ymax - ymin));
    let P = (x, y, z) => {
      let [u, v, d] = coords(x, y, z);
      return [(u - (xmax + xmin) / 2) * scale + w / 2, (v - (ymax + ymin) / 2) * scale + h / 2, d]
    };
    const q = vertices.map(v => P(...v)),
      line = (p1, p2, co, l = 1, d = []) => path([p1, p2], null, co, l, d);
    let layer = g.createLinearGradient(0, 0, w, h);
    layer.addColorStop(0, '#46899a20');
    layer.addColorStop(.35, '#47799c32');
    layer.addColorStop(1, '#153e5442');
    if (opts.room) {
      if (!top)
        for (let [i, j] of [
            [0, 1],
            [1, 2],
            [2, 3],
            [3, 0]
          ]) {
          let far = q[i][2] + q[j][2] > 1;
          if (far) path([q[i], q[j], q[j + 4], q[i + 4]], '#528ab019', '#7caccc60', 1)
        }
      path(q.slice(0, 4), layer, '#7db8d494', 1);
    }
    if (opts.grid && !front) {
      for (let i = 1; i < 12; i++) {
        let x = -2.9 + i * 5.8 / 12,
          y = -3.3 + i * 6.6 / 12,
          co = i === 6 ? '#97c3d971' : '#98c2e32d';
        line(P(x, -3.3, 0), P(x, 3.3, 0), co, .8);
        line(P(-2.9, y, 0), P(2.9, y, 0), co, .8)
      }
      for (let r of [1, 2]) path(Array.from({
        length: 97
      }, (_, i) => P(r * Math.cos(i * pi / 48), r * Math.sin(i * pi / 48), .01)), null, '#b3d5fc63', .95, [3,
        5
      ])
    }
    if (!top) {
      if (opts.room)
        for (let i = 0; i < 4; i++) {
          let j = (i + 1) % 4;
          line(q[i + 4], q[j + 4], '#94cbe570', 1.1);
          line(q[i], q[i + 4], '#94cbe547', 1)
        }
      if (opts.grid)
        for (let z of [1, 2]) {
          line(P(-2.9, 3.3, z), P(2.9, 3.3, z), '#89caff2d', 1, [4, 5]);
          line(P(sa < 0 ? 2.9 : -2.9, -3.3, z), P(sa < 0 ? 2.9 : -2.9, 3.3, z), '#89caff27', 1, [4, 5])
        }
    }
    if (opts.room) {
      let scr = [P(-1.65, 3.275, .95), P(1.65, 3.275, .95), P(1.65, 3.275, 2.43), P(-1.65, 3.275, 2.43)];
      if (!top) {
        let sg = g.createLinearGradient(scr[3][0], scr[3][1], scr[1][0], scr[1][1]);
        sg.addColorStop(0, '#b9def954');
        sg.addColorStop(1, '#5596c327');
        path(scr, sg, '#abd5f393', 1)
      } else line(scr[0], scr[1], '#b3d5fc', 4);

    }
    const actors = [],
      pendingLabels = [],
      occupied = [];
    const label = (title, x, y, size, colour) => {
      if (!opts.labels) return;
      pendingLabels.push(() => {
        g.font = '600 ' + size + 'px system-ui';
        const width = g.measureText(title).width + 11,
          height = size + 7;
        const px = cl(x, width / 2 + 1, w - width / 2 - 1);
        for (const delta of [0, height, -height, 2 * height, -2 * height]) {
          const py = y + delta;
          if (py < height / 2 || py > h - height / 2) continue;
          if (occupied.some(r => Math.abs(r.x - px) < (width + r.width) / 2 + 1 && Math.abs(r.y - py) <
              height + 1)) continue;
          occupied.push({
            x: px,
            y: py,
            width
          });
          g.fillStyle = '#081624ee';
          g.beginPath();
          g.roundRect(px - width / 2, py - height / 2, width, height, 5);
          g.fill();
          g.fillStyle = colour;
          g.textAlign = 'center';
          g.textBaseline = 'middle';
          g.fillText(title, px, py + .5);
          break;
        }
      });
    };

    function cabinet(info, amp) {
      let [id, x, y, z] = info, pp = P(x, y, z), sub = id === "LFE";
      let co = "#93bedb",
        sv = sub ? .175 : .124,
        sz = sub ? .235 : .20;
      let yaw = Math.atan2(-x, -y),
        tr = (a, b, h) => P(x + a * Math.cos(yaw) + b * Math.sin(yaw), y - a * Math.sin(yaw) + b * Math.cos(yaw),
          z + h);
      let vv = [
        [-sv, -sv],
        [-sv, sv],
        [sv, sv],
        [sv, -sv]
      ].map(r => tr(...r, -sz));
      vv.push(...[
        [-sv, -sv],
        [-sv, sv],
        [sv, sv],
        [sv, -sv]
      ].map(r => tr(...r, sz)));
      if (opts.depth && !top && !front) line(P(x, y, 0), pp, '#8bbde95c', .8, [2, 3]);
      if (amp > .00001) glow(pp, (sub ? 25 : 20) * U, co, .14 + .2 * cl(amp, 0, 1));
      if (scale < 23) {
        dot(pp, 5, co, '#142234', 1);
        return
      }
      let panels = [
        [0, 1, 5, 4],
        [1, 2, 6, 5],
        [2, 3, 7, 6],
        [3, 0, 4, 7],
        [4, 5, 6, 7],
        [0, 1, 2, 3]
      ].map((indices, n) => ({
        n,
        points: indices.map(k => vv[k])
      })).sort((a, b) => b.points.reduce((m, p) => m + p[2], 0) - a.points.reduce((m, p) => m + p[2], 0));
      for (let d of panels) {
        let u = d.n;
        path(d.points, ['#2a4a60', '#365977', '#35536a', '#294359', co, '#172a3d'][u], hex(co, .82), .84);
        if (u === 1) {
          for (let k of [0, 1]) {
            let r = k ? sv * .24 : sv * .63;
            if (sub && k) continue;
            path(Array.from({
              length: 21
            }, (_, j) => tr(r * Math.cos(j * pi / 10), sv, (sub ? 0 : k ? .10 : -.05) + r * Math.sin(j *
              pi / 10))), '#0a1a2c', co, .8)
          }
        }
      }

      label(id, pp[0], pp[1] + sz * scale + 11, cl(U * 11, 10, 13), co);
    }
    let head = P(0, 0, 1.12);

    function hear() {
      let hs = 15 * U;
      let pos = P(0, 0, 0);
      line(pos, head, hex(accent, .48), 1, [2, 3]);
      let ring = Array.from({
        length: 65
      }, (_, i) => P(.42 * Math.cos(i * pi / 32), .42 * Math.sin(i * pi / 32), 0));
      path(ring, hex(accent, .045), hex(accent, .51), 1);
      let nose = P(0, .66, 1.12),
        d = Math.atan2(nose[1] - head[1], nose[0] - head[0]);
      g.save();
      g.translate(head[0], head[1]);
      g.rotate(d);
      path([
        [hs * .5, hs * .5],
        [hs * 2.9, hs * .94],
        [hs * 2.9, -hs * .94],
        [hs * .5, -hs * .5]
      ], hex(accent, .105));
      line([hs, 0], [hs * 2.35, 0], hex(accent, .64), 1.2);
      g.beginPath();
      g.ellipse(-3, 0, hs * 1.2, hs * 1.42, 0, 0, pi * 2);
      g.fillStyle = '#192e43';
      g.fill();
      g.strokeStyle = hex(accent, .63);
      g.lineWidth = 1.4;
      g.stroke();
      let gg = g.createRadialGradient(-hs * .25, -hs * .4, 0, 0, 0, hs);
      gg.addColorStop(0, '#f1f8ff');
      gg.addColorStop(1, '#89a8c3');
      dot([0, 0], hs * .78, gg);
      path([
        [hs * .5, -hs * .25],
        [hs * 1.06, 0],
        [hs * .5, hs * .25]
      ], '#c5ddef');
      for (let i of [-1, 1]) {
        g.fillStyle = headphones ? accent : '#91b1cf';
        g.beginPath();
        g.roundRect(-hs * .4, i * hs * .8 - hs * .12, hs * .9, hs * .29, hs * .11);
        g.fill()
      }
      g.restore()
    }
    actors.push({
      depth: head[2],
      draw: hear
    });

    const actual = new Map(frame.meters.map(m => [m.channel, m.peak]));
    for (const spec of speakerPos) {
      if (!headphones && !actual.has(spec[0])) continue;
      actors.push({
        depth: P(...spec.slice(1))[2],
        draw: () => cabinet(spec, headphones ? 0 : actual.get(spec[0]) || 0)
      });
    }
    const dense = current.points.size > 20;
    const duration = opts.seconds * 1000;
    // Accumulate in the room's coordinate system so trails stay attached while the camera turns.
    function energySpot(x, y, z, peak, colour, fade) {
      const f = fade * cl((20 * Math.log10(Math.max(.00001, peak)) + 46) / 31, 0, 1);
      if (!f) return;
      const radius = scale * (.48 + f * .42),
        pos = P(x, y, 0);
      g.save();
      g.globalCompositeOperation = 'lighter';
      if (opts.volume !== 2) {
        g.save();
        g.translate(pos[0], pos[1]);
        g.scale(1, Math.max(.22, sb));
        glow([0, 0], radius * 1.48, '#177ac4', .16 * f);
        glow([0, 0], radius, '#33e3af', .19 * f);
        glow([0, 0], radius * .52, '#ffb04a', .37 * f);
        g.restore();
      }
      if (opts.volume !== 1) glow(P(x, y, z), radius * 1.14, colour, .18 * f);
      g.restore();
    }
    if (energy) {
      const stride = Math.max(2, Math.ceil(record.length * Math.max(1, current.points.size) / 600));
      for (let j = record.length - 1; j >= 0; j -= stride) {
        const step = record[j],
          fade = 1 - (current.time - step.time) / duration;
        if (fade <= 0) break;
        for (const [id, p] of step.points) energySpot(...p, colours[id % colours.length], fade);
      }
    }
    if (opts.object)
      for (const [id, [x, y, z, peak]] of current.points) {
        const p = P(x, y, z),
          foot = P(x, y, .005),
          clr = colours[id % colours.length];
        if (!top && opts.depth) {
          line(foot, p, hex(clr, .5), 1, [3, 4]);
          dot(foot, 2.6, hex(clr, .7))
        }
        if (opts.trails) {
          let prev = p;
          for (let k = record.length - 2; k >= 0; k--) {
            const step = record[k],
              q = step.points.get(id),
              f = 1 - (current.time - step.time) / duration;
            if (!q || !record[k + 1].continuous || f <= 0) break;
            const next = P(q[0], q[1], q[2]);
            if (Math.hypot(next[0] - prev[0], next[1] - prev[1]) < .4) continue;
            if (opts.blur && !dense) line(prev, next, hex(clr, .09 * f), 10 * f * U);
            line(prev, next, hex(clr, .63 * f), (.65 + f * 1.55) * U);
            prev = next;
          }
        }
        actors.push({
          depth: p[2],
          draw() {
            const r = U * cl(11 + .17 * 20 * Math.log10(Math.max(.00001, peak)), 4.4, 11) * (dense ? .78 : 1);

            glow(p, 3.7 * r, clr, .32);
            if (opts.style === 1) dot(p, r * 1.8, hex(clr, .13), hex(clr, .85), 1.2);
            else if (opts.style === 2) glow(p, 4 * r, clr, .92);
            else if (opts.style === 3) dot(p, r, clr);
            else {
              const grad = g.createRadialGradient(p[0] - r * .35, p[1] - r * .34, r * .12, p[0], p[1], r);
              grad.addColorStop(0, '#f2fcff');
              grad.addColorStop(.39, clr);
              grad.addColorStop(1, hex(clr, .61));
              dot(p, r, grad, clr, .85);
            }
            label(String(id).padStart(2, '0'), p[0] + r + 13, p[1] - 12, cl(U * 12.3, 11, 15), clr);
          }
        });
      }
    actors.sort((x, y) => y.depth - x.depth).forEach(a => a.draw());
    pendingLabels.forEach(fn => fn());
    if (opts.axis) {
      const x = 34,
        y = h - 38;
      for (const [dx, dy, dz, id, col] of [
          [1, 0, 0, 'X', '#fe999a'],
          [0, 1, 0, 'Y', '#71eabc'],
          [0, 0, 1, 'Z', '#8bb7ff']
        ]) {
        const to = coords(dx, dy, 1.475 + dz),
          base = coords(0, 0, 1.475),
          u = to[0] - base[0],
          v = to[1] - base[1];
        if (Math.hypot(u, v) < .05) continue;
        line([x, y], [x + u * 20, y + v * 20], col, 1.4);
        g.fillStyle = col;
        g.textAlign = 'center';
        g.textBaseline = 'middle';
        g.font = '600 10px system-ui';
        g.fillText(id, x + u * 29, y + v * 29);
      }
    }
  }
  function spatial(head,layout,selected){
 const byName=Object.fromEntries(layout.map(ch=>[speakerKey(ch),ch]));
 const ls=Object.keys(byName),key=speakerKey(selected);
 const pos={L:[170,72],C:[340,55],R:[510,72],SL:[96,242],SR:[584,242],BL:[201,351],BR:[479,351],LFE:[600,73]};
 let view=`<svg viewBox="0 0 680 400" role="group" aria-label="${tr(head?'Virtual speakers':'Speaker layout')}"><defs><radialGradient id="audio-halo"><stop stop-color="var(--hi)" stop-opacity=".14"/><stop offset="1" stop-color="var(--hi)" stop-opacity="0"/></radialGradient><linearGradient id="audio-ray" x1="0" x2="0" y1="0" y2="100%"><stop stop-color="var(--hi)" stop-opacity=".21"/><stop offset="1" stop-color="var(--hi)" stop-opacity="0"/></linearGradient></defs>
 <ellipse cx="340" cy="210" rx="305" ry="187" fill="url(#audio-halo)"/><g stroke="var(--scope-grid)" stroke-width="1" fill="none"><ellipse cx="340" cy="210" rx="249" ry="154"/><ellipse cx="340" cy="210" rx="164" ry="105" stroke-dasharray="4 5"/><ellipse cx="340" cy="210" rx="84" ry="57"/><path d="M37 210H643M340 26V384" stroke-dasharray="3 7"/></g>
 <path d="M242 9Q340 3 438 9" stroke="var(--muted)" stroke-width="4" fill="none" stroke-linecap="round"/><text x="340" y="28" fill="var(--muted)" font-size="13" text-anchor="middle">${tr(head?'Front':'Screen')}</text>`;
 if(!head&&ls.includes(key)){let [x,y]=pos[key];view+=`<g transform="translate(${x} ${y}) rotate(${Math.atan2(y-210,x-340)*180/Math.PI+90})"><path d="M0 0 L-42 ${Math.hypot(x-340,y-210)} H42Z" fill="url(#audio-ray)"/></g>`}
 view+=ls.map(k=>{let [x,y]=pos[k],hot=k===key;return `<g transform="translate(${x},${y})" aria-pressed="${hot}" class="om-speaker" tabindex="0" role="button" aria-label="${tr(channelNames[byName[k]])}" data-speaker="${k}">${k==='LFE'?'':`<path d="M0 0L${340-x} ${210-y}" stroke="${hot?'var(--hi)':'var(--scope-grid)'}" stroke-opacity="${hot?'.8':'1'}" fill="none" stroke-dasharray="${hot?'4 5':'2 4'}"/>`}${hot?'<circle r="33" fill="var(--hi)" opacity=".10"/><circle r="30" fill="none" stroke="var(--hi)" stroke-opacity=".55"/>':''}<rect class="om-disc" x="${k==='LFE'?-29:-23}" y="-21" width="${k==='LFE'?58:46}" height="42" rx="${k==='LFE'?9:22}" stroke="${hot?'var(--hi)':'var(--outline)'}" fill="${hot?'var(--hi)':'var(--active)'}"/><text x="0" y="6" fill="${hot?'var(--bg)':'var(--text)'}" font-size="16" font-weight="650" text-anchor="middle">${k}</text></g>`}).join('');
 view+=`<g transform="translate(340 210)"><circle r="49" fill="var(--panel)" stroke="var(--outline)"/><g fill="none" stroke="var(--text)" stroke-width="2.7" stroke-linecap="round" stroke-linejoin="round">${head?'<path d="M-25 9V-3a25 25 0 1 1 50 0V9"/><rect x="-25" y="1" width="12" height="21" rx="5"/><rect x="13" y="1" width="12" height="21" rx="5"/>':'<path d="M-9-46L0-56L9-46" stroke="var(--hi)" stroke-width="3.5"/><circle cy="-10" r="10.5" stroke-width="3.3"/><path d="M-20 20C-20 1 20 1 20 20Z" stroke-width="3.3"/>'}</g></g></svg>`;
 return `<div class="om-map">${view}</div>`;
}
  // Only expose controls implemented by the renderer. The file paths for
  // personal SOFA measurements are resolved in Kodi's current profile.
  function setupTuning(){
    const area=find('tuning');
    area.innerHTML=`<div class="om-split">
      <div>
        <div class="om-title"><h2 id="audio-installation"></h2><small id="audio-port"></small></div>
        <div class="om-row" id="audio-configuration"><span>${tr('Layout to edit')}</span>
          <div class="om-seg"><button data-layout="6">5.1</button><button data-layout="8">7.1</button></div>
        </div>
        <p id="audio-alignment" hidden></p>
        <div class="om-row" id="audio-filters"><span>${tr('Room correction')}</span>
          <button class="om-link" id="audio-measures">${tr('Measurements and filters')} ›</button>
        </div>
        <div class="om-devices"></div>
        <div class="om-tools">
          <button class="om-tool" id="audio-advanced" aria-expanded="false">${tr('Advanced settings')}</button>
          <button class="om-main" id="audio-apply">${tr('Apply to next playback')}</button>
          <button class="om-link" id="audio-discard">${tr('Discard changes')}</button>
        </div>
      </div>
      <div>
        <div class="om-title"><h2 id="audio-speaker-title"></h2><small id="audio-arrangement"></small></div>
        <div id="audio-plan"></div>
        <div class="om-row"><strong id="audio-speaker"></strong><small id="audio-values"></small></div>
      </div>
    </div>
    <p role="status" id="audio-notice"></p>
    <div id="audio-expanded" hidden><div id="audio-extra"></div><div class="om-tools"></div></div>`;
    const toggle=find('advanced'),extras=find('extra'), main=area.querySelector('.om-devices');
    const apply=find('apply'),discard=find('discard'),result=find('notice');
    const tools=find('expanded').querySelector('.om-tools');
    let busy=false,data=null,count=0,changed=false,channel='FL',layout=0,wanted=0;
    const btn=(label,click)=>{
      const el=document.createElement('button');el.className='om-tool';el.textContent=t(label);
      el.onclick=click;tools.append(el);return el;
    };
    find('measures').onclick=()=>setPage(2);
    apply.onclick=()=>exchange(count,true);
    discard.onclick=()=>exchange(wanted||count);
    toggle.onclick=()=>{
      const open=find('expanded').hidden;
      show('expanded',open);toggle.setAttribute('aria-expanded',open);
      if(open)find('expanded').scrollIntoView({block:'nearest'});
    };
    for(const button of area.querySelectorAll('[data-layout]')){
      button.onclick=()=>{if(!changed&&!busy)exchange(wanted=Number(button.dataset.layout));};
    }
    function channels(){
      if(count!==2)return data.channels;
      return data.tuning.controls.mode==='direct'?['FL','FR','C','SL','SR']:Object.keys(channelNames);
    }
    function describe(){
      text('speaker',t(channelNames[channel]));
      const o=data.tuning.controls[channel];
      text('values',count===2?t('Virtual position'):o.gain.toFixed(1)+' dB · '+o.delay.toFixed(1)+' ms');
    }
    function highlight(){
      describe();
      find('plan').innerHTML=spatial(count===2,channels(),channel);
    }
    function pick(name,keyboard=false){
      if(!name||name===channel||busy)return;
      if(!channels().includes(name))return;
      channel=name;
      if(count===2)highlight();else render();
      if(keyboard)find('plan').querySelector('[aria-pressed=true]')?.focus();
    }
    const hit=e=>{
      const key=e.target.closest('[data-speaker]')?.dataset.speaker;
      if(key)pick(channels().find(ch=>speakerKey(ch)===key),e.type==='keydown');
    };
    find('plan').onclick=hit;
    find('plan').onkeydown=e=>{if(e.key==='Enter'||e.key===' '){e.preventDefault();hit(e);}};
    function field(tag,label,holder){
      const wrap=document.createElement('label'),el=document.createElement(tag),span=document.createElement('span');
      wrap.className='om-row';span.textContent=t(label);wrap.append(span,el);holder.append(wrap);return el;
    }
    function stepper(el,unit){
      const row=el.parentNode, wrap=document.createElement('div'),range=el.cloneNode();
      wrap.className='om-adjust';row.classList.add('om-param');
      range.type='range';range.value=el.value;
      const title=row.firstChild.textContent;
      const label=document.createElement('span');label.textContent=title;
      const div=document.createElement('div');div.className=row.className;row.replaceWith(div);
      div.append(label,wrap);
      const nudge=(up)=>{
        const b=document.createElement('button');b.textContent=up?'+':'−';
        b.setAttribute('aria-label',title+' '+b.textContent);
        b.onclick=()=>{up?el.stepUp():el.stepDown();el.dispatchEvent(new Event('input',{bubbles:true}));};
        return b;
      };
      for(const ctrl of [range,el])ctrl.setAttribute('aria-label',title);
      const u=document.createElement('small');u.textContent=unit;
      wrap.append(nudge(false),range,nudge(true),el,u);
      const sync=()=>{
        range.value=el.value;
        const percent=(Number(range.value)-Number(range.min))/(Number(range.max)-Number(range.min))*100;
        range.style.setProperty('--pos',percent+'%');
      };
      range.oninput=()=>{el.value=range.value;el.dispatchEvent(new Event('input',{bubbles:true}));};
      el.addEventListener('input',sync);sync();
    }
    const reset=btn('Restore defaults',()=>edit(structuredClone(data.defaults.controls)));

    const download=btn('Export JSON',()=>{
      const a=document.createElement('a');a.download='Omniphony-'+count+'ch.json';
      a.href=URL.createObjectURL(new Blob([JSON.stringify({format:'Omniphony tuning',channels:count,
        controls:data.tuning.controls},null,2)],{type:'application/json'}));
      a.click();setTimeout(()=>URL.revokeObjectURL(a.href),1500);
    });
    const picker=document.createElement('input');
    picker.type='file';picker.accept='.json';picker.hidden=true;
    picker.onchange=async()=>{
      const file=picker.files[0];picker.value='';if(!file)return;
      try{
        if(file.size>32768)throw Error();
        const raw=JSON.parse(await file.text());
        if(raw.format!=='Omniphony tuning'||raw.channels!==count)throw Error();
        const verify=(model,v)=>{
          if(typeof v!==typeof model||v===null)throw Error();
          if(typeof v==='object'){
            if(Object.keys(model).length!==Object.keys(v).length)throw Error();
            for(const k in model)verify(model[k],v[k]);
          }
        };
        // A file must never start a new local sensor on the next playback.
        if(count===2&&data.defaults.controls.tracking!==undefined)
          raw.controls.tracking=data.tuning.controls.tracking;
        verify(data.defaults.controls,raw.controls);
        edit(raw.controls);
      }catch{result.textContent=t('Check the file and speaker layout.');}
    };
    const upload=btn('Import JSON',()=>picker.click());
    tools.append(picker);
    function lock(){
      toggle.disabled=busy||!data;
      apply.disabled=busy||!data||!changed;discard.disabled=busy||!changed;
      apply.hidden=discard.hidden=!changed;
      for(const b of [reset,download,upload])b.disabled=busy||!data;
      for(const b of area.querySelectorAll('[data-layout]'))b.disabled=busy||changed;
      main.inert=extras.inert=busy;
      for(const b of root.querySelectorAll('[data-omovie],[data-odefault]')){
        if(busy||changed)b.disabled=true;
        else if(info)b.disabled=!!(pending||info.busy||(b.hasAttribute('data-omovie')&&!info.switchable));
      }
    }
    const touch=()=>{changed=true;result.textContent='';lock();};
    function edit(value){
      data.tuning.controls=value;touch();render();
    }
    function render(){
      main.replaceChildren();extras.replaceChildren();
      const c=data.tuning.controls,head=count===2;
      if(!channels().includes(channel))channel='FL';
      text('installation',t(head?'Headphone listening':'Setup'));
      text('speaker-title',t(head?c.mode==='direct'?'Listening positions':'Virtual speakers':'Speaker layout'));
      text('arrangement',head?(c.mode==='direct'?'':'7.1 · ')+t('Virtual scene'):(count===6?'5.1':'7.1')+' · '+t('Top view'));
      show('configuration',!head);show('filters',!head);
      select('layout',count);
      function row(owner,key,title,options,unit='',holder=main){
        const [min,max,step]=options;
        const combo=Array.isArray(min);
        const el=field(combo?'select':'input',title,holder);
        if(combo){
          for(const [value,name,disabled] of options){
            const o=new Option(t(name),value);
            o.disabled=!!disabled;el.add(o);
          }
          el.value=owner[key];
        }else if(min===undefined){
          el.type='checkbox';el.className='switch';el.checked=owner[key];
        }else{
          Object.assign(el,{type:'number',min,max,step,required:true,value:owner[key]});
          stepper(el,unit);
        }
        el.oninput=()=>{
          if(el.type==='number'&&!el.validity.valid)return;
          owner[key]=combo?el.value:min===undefined?el.checked:el.valueAsNumber;
          if(key==='source'&&el.value==='brir'){c.mode='cascaded';c.reverb=false;c.reflections=false;}
          if(key==='cutoff')for(const v of Object.values(c))v.cutoff=owner[key];
          touch();
          if(key==='mode'||key==='source'||key==='reverb'||key==='tracking')render();
          else describe();
        };
      }
      if(count===2){
        if(c.source!=='brir')row(c,'mode','Binaural',[['direct','Direct'],['cascaded','Virtual speakers']]);
        row(c,'source','HRTF',[['saf','KEMAR'],['synthetic','Synthetic'],['sofa','SOFA',!data.sofa],['brir','BRIR',!data.brir]]);
        if(c.source!=='brir'){
          if(c.source!=='sofa')row(c,'radius','Head radius',[60,120,.5],'mm');
          row(c,'reflections','Early reflections',[]);
          row(c,'reverb','Reverb',[]);
          if(c.reverb)row(c,'decay','Decay',[.1,3,.1],'s');
        }
        row(c,'left','Left',[-24,0,.1],'dB',extras);row(c,'right','Right',[-24,0,.1],'dB',extras);
        if(data.tracker||c.tracking&&c.tracking!=='off'){
          row(c,'tracking','Head tracking',[['off','Off'],['nx','Waves Nx · Bluetooth',!data.tracker],
            ['sony','Sony · UDP',!data.tracker]]);
          if(c.tracking!=='off'){
            const hint=document.createElement('p');
            hint.textContent=t(c.tracking==='sony'?'Requires a local Sony pose sender on 127.0.0.1, port 4243.':
              'Requires a Waves Nx tracker and Bluetooth LE.');
            main.append(hint);
          }
        }
        const note=document.createElement('p');note.textContent=t('Local files')+' · special://profile/omniphony/ · headphones.sofa · room.sofa';
        extras.append(note);
      }else{
        const sel=field('select','Channel',main);
        for(const ch of data.channels)sel.add(new Option(t(channelNames[ch]),ch));
        sel.value=channel;sel.onchange=()=>pick(sel.value);
        row(c[channel],'gain','Gain',[-24,0,.1],'dB');
        row(c[channel],'delay','Delay',[0,50,.1],'ms');
        row(c.LFE,'cutoff','Object crossover',[0,200,1],'Hz',extras);
        const note=document.createElement('p');
        note.textContent=t('Speaker gains and relative delays apply to this layout across devices. Keep at least one channel at 0 ms.')+' '+t('Set 30–200 Hz to send object bass to the subwoofer, or 0 to disable. The original LFE feed is preserved.');
        extras.append(note);
      }
      highlight();lock();
    }
    async function exchange(n,save=false){
      if(busy)return;
      if(save){
        for(const el of area.querySelectorAll('input,select')){
          if(!el.reportValidity())return;
        }
        if(n!==2&&!Object.values(data.tuning.controls).some(v=>v.delay===0)){
          result.textContent=t('Keep at least one channel at 0 ms.');return;
        }
        if(n!==2&&Object.values(data.tuning.controls).some(v=>v.cutoff!==data.tuning.controls.LFE.cutoff||v.cutoff>0&&v.cutoff<30)){
          result.textContent=t('Set 30–200 Hz to send object bass to the subwoofer, or 0 to disable. The original LFE feed is preserved.');return;
        }
      }
      busy=true;lock();
      try{
        const response=await api(save?'omniSaveTuning':'omniTuning',save?{channels:n,tuning:data.tuning}:{channels:n});
        if(!area.isConnected)return;

        data=response;changed=false;count=n;

        render();
        alignment();
        result.textContent=save?t('Settings apply when the next audio stream opens.'):'';
      }catch{result.textContent=t('Check the settings and reload the current configuration.');}
      finally{busy=false;lock();}
    }
    function alignment(){
      if(!info)return;
      const actual=({6:'5.1',8:'7.1'})[info.roomChannels];
      const port=info.roomDevice||'';
      text('port',count===2?port:[port,actual].filter(Boolean).join(' · '));
      find('port').title=find('port').textContent;
      show('alignment',!!count&&count!==2&&count!==info.roomChannels);
      text('alignment',t('To use these settings, set Kodi PCM channels to {layout}.').replace('{layout}',count===8?'7.1':'5.1'));
    }
    return n=>{
      alignment();
      if(layout!==n){
        layout=n;wanted=n;
      }
      if(changed){
        if(wanted!==count)result.textContent=t('Discard or apply the changes to the previous layout.');
        lock();return;
      }
      if(!busy&&(!data||count!==wanted))exchange(wanted);
    };
  }
  async function poll(token){
    if(token!==epoch||!open||document.hidden)return;
    try{
      if(!info||performance.now()>=nextStatus){
        const s=await api('omniStatus');
        if(token!==epoch)return;
        if(info?.serial!==s.serial||info?.active!==s.active)clearScope();
        info=s;refreshLabels();nextStatus=performance.now()+900;
      }
      if(page===1||page===3){
        const next=await api('omniLevels');
        if(token!==epoch)return;
        if(next.serial===info.serial&&next.active===info.active&&(info.generation==null||next.generation===info.generation))updateLevels(next);
        else{nextStatus=0;clearScope();draw();}
      }
      show('error',false);
    }catch{
      if(token!==epoch)return;
      clearScope();info=null;draw();text('error',t('Waiting for Kodi…'));show('error',true);
      show('tracker',false);
      root.querySelectorAll('[data-omovie],[data-odefault],#audio-save').forEach(b=>b.disabled=true);
    }
    if(token===epoch&&open)timer=setTimeout(()=>poll(token),page===1?80:page===3?300:900);
  }
  root.addEventListener('click',async e=>{
    const button=e.target.closest('button');
    if(!button||button.disabled)return;
    const {otab,oview,omovie,odefault}=button.dataset;
    if(otab!==undefined){setPage(Number(otab));return;}

    if(oview!==undefined){
      if(Number(oview)<3)mode=Number(oview);else energy=oview==='3';
      selectView();draw();return;
    }
    const layer=button.dataset.layer;
    if(layer==='more'){
      find('options').showModal();return;
    }
    if(Object.hasOwn(opts,layer)){
      opts[layer]=!opts[layer];button.setAttribute('aria-pressed',opts[layer]);draw();return;
    }
    if(button===find('reset')){tilt=27;yaw=-24;mode=0;selectView();draw();return;}
    if(!info||pending||info.busy)return;
    if(button===find('recenter')&&info.tracking===2){
      const {serial,generation}=info;
      pending=true;refreshLabels();
      try{
        await api('omniRecenter',{serial,generation});
        if(open&&info?.serial===serial&&info?.generation===generation){
          recenteredUntil=performance.now()+2400;
          text('pose',t('Head tracking recentered.'));
        }
      }catch{if(open)notice(t('Could not recenter. Check the tracker and try again.'),true);}
      finally{pending=false;resume();}
      return;
    }
    if(button===find('report')){
      const url=URL.createObjectURL(new Blob([JSON.stringify({status:info,frame},null,2)],{type:'application/json'}));
      const link=document.createElement('a');link.download='CB1-Omniphony.json';link.href=url;link.click();setTimeout(()=>URL.revokeObjectURL(url),2000);
    }
    if(omovie===undefined&&odefault===undefined&&button!==find('save'))return;
    const params=omovie===undefined?{scope:'default',expected:info.default,mode:Number(odefault??info.active)}:
      {scope:'movie',serial:info.serial,mode:Number(omovie)};
    pending=true;refreshLabels();
    try{await api('omniSet',params);}
    catch{notice(t('Could not apply the audio renderer.'),true);}
    finally{pending=false;nextStatus=0;if(open){clearTimeout(timer);poll(++epoch);}}
  });
  const resume=()=>{if(open){clearTimeout(timer);++epoch;if(!document.hidden){nextStatus=0;poll(epoch);}}};
  document.addEventListener('visibilitychange',resume);
  window.addEventListener('resize',draw);
  return {show(on){
    open=on;++epoch;clearTimeout(timer);clearScope();info=null;nextStatus=0;
    if(on)build();
    else{
      find('options')?.close();
      window.CB1Correction?.dispose();
      root.replaceChildren();
    }
  },translate(){if(open){clearScope();build();}}};
};
