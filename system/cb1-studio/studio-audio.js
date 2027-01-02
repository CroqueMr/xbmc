/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';

// An observer of Kodi playback. No browser audio stream or secondary media clock.
window.CB1Audio = function mountAudio(root, api, translate, notice, settings) {
  const t=key=>document.documentElement.lang.startsWith('fr-')&&Object.hasOwn(omniFrench,key)?
    omniFrench[key]:translate(key);
  const modes=['Kodi','Omniphony · Speakers','Omniphony · Headphones','Omniphony Monitor'];
  const shortModes=['Kodi','Speakers','Headphones','Monitor'];
  const modeHelp=['Use Kodi audio settings','Play through your sound system',
    'Listen in binaural stereo','Analyse without changing playback'];
  const outputLabels={
    'audiooutput.audiodevice':'Device','audiooutput.channels':'PCM channels',
    'audiooutput.passthrough':'Allow passthrough','audiooutput.passthroughdevice':'Passthrough output device',
    'audiooutput.ac3passthrough':'Dolby Digital','audiooutput.eac3passthrough':'Dolby Digital Plus',
    'audiooutput.truehdpassthrough':'Dolby TrueHD','audiooutput.dtspassthrough':'DTS','audiooutput.dtshdpassthrough':'DTS-HD'
  };
  const monitorHint='Visualisation and analysis only. Kodi handles the audio.';
  const tabs=['Audio rendering','3D scene','Room correction','Diagnostics','Gain and dynamics'];
  const colours=["#69caff","#d4afff","#ffbe71","#69f4bd","#fa908d","#f1d371","#60dfeb","#99a8ff"];
  const find=id=>root.querySelector('#audio-'+id);
  const text=(id,value)=>{const node=find(id);if(node && node.textContent!==String(value))node.textContent=value;};
  const show=(id,on)=>find(id).hidden=!on;
  const esc=s=>String(s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
  const tr=s=>esc(t(s));
  const buttons=(id,names)=>names.map((name,i)=>'<button data-'+id+'="'+i+'">'+tr(name)+'</button>').join('');
  const db=v=>v>0.00001?(20*Math.log10(v)).toFixed(1):'−∞';
  const fill=(v,range=60)=>Math.max(0,Math.min(100,(range+20*Math.log10(Math.max(.001,v)))*100/range));
  const fmt=v=>v>0?Number(v).toLocaleString(document.documentElement.lang):'—';
  let open=false, page=0, epoch=0, timer=0, info=null, frame=null, pending=false, record=[], nextStatus=0;
  let musicDefault=false;
  let gainHistory=[];
  let poseKey='',hadPose=false,recenteredUntil=0;
  let yaw=-24, tilt=27, mode=0, energy=false, lastKey='';
  let zoom=1, offsetX=0, offsetY=0;
  let syncLayout, syncOutput;
  const speakerPos = [
    ['L',-1.99,2.95,1.08],['C',0,3.04,.93],['R',1.99,2.95,1.08],['LFE',2.52,2.77,.27],
    ['SL',-2.67,-.62,1.15],['SR',2.67,-.62,1.15],['BL',-1.93,-2.97,1.12],['BR',1.93,-2.97,1.12],
  ];
  const speakerOrder = ['L','R','C','LFE','SL','SR','BL','BR','RC','FWL','FWR','TFL','TFR','TSL','TSR','TBL','TBR'];
  const cabinetTypes={tower:'Floorstanding',bookshelf:'Bookshelf',satellite:'Satellite',horizontal:'Horizontal',subwoofer:'Subwoofer'};
  const overhead=id=>/^T[FSB][LR]$/.test(id);
  const defaultModel=id=>id==='L'||id==='R'?'tower':id==='C'?'horizontal':id==='LFE'?'subwoofer':overhead(id)?'satellite':'bookshelf';
  const roomBounds = room => room ? [room.size[0]/2,room.size[1]/2,room.size[2]] : [2.9,3.3,2.95];
  const channelNames={FL:'Front left',FR:'Front right',C:'Centre',LFE:'Subwoofer',SL:'Surround left',
     SR:'Surround right',BL:'Rear left',BR:'Rear right'};
  const speakerKey=k=>({FL:'L',FR:'R'})[k]||k;
  const icon = key=>`<svg class="om-icon" aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor"
    stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"><path d="${{
      0:'M6 4l13 8L6 20z',1:'M5 2h14v20H5z M12 6v.1 M16 14a4 4 0 1 1-8 0 4 4 0 0 1 8 0',
      2:'M3 16v-5a9 9 0 1 1 18 0v5M3 13h5v8H5a2 2 0 0 1-2-2z M21 13h-5v8h3a2 2 0 0 0 2-2z',
      3:'M2 12h4l3-7 4 14 3-7h6',
      cube:'M2 7l10-5 10 5v10l-10 5-10-5z M2 7l10 5 10-5M12 12v10',
      heat:'M12 2C11 9 4 10 4 15a8 7 0 0 0 16 0c0-3-1-5-3-7l-2 3z',
      trail:'M2 14q4-11 9 0t9-8m-3 3 3-3 2 3', reset:'M4 10A8.3 8.3 0 1 1 6 18M4 5v5h5',
      wave:'M2 10v4m5-9v14m5-17v20m5-15v10m5-7v4', source:'M3 4h18v16H3z M6 4v16 M18 4v16 M3 9h3 M3 15h3 M18 9h3 M18 15h3',
      next:'M5 12h14m-6-6 6 6-6 6',
      hdmi:'M4 6h16l2 3v7h-3l-2 2H7l-2-2H2V9zm3 4v2m3-2v2m4-2v2m3-2v2',
      info:'M21 12a9 9 0 1 1-18 0 9 9 0 0 1 18 0zM12 11v5m0-9v.25'
    }[key]}"${key===0?' fill="currentColor"':''}/></svg>`;
  const routeButtons=scope=>`<div class="om-modes" id="audio-${scope}" role="group" aria-labelledby="audio-scope" hidden>${[0,3,2,1].map(i=>
    `<button data-${scope}="${i}" title="${tr(i===3?monitorHint:modeHelp[i])}" aria-label="${tr(modes[i])}">
       ${icon(i)}<span><b>${tr(shortModes[i])}<em hidden>${tr('Default')}</em></b><small>${tr(modeHelp[i])}</small></span>
     </button>`).join('')}</div>`;
  function stat(id,label){return '<div><dt>'+tr(label)+'</dt><dd id="audio-'+id+'">—</dd></div>';}
  function build(){
    const facts=(fields)=>fields.map(([id,label])=>stat(id,label)).join('');
    root.innerHTML=`
      <header class="om-title"><h1><svg aria-hidden="true" viewBox="0 0 48 48"><use href="#omni-symbol"/></svg>Omniphony</h1>
        <div id="audio-route" hidden></div></header>
      <div class="om-tabs">${[0,4,1,2,3].map(i=>`<button data-otab="${i}" aria-label="${tr(tabs[i])}"><span>${tr(tabs[i])}</span><span class="om-short">${tr(['Rendering','3D scene','Room','Status','Gain'][i])}</span></button>`).join('')}</div>
      <section id="audio-render">
        <div class="om-choice">
          <div class="om-title"><h2 id="audio-scope"></h2>
            <select id="audio-media" aria-label="${tr('Default audio renderer')}" hidden>
              <option value="movie">${tr('Movies')}</option><option value="music">${tr('Music')}</option>
            </select><button id="audio-save" class="om-main" hidden></button></div>
          ${routeButtons('omovie')}${routeButtons('odefault')}
          <small id="audio-warning" role="status" hidden></small>
        </div>
        <div id="audio-kodi" class="om-split" hidden>
          <div class="om-output">
            <div><div class="om-title"><h2>${tr('Kodi output')}</h2></div><div id="audio-settings"></div></div>
            <details id="audio-formats" open hidden>
              <summary><span>${tr('Passthrough formats')}</span><small id="audio-enabled"></small></summary>
              <div id="audio-codecs"></div>
            </details>
            <p class="om-note">${icon('info')}<span id="audio-why"></span></p>
          </div>
          <div id="audio-monitor" hidden>
            <div class="om-title"><h2 id="audio-mix"></h2><small id="audio-scale"></small></div>
            <div class="om-levels">
              <div id="audio-ticks" aria-hidden="true" hidden>${[0,6,12,18,24,36,48].map(n=>
                `<i style="top:${n/48*100}%"><span>${-n}</span></i>`).join('')}</div>
              <div id="audio-preview"></div>
            </div>
            <div class="om-tools"><span>${icon('cube')}${tr('Active objects')} · <strong id="audio-active"></strong></span>
              <button class="om-tool" id="audio-reference" hidden>${tr('Speaker layout')}</button>
              <button id="audio-open-scene">${tr('Open 3D scene')}${icon('next')}</button></div>
          </div>
        </div>
        <div id="audio-observation" class="om-split" hidden>
          <div><h2 id="audio-observed"></h2>
            <div class="om-gain-stats">${facts([['opeak','Peak'],['ospace','Headroom'],['ocorrection','DialNorm']])}</div>
            <div id="audio-ometers"></div>
          </div>
          <div><div class="om-title"><strong>30 s</strong><small>${tr('Peak')} · RMS</small></div>
            <canvas id="audio-ochart"></canvas>
          </div>
        </div>
        <div id="audio-tuning" hidden></div>
        <div id="audio-tracker" hidden><span id="audio-pose" role="status"></span>
          <button class="om-tool" id="audio-recenter">${tr('Recenter')}</button></div>
        <footer class="om-signal">
          <div>${icon('source')}<span><small>${tr('Source')}</small><strong id="audio-source"></strong></span></div>
          <div>${icon('wave')}<span><small>${tr('Audio renderer')}</small><strong id="audio-renderer"></strong></span></div>
          <div>${icon('hdmi')}<span><small>${tr('Output')}</small><strong id="audio-device"></strong></span></div>
        </footer>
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
          <div class="om-title"><h2 id="audio-scenemix"></h2><small id="audio-format"></small></div>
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
      <dialog id="audio-layout-editor" class="om-dialog" aria-labelledby="audio-layout-title"></dialog>
      <p id="audio-error" role="status" hidden></p>`;
    syncLayout=setupTuning();
    syncOutput=kodiControls();
    monitorLevels(null);
    find('reference').onclick=()=>editRoom();
    find('open-scene').onclick=()=>setPage(1);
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
    const ears=frame?.active===2&&!frame.geometry;
    keys.children[0].hidden=!energy&&ears;
    const layout=ears?t(frame.brir?'BRIR':'Direct'):frame?.geometry?.layout||({2:'2.0',3:'2.1',6:'5.1',8:'7.1'})[frame?.meters?.length];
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
    const pointers=new Map();
    let gesture;
    const distance=(a,b)=>Math.max(1,Math.hypot(a.clientX-b.clientX,a.clientY-b.clientY));
    function startGesture(){
      const [a,b]=pointers.values();
      if(b)gesture={zoom,distance:distance(a,b),x:(a.clientX+b.clientX)/2,y:(a.clientY+b.clientY)/2};
      else if(a)gesture={yaw,tilt,x:a.clientX,y:a.clientY};
    }
    function zoomAt(value,x,y){
      const next=cl(value,.5,3);
      if(next===zoom||!record.length)return;
      const rect=canvas.getBoundingClientRect(), ratio=next/zoom;
      // Keep the focus under the pointer and centre the room again when it fits.
      const limit=Math.max(0,(next-1)/2);
      offsetX=cl(offsetX*ratio+((x-rect.left)/rect.width-.5)*(1-ratio),-limit,limit);
      offsetY=cl(offsetY*ratio+((y-rect.top)/rect.height-.5)*(1-ratio),-limit,limit);
      zoom=next;
      drawRoom();
    }
    canvas.addEventListener('wheel',e=>{
      if(!record.length||!e.deltaY||e.ctrlKey||e.metaKey)return;
      e.preventDefault();
      const unit=e.deltaMode===1?16:e.deltaMode===2?canvas.clientHeight:1;
      zoomAt(zoom*Math.exp(-e.deltaY*unit*.0015),e.clientX,e.clientY);
    },{passive:false});
    canvas.ondblclick=find('reset').onclick=()=>{
      pointers.clear();
      tilt=27;yaw=-24;mode=0;zoom=1;offsetX=offsetY=0;
      selectView();draw();
    };
    canvas.onpointerdown=e=>{
      if(e.button!==0||pointers.size===2)return;
      const [first]=pointers.values();
      if(first&&(e.pointerType!=='touch'||first.pointerType!=='touch'))return;
      canvas.setPointerCapture(e.pointerId);
      pointers.set(e.pointerId,e);
      startGesture();
    };
    canvas.onpointermove=e=>{
      if(!pointers.has(e.pointerId))return;
      pointers.set(e.pointerId,e);
      if(pointers.size===2){
        zoomAt(gesture.zoom*distance(...pointers.values())/gesture.distance,gesture.x,gesture.y);
      }else if(!mode){
        yaw=gesture.yaw+(e.clientX-gesture.x)*.48;
        tilt=cl(gesture.tilt-(e.clientY-gesture.y)*.45,3,88);draw();
      }
    };
    canvas.onlostpointercapture=canvas.onpointercancel=canvas.onpointerup=e=>{
      if(pointers.delete(e.pointerId))startGesture();
    };
  }
  const initial={...opts};
  function setPage(next){
    if(next!==page){gainHistory=[];lastKey='';}
    page=next;select('otab',page);selectView();
    find('render').classList.toggle('om-playback',page===0);
    ['render','scene','correction','diag'].forEach((id,i)=>show(id,i===page||(page===4&&i===0)));
    displayLevels();
    if(info)refreshLabels();
    clearTimeout(timer);
    if(open)timer=setTimeout(()=>poll(++epoch),0);
  }
  root.addEventListener('change',event=>{
    if(event.target.id==='audio-media'&&info&&!info.input){
      musicDefault=event.target.value==='music';
      refreshLabels();
    }
  });
  function caption(){
    if(!info)return t('Waiting for audio');
    if(info.busy)return t('Waiting for audio');
    if(info.reason)return t('Omniphony unavailable · Kodi is handling audio');
    if(!info.input)return t('Nothing playing');
    if(!info.switchable)return t('This playback cannot switch audio renderer.');
    return info.active?t(info.active===info.default?'Default audio renderer':info.music?'Music':'Only for this movie'):t('Kodi is handling audio');
  }
  function kodiControls(){
    const area=find('kodi'),formats=find('formats'),codecs=find('codecs');
    let data, generation=0, writing=false, reading=false, validUntil=0, items=[];
    const render=()=>{
      if(!area.isConnected)return;
      const rows=(data?.groups||[]).flatMap(g=>g.items||[]);
      items=rows.filter(i=>i.visible!==false&&i.id.startsWith('audiooutput.')).map(settings.localise);
      const row=item=>`<label class="om-row"><strong>${tr(outputLabels[item.id]||settings.label(item))}</strong>${settings.control(item)
        .replace('id="setting-','id="audio-setting-').replace('data-setting=', 'data-output=')}</label>`;
      const pass=items.find(i=>i.id==='audiooutput.passthrough')?.value;
      const codec=i=>/\w+passthrough$/.test(i.id);
      const options=items.filter(codec);
      find('settings').innerHTML=items.filter(i=>!codec(i)&&(pass||i.id!=='audiooutput.passthroughdevice'))
        .map(row).join('')||tr('Unavailable');
      formats.hidden=!pass||!options.length;
      text('enabled',t('{on} of {total} enabled').replace('{on}',fmt(options.filter(i=>i.value).length)).replace('{total}',fmt(options.length)));
      codecs.innerHTML=options.map(row).join('');
      currentCodec();
    };
    const currentCodec=()=>{
      const codec=settings.passthrough?.(info);
      const format={TrueHD:'Dolby TrueHD','DTS core':'DTS','DTS-HD MA':'DTS-HD','DTS-HD HRA':'DTS-HD'}[codec]||codec;
      for(const field of codecs.querySelectorAll('[data-output]')){
        const label=field.closest('label').querySelector('strong'),tag=label.querySelector('small');
        if(format&&format===outputLabels[field.dataset.output]){
          if(!tag)label.insertAdjacentHTML('beforeend',`<small>${icon('wave')}${tr('Current track')}</small>`);
        }else tag?.remove();
      }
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
    return async (visible,monitor)=>{
      if(!visible){validUntil=0;return;}
      if(area.classList.contains('om-monitor')!==monitor){
        area.classList.toggle('om-monitor',monitor);
        formats.open=!monitor;
      }
      currentCodec();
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
    const playing=!!info.input;
    const music=playing?!!info.music:musicDefault;
    const a=!playing&&music?{...info,default:info.musicDefault}:info;
    const current=playing?a.active:a.default;
    show('media',!playing&&Number.isInteger(info.musicDefault));
    find('media').value=music?'music':'movie';
    find('media').disabled=pending;
    const output=settings.output(a);
    const fallback=!!(a.busy||a.reason||playing&&!a.switchable);
    text('scope',t(playing?(music?'Music':'For this movie'):'Default audio renderer'));
    const monitor=current===3;
    const musicMeters=music&&playing&&(current===1||current===2);
    root.querySelector('[data-otab="4"]').hidden=music&&current!==3;
    if(page===4&&music&&current!==3){setPage(0);return;}
    text('why',t(monitor?monitorHint:'PCM channels only apply when Kodi decodes the audio.'));
    show('warning',fallback||!playing||page===4);
    text('warning',fallback?caption():!playing?t('Nothing playing'):monitor?t(monitorHint):caption());
    text('route',playing?[a.input,output].filter(Boolean).join('   ›   '):t('Nothing playing'));
    show('route',page!==0);
    show('omovie',playing);show('odefault',!playing);
    select('omovie',playing?a.active:-1);select('odefault',a.default);
    for(const b of root.querySelectorAll('[data-omovie],[data-odefault]')){
      const id=Number(b.dataset.omovie??b.dataset.odefault),isDefault=id===a.default;
      b.disabled=pending||!!a.busy||(b.hasAttribute('data-omovie')&&!a.switchable);
      b.querySelector('em').hidden=!isDefault;
      b.setAttribute('aria-label',t(modes[id])+(isDefault?' · '+t('Default'):''));
    }
    const saved=a.active===a.default&&a.active===a.requested;
    show('save',playing&&page===0&&!saved&&a.active===a.requested);
    text('save',t('Set {mode} as default').replace('{mode}',t(shortModes[current])));
    find('save').disabled=pending||!!a.busy;
    for(const id of ['source','codec','track'])text(id,a.input||'—');
    for(const id of ['device','stream'])text(id,output||'—');
    for(const id of ['renderer','actual'])text(id,playing?t(modes[monitor?0:a.active]):'—');
    const footer=find('render').querySelector('.om-signal');
    if(footer.dataset.mode!==String(current)){
      footer.dataset.mode=current;
      const custom=current===1||current===2;
      footer.children[1].firstChild.outerHTML=icon(custom?current:'wave');
      footer.children[2].firstChild.outerHTML=icon(current===2?2:'hdmi');
    }
    text('sink',playing?[t(modes[a.active]),output].filter(Boolean).join(' · '):'—');
    text('fx',a.active===1?t(a.room?'On':'Off'):'—');
    if(playing&&music){
      const hz=rate=>rate?Number((rate/1000).toFixed(2))+' kHz':'';
      text('source',[a.input,a.sourceBits>0&&a.sourceBits+'-bit',hz(a.sourceRate)].filter(Boolean).join(' · '));
      text('device',[a.output,hz(a.sinkRate)].filter(Boolean).join(' · '));
      text('why',a.active===1?t('Room correction')+' · '+t(a.room?'Active':'Inactive'):caption());
    }
    const edit=!music&&(page===0||page===4)&&(current===1||current===2);
    find('render').querySelector('.om-choice').hidden=page===4&&edit;
    show('observation',page===4&&monitor);
    show('kodi',!edit&&page===0);
    show('tuning',edit);
    show('monitor',(monitor||musicMeters)&&page===0);
    show('reference',monitor&&(!playing||a.passthrough===true));
    const editor=find('layout-editor');
    if(editor.open&&!editor.available())editor.close();
    syncOutput(page===0&&!edit,monitor||musicMeters);
    if(edit){
      const route=playing&&[6,8,20].includes(a.route)?a.route:a.stereo?20:a.roomChannels===8?8:6;
      syncLayout(current===2?2:route);
    }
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
    text('reason',monitor?t(monitorHint):caption());
    window.CB1Correction?.update?.(a,page===2);
  }
  function updateLevels(next){
    const key=[next.serial,next.generation,next.active].join('/');
    if(lastKey!==key||Number(next.seq)<Number(frame?.seq))clearScope();
    lastKey=key;
    if (frame && next.seq === frame.seq) {
      // The sensor can time out while the audio clock is paused.
      if (next.headTracked !== frame.headTracked) {
        frame.headTracked = next.headTracked;
        frame.head = next.head;
        draw();
      }
      return;
    }
    const valid=next.active&&next.rate&&Number(next.seq)>0;
    if(liveMonitor()){
      frame=next;
      monitorLevels(valid&&next.meters.length?next:null);
      return;
    }
    if(next.active===2&&(next.brir||!next.virtualSpeakers))next.geometry=null;
    const index=name=>next.geometry?speakerOrder.indexOf(name):speakerPos.findIndex(s=>s[0]===name);
    if(next.geometry||page!==0)next.meters.sort((a,b)=>index(a.channel)-index(b.channel));
    if(page===4&&valid){
      const time=performance.now(),mix=next.mix?.length===3;
      const meters=mix?[{channel:'L',peak:next.mix[0]},{channel:'R',peak:next.mix[1]}]:next.meters;
      if(gainHistory.at(-1)?.mix!==mix)gainHistory=[];
      gainHistory.push({time,mix,meters,peak:Math.max(0,...meters.map(m=>m.peak)),rms:mix?next.mix[2]:next.rms});
      while(time-gainHistory[0].time>30000||gainHistory.length>360)gainHistory.shift();
    }else if(!valid)gainHistory=[];
    frame=next;
    if(valid){
      const time=performance.now();
      const last=record.at(-1);
      const points=new Map();
      const [rx,ry,rz]=roomBounds(next.geometry);
      for(const o of next.objects){
        if(!o.active)continue;
        const x=cl(o.x,-1,1),y=cl(o.y,-1,1),z=cl(o.z,-1,1);
        points.set(o.index,[rx*x,ry*y,1.12+z*(z>0?rz-1.12:1.12),o.peak]);
      }
      record.push({time,peak:Math.max(0,...next.meters.map(x=>x.peak)),rms:next.rms,
        points,meters:next.meters,continuous:last&&time-last.time<=350});
      while(record.length&&time-record[0].time>5000)record.shift();
    }else record=[];
    displayLevels();
  }
  function monitorLevels(sample){
    const channels=sample?.meters||[];
    const layout=sample?.geometry?.layout || {2:'2.0',6:'5.1',8:'7.1'}[channels.length];
    text('mix',t(sample?(sample.referenceMix?'Reference mix':'PCM output'):'Omniphony Monitor'));
    text('scale',sample?[layout,t('Peak')+' · dBFS'].filter(Boolean).join(' · '):'');
    text('active',sample?fmt(sample.audible):'—');
    show('ticks',!!sample);
    meters('preview',channels,sample?'':'Waiting for audio');
  }
  function displayLevels(){
    const valid=record.length>0;
    const rate=valid?fmt(frame.rate/1000)+' kHz':'—';
    const delay=valid&&frame.active!==3?(1000*frame.latency/frame.rate).toFixed(2)+' ms':'—';
    const n=valid?frame.meters.length:0;
    const layout=frame?.referenceMix&&frame.geometry?frame.geometry.layout:n===2?'2.0':n===3?'2.1':n===6?'5.1':n===8?'7.1':n?String(n):'';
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
    const mix=frame?.referenceMix?'Reference mix':'PCM output';
    text('scenemix',frame?.active===3&&!valid?'Omniphony Monitor':t(mix));
    if(page===4&&info?.active===3){
      const gain=frame?.gain;
      text('observed',valid?t(mix):t('Waiting for audio'));
      text('opeak',valid?db(peak)+' dBFS':'—');
      text('ospace',valid&&peak>0?(-20*Math.log10(peak)).toFixed(1)+' dB':'—');
      text('ocorrection',valid&&gain&&gain.dialnorm!==-2147483648?gain.correction+' dB':'—');
      meters('ometers',valid?frame.meters:[],'');
    }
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
      node.classList.toggle('om-many',items.length>(id==='objects'?10:8));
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
      const reading=db(v.peak);
      if(row.lastChild.textContent!==reading)row.lastChild.textContent=reading;
      row.style.setProperty('--level',fill(v.peak,id==='preview'?48:60)+'%');
      if(id==='preview')return;
      let hold=v.peak;
      const history=id==='gainmeters'?gainHistory:record;
      for(let j=history.length-1;j>=0&&now-history[j].time<500;j--){
        const r=history[j];
        const value=id==='master'?r.peak:v.channel?r.meters[i]?.peak:r.points.get(v.index)?.[3];
        if(value>hold)hold=value;
        if(!r.continuous)break;
      }
      row.style.setProperty('--hold',fill(hold)+'%');
    });
  }
  function clearScope(){
    frame=null;record=[];gainHistory=[];lastKey='';
    if(open&&find('objects')){monitorLevels(null);displayLevels();}
  }
  const cl=(n,min,max)=>Math.max(min,Math.min(max,n));
  const hex=(colour,opacity)=>colour+Math.round(cl(opacity,0,1)*255).toString(16).padStart(2,'0');
  function trackedHead() {
    return frame?.active === 2 && (frame.headTracked ?? info?.tracking === 2) &&
      frame.gain?.valid && frame.head?.length === 4 && frame.head.every(Number.isFinite)
      ? frame.head : null;
  }
  function draw(){
    if(!open)return;
    if(page===1)drawRoom();
    if(page===3)drawHistory();
    if(page===4&&info?.active===3)drawHistory('ochart',gainHistory,30000);
    else if(page===4&&find('gainchart'))gainMeters();
    const heading=find('heading');
    if(heading){
      const tracked=trackedHead();
      heading.setAttribute('visibility',tracked?'visible':'hidden');
      if(tracked){
        const [w,x,y,z]=tracked;
        const angles=[Math.atan2(2*(w*z-x*y),1-2*(z*z+x*x)),Math.asin(cl(2*(w*x+y*z),-1,1)),
          Math.atan2(2*(w*y-x*z),1-2*(x*x+y*y))].map(v=>Math.round(v*180/Math.PI));
        heading.setAttribute('transform','rotate('+angles[0]+')');
        text('orientation',angles.map(n=>n+'°').join(' · '));
      }else text('orientation','—');
    }
  }
  function gainMeters(){
    const sample=gainHistory.at(-1),g=frame?.gain;
    const valid=!!(sample&&g?.valid);
    const signed=v=>(v>0?'+':'')+v.toFixed(1)+' dB';
    text('gpeak',sample?db(sample.peak)+' dBFS':'—');
    text('gspace',sample?.peak>0?signed(-20*Math.log10(sample.peak)):'—');
    text('geffective',valid?signed(g.effective):'—');
    text('greduction',valid?signed(Math.min(0,g.effective-g.master)):'—');
    text('gclips',valid?[g.clips,g.clipChannel].filter(v=>v!==''&&v!=null).join(' · '):'—');
    text('gcorrection',valid&&g.dialnorm!==-2147483648?signed(g.correction):'—');
    text('gsource',valid&&g.dialnorm!==-2147483648?g.dialnorm+' dBFS':'—');
    text('gstate',sample?'● '+t('Live'):'—');
    text('speaker-title',sample?.mix?'PCM 2.0':t('Renderer PCM'));
    meters('gainmeters',sample?.meters||[],'');
    drawHistory('gainchart',gainHistory,30000);
  }
  function drawHistory(id='history',samples=record,span=5000){
    const histo=surface(id);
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
      for(const b of samples){
        const x=W-2-(W-30)*(samples.at(-1).time-b.time)/span;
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
  function drawRoom(editor) {
    const surfaceData = surface(editor ? 'room-preview' : 'room');
    if (!surfaceData || (!editor && !record.length)) return;
    const view = editor ? editor.view : mode;
    const mag = editor ? 1 : zoom;
    const options = editor ? {room:true,grid:true,depth:true,labels:true} : opts;
    const geometry = editor ? editor.room : frame.geometry;
    const {
      w,
      h,
      c: g
    } = surfaceData, pi = Math.PI, rad = pi / 180;
    const palette = getComputedStyle(root);
    const accent = palette.getPropertyValue('--hi').trim();
    const top = view === 1,
      front = view === 2;
    const a = view ? 0 : (editor ? -24 : yaw) * rad,
      b = top ? pi / 2 : front ? 0 : (editor ? 29 : tilt) * rad;
    const ca = Math.cos(a),
      sa = Math.sin(a),
      cb = Math.cos(b),
      sb = Math.sin(b);
    const [rx,ry,rz] = roomBounds(geometry);
    const distance = Math.max(18, 3.5*Math.hypot(rx,ry,rz));
    const current = editor ? {points:new Map()} : record.at(-1),
      headphones = editor ? editor.phones : frame.active === 2;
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
        Z = z - rz / 2,
        dep = cb * Y - sb * Z,
        f = top || front ? 1 : 1 / (1 + dep / distance);
      return [X * f, (-Y * sb - Z * cb) * f, dep]
    }
    let corners = [
        [-rx, ry, 0],
        [rx, ry, 0],
        [rx, -ry, 0],
        [-rx, -ry, 0]
      ],
      vertices = corners.concat(corners.map(([x, y]) => [x, y, rz])),
      prj = vertices.map(q => coords(...q)),
      xs = prj.map(q => q[0]),
      ys = prj.map(q => q[1]);
    let xmin = Math.min(...xs),
      xmax = Math.max(...xs),
      ymin = Math.min(...ys),
      ymax = Math.max(...ys);
    const unit = cl(Math.min(w / 680, (h - 10) / 432), .62, 1.32),
      U = unit * mag,
      margin = editor ? 32 : 16 * unit,
      scale = mag * Math.min((w - 2 * margin) / (xmax - xmin), (h - 2 * margin) / (ymax - ymin));
    let P = (x, y, z) => {
      let [u, v, d] = coords(x, y, z);
      return [(u - (xmax + xmin) / 2) * scale + w * (.5 + (editor ? 0 : offsetX)),
        (v - (ymax + ymin) / 2) * scale + h * (.5 + (editor ? 0 : offsetY)), d]
    };
    const q = vertices.map(v => P(...v)),
      line = (p1, p2, co, l = 1, d = []) => path([p1, p2], null, co, l, d);
    let layer = g.createLinearGradient(0, 0, w, h);
    layer.addColorStop(0, '#46899a20');
    layer.addColorStop(.35, '#47799c32');
    layer.addColorStop(1, '#153e5442');
    // An edge touching a camera-facing wall is in front of everything inside the room.
    const eyeX=sa*cb*distance, eyeY=-ca*cb*distance;
    const facing=front?[false,false,true,false]:[eyeY>ry,eyeX>rx,eyeY< -ry,eyeX< -rx];
    const above=!front&&sb*distance>rz/2;
    function edges(near){
      if(!options.room||top)return;
      for(let i=0;i<4;i++){
        const j=(i+1)%4;
        if(facing[i]===near)line(q[i],q[j],'#7db8d494');
        if((facing[i]||above)===near)line(q[i+4],q[j+4],'#94cbe570',1.1);
        if((facing[i]||facing[(i+3)%4])===near)line(q[i],q[i+4],'#94cbe547');
      }
    }
    if (options.room) {
      if(!top&&!front)for(let i=0;i<4;i++){
        const j=(i+1)%4;
        if(!facing[i])path([q[i],q[j],q[j+4],q[i+4]],'#528ab019');
      }
      path(q.slice(0,4),layer,top?'#7db8d494':null);
      edges(false);
    }
    if (options.grid && !front) {
      for (let i = 1; i < 12; i++) {
        let x = -rx + i * (2*rx) / 12,
          y = -ry + i * (2*ry) / 12,
          co = i === 6 ? '#97c3d971' : '#98c2e32d';
        line(P(x, -ry, 0), P(x, ry, 0), co, .8);
        line(P(-rx, y, 0), P(rx, y, 0), co, .8)
      }
      for (let r of [1, 2]) if (r <= Math.min(rx, ry)) path(Array.from({
        length: 97
      }, (_, i) => P(r * Math.cos(i * pi / 48), r * Math.sin(i * pi / 48), .01)), null, '#b3d5fc63', .95, [3,
        5
      ])
    }
    if (!top) {
      if (options.grid)
        for (let z of [1, 2]) {
          line(P(-rx, ca<0?-ry:ry, z), P(rx, ca<0?-ry:ry, z), '#89caff2d', 1, [4, 5]);
          line(P(sa < 0 ? rx : -rx, -ry, z), P(sa < 0 ? rx : -rx, ry, z), '#89caff27', 1, [4, 5])
        }
    }
    if (options.room) {
      const sw = Math.min(1.65,rx*.8), sy = ry-.025, sz = Math.min(2.43,rz-.1);
      const scr = [P(-sw, sy, .95), P(sw, sy, .95), P(sw, sy, sz), P(-sw, sy, sz)];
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
    const label = (title, [x, y], dx, dy, size, colour) => {
      if (!options.labels || x < 0 || x > w || y < 0 || y > h) return;
      const drawLabel = () => {
        g.font = '600 ' + size + 'px system-ui';
        const width = g.measureText(title).width + 11,
          height = size + 7;
        const side=width/2+21;
        const offsets=editor?[[0,dy],[0,-dy],[-side,0],[side,0],[0,dy+height],
          [0,-dy-height],[-side,dy],[side,dy],[-side,-dy],[side,-dy]] :
          [0,height,-height,2*height,-2*height].map(delta=>[dx,dy+delta]);
        if (editor && top) {
          const lateral = x - w / 2;
          if (Math.abs(lateral) > rx * scale * .75 || Math.abs(y - h / 2) < dy)
            offsets.unshift([Math.sign(lateral) * (width / 2 + 12), 0]);
        }
        for (const [ox,oy] of offsets) {
          const px = cl(x + ox, width / 2 + 1, w - width / 2 - 1);
          const py = y + oy;
          if (py < height / 2 || py > h - height / 2) continue;
          if (occupied.some(r => Math.abs(r.x - px) < (width + r.width) / 2 + 1 && Math.abs(r.y - py) <
              (height + r.height) / 2 + 1)) continue;
          occupied.push({
            x: px,
            y: py,
            width, height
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
      };
      if (editor?.selected === title) pendingLabels.unshift(drawLabel);
      else pendingLabels.push(drawLabel);
    };

    if(editor)editor.handles=[];
    function cabinet(info,amp) {
     const [id,x,y,z]=info,pp=P(x,y,z),down=overhead(id);
     const kind=editor?.models[id]||geometry?.models?.[id]||defaultModel(id);
     const tower=kind==='tower',center=kind==='horizontal',sub=kind==='subwoofer',small=kind==='satellite';
     const wide=tower ? .156:center ? .388:sub ? .197:small ? .085:.124;
     const deep=tower ? .167:center ? .147:sub ? .18:wide;
     const high=tower ? .56:center ? .145:sub ? .235:small ? .104:.20;
     const rotation=Math.atan2(-x,-y);
     const pitch=small||down?Math.atan2(1.12-z,Math.hypot(x,y)):0;
     const cp=Math.cos(pitch),sp=Math.sin(pitch),cs=Math.cos(rotation),sn=Math.sin(rotation);
     const extent=cp*high+Math.abs(sp)*deep;
     const mid=cl(tower&&!down?Math.max(.62,z-.5):z,extent,rz-extent);
     const tr=(a,b,h)=>{
       const forward=b*cp-h*sp;
       return P(x+a*cs+forward*sn,y-a*sn+forward*cs,mid+b*sp+h*cp);
     };
     const section=(w,d,h)=>[tr(-w,-d,h),tr(-w,d,h),tr(w,d,h),tr(w,-d,h)];
     const lens=(cx,cz,r,fill,col,l=.9)=>path(Array.from({length:41},(_,k)=>tr(cx+r*Math.cos(k*pi/20),deep+.002,cz+r*Math.sin(k*pi/20))),fill,col,l);
     if(options.depth&&!top&&!front&&(down||!tower&&!sub))line(P(x,y,down?rz:0),pp,'#8bbde95c',.8,[2,3]);
     if(amp>.00001)glow(pp,(sub?25:20)*U,'#93bedb',.14+.2*cl(amp,0,1));

     if(!down&&tower)path(section(wide+.024,deep+.014,-high),'#26425c','#6a92b1',.76);
     if(!down&&center){line(P(x,y,.04),P(x,y,mid-high),'#6783a3',4.4);path(section(.195,.143,.025-mid),'#233b52','#90b3d2',.95)}
     const vv=section(wide,deep,-high).concat(section(wide,deep,high));
     const panels=[[0,1,5,4],[1,2,6,5],[2,3,7,6],[3,0,4,7],[4,5,6,7],[0,1,2,3]].map((ii,n)=>({n,points:ii.map(i=>vv[i])})).sort((a,b)=>b.points.reduce((m,p)=>m+p[2],0)-a.points.reduce((m,p)=>m+p[2],0));
     for(const f of panels){
     let c=['#2a445f','#1c324b','#355677','#395777','#7899b8','#192737'][f.n];
     path(f.points,c,'#9bbbd8',.85);
     if(f.n!==1)continue;
     const drivers=tower?[[0,.35,.041],[0,.02,.092],[0,-.31,.092]]:
       center?[[-.235,0,.084],[0,0,.036],[.235,0,.084]]:
       sub?[[0,0,.152]]:small?[[0,0,.054]]:[[0,.1,.036],[0,-.05,.081]];
     for(let [cx,cz,r] of drivers){
     lens(cx,cz,r,r<.05?'#b8d5f1':'#102035','#afd0ee',r<.05 ? .4:1.15);
     }

     }
     const selected=editor?.selected===id;
     const centerPoint=P(x,y,mid);
     if(editor){
       const left=Math.min(...vv.map(p=>p[0])), right=Math.max(...vv.map(p=>p[0]));
       const upper=Math.min(...vv.map(p=>p[1])), lower=Math.max(...vv.map(p=>p[1]));
       editor.handles.push({id,pp,left,right,upper,lower});
       occupied.push({x:(left+right)/2,y:(upper+lower)/2,width:right-left,height:lower-upper});
       if(selected)dot(centerPoint,Math.max(17,(lower-upper)/2+4),hex(accent,.13),accent,1.6);
     }
     label(id,centerPoint,0,24*mag,editor?12:cl(U*11,10,13),selected?accent:'#accfec');
    }
    const head = P(0, 0, 1.12);
    function hear() {
      const tracked = editor ? null : trackedHead();
      let pos = P(0, 0, 0);
      line(pos, head, hex(accent, .48), 1, [2, 3]);
      let ring = Array.from({
        length: 65
      }, (_, i) => P(.42 * Math.cos(i * pi / 32), .42 * Math.sin(i * pi / 32), 0));
      path(ring, hex(accent, .045), hex(accent, .51), 1);
      // Like Kodi, invert the renderer's world-to-head rotation before projecting it.
      const [w, x, y, z] = tracked || [1, 0, 0, 0];
      const right = [1 - 2*(y*y + z*z), 2*(x*y - w*z), 2*(x*z + w*y)];
      const forward = [2*(x*y + w*z), 1 - 2*(x*x + z*z), 2*(y*z - w*x)];
      const up = [2*(x*z - w*y), 2*(y*z + w*x), 1 - 2*(x*x + y*y)];
      const orient = (r, f, u) => P(...right.map((v, i) =>
        r*v + f*forward[i] + u*up[i] + (i === 2 ? 1.12 : 0)));
      const ink = '#102036', pale = '#c6deef', mint = '#7decda';
      if (tracked) {
        const aim = orient(0, 1, 0);
        const dx = aim[0] - head[0], dy = aim[1] - head[1];
        const length = Math.hypot(dx, dy);
        if (length > .01) {
          const reach = cl(length / U, 37, 52);
          const tip = (r, f) => [head[0] + U*(f*dx - r*dy)/length,
            head[1] + U*(f*dy + r*dx)/length];
          path([head, tip(-6, reach-4), tip(6, reach-4)], hex(mint, .23));
          path([tip(-6, reach-4), tip(0, reach+6), tip(6, reach-4), tip(0, reach-2)], mint);
        }
      }

      g.save();
      g.translate(head[0], head[1]);
      g.scale(U, U);
      // The torso is fixed while the ears and the band follow the listener.
      const body = new Path2D('M-6 2H6V12Q6 14 15 15Q24 16 26 22Q28 26 22 28C6 34 -12 35 -24 32Q-29 31 -26 26Q-23 20 -13 18Q-6 16 -6 13Z');
      g.fillStyle = pale;
      g.fill(body);
      g.strokeStyle = ink;
      g.lineWidth = 2;
      g.stroke(body);
      path([[-6, 7], [6, 7], [6, 12], [-6, 15]], '#88abc9');
      const project = (r, u) => {
        const [px, py, depth] = orient(r, 0, u);
        const k = 69.12 / scale;
        return [(px-head[0])*k, (py-head[1])*k, depth];
      };
      const ear = side => {
        if (!headphones) return;
        const p = project(side * .20, 0);
        g.beginPath();
        g.ellipse(p[0], p[1], 4, 7, 0, 0, 2*pi);
        g.fillStyle = mint;
        g.fill();
        g.lineWidth = 2;
        g.strokeStyle = ink;
        g.stroke();
      };
      const near = project(.20, 0)[2] < head[2] ? 1 : -1;
      ear(-near);
      dot([0,-6], 14, '#507493', ink, 2);
      path([[-13,-5], [-8,-8], [1,-9], [9,-8], [14,-5], [12,2], [7,8], [-6,8], [-12,4]], '#344e67');
      if (headphones) {
        g.beginPath();
        let visible = false;
        for (let i=0; i<=32; i++) {
          const t = i*pi/32;
          const [px, py, depth] = project(near*.22*Math.cos(t), .34*Math.sin(t));
          if (depth < head[2] || py < -17) {
            if (visible) g.lineTo(px, py);
            else g.moveTo(px, py);
            visible = true;
          } else visible = false;
        }
        g.strokeStyle = ink;
        g.lineWidth = 5.6;
        g.stroke();
        g.strokeStyle = pale;
        g.lineWidth = 3;
        g.stroke();
      }
      ear(near);
      g.restore();
    }
    actors.push({
      depth: head[2],
      draw: hear
    });

    const actual = new Map(editor ? [] : frame.meters.map(m => [m.channel, m.peak]));
    const speakers = geometry ? Object.entries(geometry.positions).map(([id,p])=>[id,...p]) : speakerPos;
    for (const spec of speakers) {
      if (!editor && (headphones ? !geometry : !actual.has(spec[0]))) continue;
      actors.push({
        depth: P(...spec.slice(1))[2],
        draw: () => cabinet(spec, headphones ? 0 : actual.get(spec[0]) || 0)
      });
    }
    const dense = current.points.size > 20;
    const duration = options.seconds * 1000;
    // Accumulate in the room's coordinate system so trails stay attached while the camera turns.
    function energySpot(x, y, z, peak, colour, fade) {
      const f = fade * cl((20 * Math.log10(Math.max(.00001, peak)) + 46) / 31, 0, 1);
      if (!f) return;
      const radius = scale * (.48 + f * .42),
        pos = P(x, y, 0);
      g.save();
      g.globalCompositeOperation = 'lighter';
      if (options.volume !== 2) {
        g.save();
        g.translate(pos[0], pos[1]);
        g.scale(1, Math.max(.22, sb));
        glow([0, 0], radius * 1.48, '#177ac4', .16 * f);
        glow([0, 0], radius, '#33e3af', .19 * f);
        glow([0, 0], radius * .52, '#ffb04a', .37 * f);
        g.restore();
      }
      if (options.volume !== 1) glow(P(x, y, z), radius * 1.14, colour, .18 * f);
      g.restore();
    }
    if (!editor && energy) {
      const stride = Math.max(2, Math.ceil(record.length * Math.max(1, current.points.size) / 600));
      for (let j = record.length - 1; j >= 0; j -= stride) {
        const step = record[j],
          fade = 1 - (current.time - step.time) / duration;
        if (fade <= 0) break;
        for (const [id, p] of step.points) energySpot(...p, colours[id % colours.length], fade);
      }
    }
    if (options.object)
      for (const [id, [x, y, z, peak]] of current.points) {
        const p = P(x, y, z),
          foot = P(x, y, .005),
          clr = colours[id % colours.length];
        if (!top && options.depth) {
          line(foot, p, hex(clr, .5), 1, [3, 4]);
          dot(foot, 2.6, hex(clr, .7))
        }
        if (options.trails) {
          let prev = p;
          for (let k = record.length - 2; k >= 0; k--) {
            const step = record[k],
              q = step.points.get(id),
              f = 1 - (current.time - step.time) / duration;
            if (!q || !record[k + 1].continuous || f <= 0) break;
            const next = P(q[0], q[1], q[2]);
            if (Math.hypot(next[0] - prev[0], next[1] - prev[1]) < .4) continue;
            if (options.blur && !dense) line(prev, next, hex(clr, .09 * f), 10 * f * U);
            line(prev, next, hex(clr, .63 * f), (.65 + f * 1.55) * U);
            prev = next;
          }
        }
        actors.push({
          depth: p[2],
          draw() {
            const r = U * cl(11 + .17 * 20 * Math.log10(Math.max(.00001, peak)), 4.4, 11) * (dense ? .78 : 1);

            glow(p, 3.7 * r, clr, .32);
            if (options.style === 1) dot(p, r * 1.8, hex(clr, .13), hex(clr, .85), 1.2);
            else if (options.style === 2) glow(p, 4 * r, clr, .92);
            else if (options.style === 3) dot(p, r, clr);
            else {
              const grad = g.createRadialGradient(p[0] - r * .35, p[1] - r * .34, r * .12, p[0], p[1], r);
              grad.addColorStop(0, '#f2fcff');
              grad.addColorStop(.39, clr);
              grad.addColorStop(1, hex(clr, .61));
              dot(p, r, grad, clr, .85);
            }
            label(String(id).padStart(2, '0'), p, r + 13, -12, cl(U * 12.3, 11, 15), clr);
          }
        });
      }
    actors.sort((x, y) => y.depth - x.depth).forEach(a => a.draw());
    if(editor)occupied.push({x:head[0],y:head[1],width:50*U,height:54*U});
    edges(true);
    pendingLabels.forEach(fn => fn());
    if (editor) {
      // Unproject a drag on the speaker's horizontal plane, or in elevation in front view.
      editor.move = (px,py,z)=>{
        const u=(px-w/2)/scale+(xmax+xmin)/2, v=(py-h/2)/scale+(ymax+ymin)/2;
        if (front) return [u, geometry.positions[editor.selected][1], rz/2-v];
        if (top) return [u,-v,z];
        const Z=z-rz/2, Y=(Z*(v*sb/distance-cb)-v)/(sb+v*cb/distance);
        const X=u*(1+(cb*Y-sb*Z)/distance);
        return [ca*X-sa*Y,sa*X+ca*Y,z];
      };
    }
    if (options.axis) {
      const x = 34,
        y = h - 38;
      for (const [dx, dy, dz, id, col] of [
          [1, 0, 0, 'X', '#fe999a'],
          [0, 1, 0, 'Y', '#71eabc'],
          [0, 0, 1, 'Z', '#8bb7ff']
        ]) {
        const to = coords(dx, dy, rz/2 + dz),
          base = coords(0, 0, rz/2),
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
  const dims={tower:[24,55],horizontal:[60,21],subwoofer:[30,30],bookshelf:[21,30],satellite:[16,18]}
  function box(x,y,kind,scale=1,hot=false){
   const [w,h]=dims[kind], color=hot?'var(--signal)':'var(--mode-ink)';
   const ring=(x,y,r)=>'<circle cx="'+x+'" cy="'+y+'" r="'+r+'"/>',dot=(x,y)=>'<circle cx="'+x+'" cy="'+y+'" r="2.15" stroke="none" fill="'+color+'"/>';
   const front=dot(0,-17)+ring(0,-2.5,6.1)+ring(0,14,6.1);
   const centre=ring(-17,0,5.5)+dot(0,0)+ring(17,0,5.5);
   const face={tower:front,horizontal:centre,subwoofer:ring(0,0,8.7),bookshelf:dot(0,-7)+ring(0,4.4,5.3),satellite:ring(0,0,4.7)}[kind];
   return '<g transform="translate('+x+' '+y+') scale('+scale+')" fill="none" stroke="'+color+'" stroke-width="1.85"><rect x="'+(-w/2)+'" y="'+(-h/2)+'" width="'+w+'" height="'+h+'" rx="5" fill="'+(hot?'var(--mode-on)':'var(--panel)')+'"/>'+face+'</g>'
  }

  const txt=(x,y,n,c='#c7dcf3',size=14,weight=540)=>`<text x="${x}" y="${y}" font-family="Segoe UI" text-anchor="middle" fill="${c}" font-weight="${weight}" font-size="${size}">${n}</text>`;
  const lineart=(d,color="#86bde5",weight=1,dash='')=>`<path d="${d}" fill="none" stroke="${color}" stroke-width="${weight}" stroke-linecap="round" stroke-linejoin="round" ${dash?'stroke-dasharray="'+dash+'"':''}/>`;
  function stereoArt(){
   let body=`<svg viewBox="0 -13 720 253" width="100%" height="auto" style="display:block">`;

   let a=[[52,'SL','bookshelf',186],[175,'L','tower',205],[360,'C','horizontal',225],[545,'R','tower',515],[668,'SR','bookshelf',534]];
   for(let [x,k,type,tar] of a){
     let sc=type==='tower' ? .94:1.10, yy=48;
     body+=box(x,yy,type,sc,k==='C')+txt(x,9,k,k==='C'?'#86f4d8':'#cfeaff',15,630);
     if(k!=='C'){
      const y0=yy+dims[type][1]*sc/2+8;
      let d=`M${x} ${y0} C${x} 131 ${tar} 115 ${tar} 177`;
      body+=lineart(d,'#81a9d2',1.8);
     }
   }
   body+=lineart('M360 65V91M360 91C360 129 225 113 225 177M360 91C360 129 495 113 495 177','#76e5ce',2.6)+`<circle cx="360" cy="91" r="4.3" fill="#9effe1"/>`+txt(409,83,info?.stereoMix?info.centre+' dB':'','#86ead7',15,600);
   for(let [x,name] of [[205,tr('Left')],[515,tr('Right')]]){
   body+=`<g transform="translate(${x} 198)"><rect x="-77" y="-20" width="154" height="40" rx="20" fill="#122d49" stroke="#84c2ff66"/><g stroke="#82f5d6" stroke-width="2.4" stroke-linecap="round">${[4,10,17,8,4].map((h,i)=>`<path d="M${-51+i*4.5} ${-h/2} v${h}"/>`).join('')}</g>${txt(14,6,name,'#e1efff',17,620)}</g>`;
   }
   body+=`<g opacity=".79">${box(360,175,'subwoofer',.82)}${txt(360,213,'LFE','#bdcfe3',13)}</g></svg>`;
   return body
  }
  function spatial(head,layout,selected,controls,room,models){
    const byName=Object.fromEntries(layout.map(ch=>[speakerKey(ch),ch]));
    const ls=Object.keys(byName),key=speakerKey(selected);
    const pos={L:[170,72],C:[340,55],R:[510,72],SL:[96,242],SR:[584,242],BL:[201,351],BR:[479,351],LFE:[600,73]};
    for(const [id,name] of Object.entries(byName)){
      if(room){
        const [x,y]=room.positions[id];
        pos[id]=[340+246*x*2/room.size[0],210-150*y*2/room.size[1]];
        continue;
      }
      const v=controls[name]?.xyz;
      if(v){
        const angle=Math.atan2(v[0],v[1]);
        pos[id]=[340+244*Math.sin(angle),210-147*Math.cos(angle)];
      }
    }
    let view=`<svg viewBox="0 0 680 400" role="group" aria-label="${tr(head?ls.length?'Virtual speakers':'Headphones':'Speaker layout')}"><defs><radialGradient id="audio-halo"><stop stop-color="var(--hi)" stop-opacity=".14"/><stop offset="1" stop-color="var(--hi)" stop-opacity="0"/></radialGradient><linearGradient id="audio-ray" x1="0" x2="0" y1="0" y2="100%"><stop stop-color="var(--hi)" stop-opacity=".21"/><stop offset="1" stop-color="var(--hi)" stop-opacity="0"/></linearGradient></defs>
    <ellipse cx="340" cy="210" rx="305" ry="187" fill="url(#audio-halo)"/><g stroke="var(--scope-grid)" stroke-width="1" fill="none"><ellipse cx="340" cy="210" rx="249" ry="154"/><ellipse cx="340" cy="210" rx="164" ry="105" stroke-dasharray="4 5"/><ellipse cx="340" cy="210" rx="84" ry="57"/><path d="M37 210H643M340 26V384" stroke-dasharray="3 7"/></g>
    <path d="M242 9Q340 3 438 9" stroke="var(--muted)" stroke-width="4" fill="none" stroke-linecap="round"/><text x="340" y="28" fill="var(--muted)" font-size="13" text-anchor="middle">${tr(head?'Front':'Screen')}</text>`;
    if(!head&&ls.includes(key)){let [x,y]=pos[key];view+=`<g transform="translate(${x} ${y}) rotate(${Math.atan2(y-210,x-340)*180/Math.PI+90})"><path d="M0 0 L-42 ${Math.hypot(x-340,y-210)} H42Z" fill="url(#audio-ray)"/></g>`}
    if(head&&!ls.length){
      for(const [x,ear] of [[176,'L'],[504,'R']])
        view+=`<path d="M340 210H${x}" stroke="var(--hi)" opacity=".32"/><circle cx="${x}" cy="210" r="24" fill="var(--panel)" stroke="var(--hi)" stroke-opacity=".65"/><text x="${x}" y="216" text-anchor="middle" fill="var(--text)" font-size="17">${ear}</text>`;
    }
    view+=ls.map(k=>{
      const [x,y]=pos[k],hot=k===key;
      const left=k==='R'||(k!=='L'&&x<340);
      return `<g transform="translate(${x},${y})" aria-pressed="${hot}" class="om-speaker" tabindex="0" role="button" aria-label="${tr(channelNames[byName[k]]||k)}" data-speaker="${k}">${k==='LFE'?'':`<path d="M0 0L${340-x} ${210-y}" stroke="${hot?'var(--hi)':'var(--scope-grid)'}" stroke-opacity="${hot?'.8':'1'}" fill="none" stroke-dasharray="${hot?'4 5':'2 4'}"/>`}${hot?'<circle r="33" fill="var(--hi)" opacity=".10"/><circle r="30" fill="none" stroke="var(--hi)" stroke-opacity=".55"/>':''}${box(0,0,models?.[k]||defaultModel(k),1,hot)}<text x="${(left?-1:1)*((models?.[k]||defaultModel(k))==='horizontal'?43:30)}" y="5" text-anchor="${left?'end':'start'}" fill="var(--text)" font-size="16" font-weight="650">${k}</text></g>`}).join('');
    view+=`<g transform="translate(340 210)">${head?`<path id="audio-heading" d="M0 0L-23 -86Q0 -96 23 -86Z" fill="#76cfff44" visibility="hidden"/>`:''}<circle r="49" fill="var(--panel)" stroke="var(--outline)"/>
    ${head?`<g fill="none" stroke="var(--text)" stroke-width="2.7" stroke-linecap="round" stroke-linejoin="round"><path d="M-25 9V-3a25 25 0 1 1 50 0V9"/><rect x="-25" y="1" width="12" height="21" rx="5"/><rect x="13" y="1" width="12" height="21" rx="5"/></g>`:
    `<g fill="none" stroke="var(--hi)" stroke-width="2.15" stroke-linecap="round" stroke-linejoin="round">
      <path d="M-13 9C-23 10-32 14-32 21Q-32 25-26 26L-11 29Q0 31 11 29L26 26Q32 25 32 21C32 14 23 10 13 9" fill="#638ab841"/>
      <path d="M-15-5C-15-17-10-23 0-23S15-17 15-5C15 5 10 13 0 13S-15 5-15-5Z" fill="#264362"/>
      <path d="M-19-7Q-22-2-18 2M19-7Q22-2 18 2"/>
    </g>`}</g></svg>`;
    return `<div class="om-map">${view}</div>`;
  }
  const fixedRoom = n => ({6:'5.1',8:'7.1'})[n];
  const roundMetres = v => Math.round(v*100)/100;
  const speakerName = id => ({L:'FL',R:'FR'})[id] || id;
  function frontLimit(room,id){
    if(!['3.0','3.1'].includes(room.layout)||!['L','R'].includes(id))return '';
    const [x,y]=room.positions[id], [width,depth]=room.size;
    const label=t(channelNames[speakerName(id)]);
    if(y<=0)return label+' · Y > 0';
    if((id==='L'?-x:x)/width+1e-6>=y/depth)return '';
    return label+' · X '+(id==='L'?'≤ −':'≥ ')+Math.ceil(100*y*width/depth)/100+' m';
  }
  function validRoom(room,presets,count){
    const preset=presets.find(p=>p.layout===room?.layout);
    if(!preset || (count!==2 && count && preset.layout!==fixedRoom(count)))return false;
    const {size,positions}=room;
    const triplet=a=>Array.isArray(a)&&a.length===3&&a.every(Number.isFinite);
    if(!triplet(size)||size.some((v,i)=>v<2||v>(i===2?8:20))||!positions||
        Object.keys(positions).length!==Object.keys(preset.positions).length)return false;
    const others=[[0,0,1.12]];
    for(const id of Object.keys(preset.positions)){
      const p=positions[id];
      if(!triplet(p)||Math.abs(p[0])>size[0]/2||Math.abs(p[1])>size[1]/2||p[2]<0||p[2]>size[2]||
         others.some(q=>Math.hypot(p[0]-q[0],p[1]-q[1],p[2]-q[2])<.1))return false;
      if(frontLimit(room,id))return false;
      others.push(p);
    }
    return true;
  }
  async function editRoom(count=0,tuning=null,accept=null){
    const dialog=find('layout-editor'),monitor=count===0,phones=count===2;
    const fixed=fixedRoom(count);
    const stream=info?.serial;
    const available=()=>dialog.isConnected&&info&&stream===info.serial&&(info.input?info.active:info.default)===(monitor?3:phones?2:1)
      &&(!monitor||!info.input||info.passthrough===true)
      &&(!fixed||!info.input||!info.route||count===info.route);
    if(dialog.open||!available())return;
    const error='Check the settings and reload the current configuration.';
    let response;
    try{response=await api('omniLayouts');}
    catch{if(available())notice(t(error),true);return;}
    if(dialog.open||!available())return;
    const {presets,reference}=response;
    if(!Array.isArray(presets)||!reference){notice(t(error),true);return;}
    const preset=name=>structuredClone(presets.find(p=>p.layout===name));
    const source=monitor?reference:tuning;
    const saved=source.room;
    const editor={view:0,phones,selected:'L',room:structuredClone(saved)||preset(fixed||'7.1')};
    editor.models=structuredClone(source.models||{});
    if(fixed&&!saved){
      for(const [id,p] of Object.entries(editor.room.positions)){
        const xyz=tuning.controls[speakerName(id)]?.xyz;
        if(!xyz)continue;
        for(let i=0;i<3;i++){
          p[i]=roundMetres(xyz[i]+(i===2?1.12:0));
          editor.room.size[i]=Math.max(editor.room.size[i],i===2?p[i]:Math.abs(p[i])*2);
        }
      }
    }
    const numbers=(key,labels)=>labels.map((label,i)=>
      '<label>'+tr(label)+'<input type="number" step="0.01" required inputmode="decimal" data-'+key+'="'+i+'"></label>').join('');
    dialog.innerHTML=`
      <div class="om-title"><h2 id="audio-layout-title">${tr(monitor?'Reference mix':phones?'Virtual speakers':'Speaker layout')}</h2>
        <select id="audio-room-preset" aria-label="${tr('Speaker layout')}" ${fixed?'disabled':''}></select></div>
      <div class="om-room-body">
        <div class="om-room-model">
          <canvas id="audio-room-preview" aria-label="${tr('3D scene')}"></canvas>
          <div class="om-seg">${buttons('projection',['Perspective','Top view','Front view'])}</div>
        </div>
        <div class="om-room-fields">
          <div class="om-footprint">
            <strong>${tr('Virtual room')} · m</strong>
            <div class="om-seg" role="group" aria-label="${tr('Width')} × ${tr('Depth')}">
              <button data-footprint="6,6">6 × 6</button>
              <button data-footprint="5,8">5 × 8</button>
            </div>
          </div>
          <div>${numbers('size',['Width','Depth','Height'])}</div>
          <label>${tr('Speaker')}<select id="audio-room-channel"></select></label>
          <div class="om-cabinets" role="group" aria-labelledby="audio-model-name">
            ${Object.entries(cabinetTypes).map(([id,label])=>`<button data-cabinet="${id}" title="${tr(label)}" aria-label="${tr(label)}"><svg viewBox="-34 -30 68 60" aria-hidden="true">${box(0,0,id)}</svg></button>`).join('')}
          </div>
          <small id="audio-model-name"></small>
          <strong>${tr('Position')} · m</strong>
          <div>${numbers('position',['X','Y','Z'])}</div>
        </div>
      </div>
      <p role="status" id="audio-room-message"></p>
      <div class="om-tools">
        <button id="audio-room-reset" class="om-tool">${tr('Restore defaults')}</button>
        <button id="audio-room-cancel">${tr('Cancel')}</button>
        <button id="audio-room-save" class="om-main">${tr(monitor?'Save':'OK')}</button>
      </div>`;
    const canvas=find('room-preview'),choice=find('room-preset'),channel=find('room-channel');
    const save=find('room-save');
    for(const p of presets)if(!fixed||fixed===p.layout)choice.add(new Option(p.layout,p.layout));
    const models=dialog.querySelectorAll('[data-cabinet]');
    for(const button of models)button.onclick=()=>{
      const id=editor.selected,model=button.dataset.cabinet;
      if(model===defaultModel(id))delete editor.models[id];
      else editor.models[id]=model;
      refresh();
    };
    const sizes=Array.from(dialog.querySelectorAll('[data-size]'));
    const coords=Array.from(dialog.querySelectorAll('[data-position]'));
    const footprints=dialog.querySelectorAll('[data-footprint]');
    const redraw=()=>drawRoom(editor);
    const limits=i=>i===2?[0,editor.room.size[2]]:[-Math.floor(editor.room.size[i]*50+.0001)/100,Math.floor(editor.room.size[i]*50+.0001)/100];
    function refresh(){
      const {room,selected}=editor;
      if(channel.value!==selected)channel.value=selected;
      const model=editor.models[selected]||defaultModel(selected);
      text('model-name',t(cabinetTypes[model]));
      for(const b of models){
        b.hidden=b.dataset.cabinet==='subwoofer'&&selected!=='LFE';
        b.setAttribute('aria-pressed',b.dataset.cabinet===model);
      }
      for(let i=0;i<3;i++){
        const [min,max]=limits(i);
        Object.assign(sizes[i],{min:2,max:i===2?8:20,value:roundMetres(room.size[i])});
        Object.assign(coords[i],{min,max,value:roundMetres(room.positions[selected][i])});
      }
      for(const b of footprints)
        b.setAttribute('aria-pressed',b.dataset.footprint===room.size.slice(0,2).join(','));
      const valid=validRoom(room,presets,count);
      save.disabled=!valid;
      const warning=frontLimit(room,'L')||frontLimit(room,'R')||t('Check the file and speaker layout.');
      text('room-message',valid?t(monitor?monitorHint:'Settings apply when the next audio stream opens.'):warning);
      redraw();
    }
    function load(room){
      editor.room=room;
      for(const id of Object.keys(editor.models))if(!Object.hasOwn(room.positions,id))delete editor.models[id];
      choice.value=room.layout;
      channel.replaceChildren();
      for(const id of speakerOrder){
        if(!Object.hasOwn(room.positions,id))continue;
        const name=channelNames[speakerName(id)];
        channel.add(new Option(name?id+' · '+t(name):id,id));
      }
      editor.selected='L';
      refresh();
    }
    const move=p=>p.map((v,i)=>cl(roundMetres(v),...limits(i)));
    function resize(size){
      const room=editor.room;
      const old=room.size;
      room.size=size;
      for(const [id,[x,y,z]] of Object.entries(room.positions))
        room.positions[id]=move([x*size[0]/old[0],y*size[1]/old[1],z>1.12?1.12+(z-1.12)*(size[2]-1.12)/(old[2]-1.12):z]);
    }
    for(const b of footprints)b.onclick=()=>{
      resize([...b.dataset.footprint.split(',').map(Number),editor.room.size[2]]);
      refresh();
    };
    sizes.forEach((field,i)=>field.onchange=()=>{
      if(Number.isFinite(field.valueAsNumber)){
        const size=editor.room.size.slice();
        size[i]=cl(roundMetres(field.valueAsNumber),2,i===2?8:20);
        resize(size);
      }
      refresh();
    });
    coords.forEach((field,i)=>field.onchange=()=>{
      if(Number.isFinite(field.valueAsNumber))
        editor.room.positions[editor.selected][i]=cl(roundMetres(field.valueAsNumber),...limits(i));
      refresh();
    });
    choice.onchange=()=>{
      const size=editor.room.size;
      editor.room=preset(choice.value);
      resize(size);
      load(editor.room);
    };
    find('room-reset').onclick=()=>{editor.models={};load(preset(choice.value));};
    channel.onchange=()=>{editor.selected=channel.value;refresh();};
    for(const b of dialog.querySelectorAll('[data-projection]'))b.onclick=()=>{
      editor.view=Number(b.dataset.projection);select('projection',editor.view);redraw();
    };
    let drag;
    canvas.onpointerdown=e=>{
      if(!e.isPrimary||e.button!==0)return;
      const dist=h=>Math.hypot(e.offsetX-cl(e.offsetX,h.left,h.right),e.offsetY-cl(e.offsetY,h.upper,h.lower));
      const hit=editor.handles.slice().reverse().sort((a,b)=>dist(a)-dist(b))[0];
      if(!hit||dist(hit)>16)return;
      editor.selected=hit.id;
      drag={x:hit.pp[0]-e.offsetX,y:hit.pp[1]-e.offsetY};
      canvas.setPointerCapture(e.pointerId);
      refresh();
    };
    canvas.onpointermove=e=>{
      if(!drag||!canvas.hasPointerCapture(e.pointerId))return;
      const p=editor.room.positions[editor.selected];
      editor.room.positions[editor.selected]=move(editor.move(e.offsetX+drag.x,e.offsetY+drag.y,p[2]));
      refresh();
    };
    canvas.onlostpointercapture=()=>{drag=null;};
    find('room-cancel').onclick=()=>dialog.close();
    save.onclick=async()=>{
      if(!available()||!validRoom(editor.room,presets,count)){text('room-message',t(error));return;}
      const room=JSON.stringify(editor.room)===original?saved:editor.room;
      const models=Object.keys(editor.models).length?editor.models:undefined;
      if(monitor){
        dialog.inert=true;
        try{
          await api('omniSaveReference',{tuning:{revision:reference.revision,room,models}});
          clearScope();nextStatus=0;
        }catch{text('room-message',t(error));return;}
        finally{dialog.inert=false;}
      }else accept(room,models);
      dialog.close();
    };
    const observer=new ResizeObserver(redraw);
    dialog.available=available;
    dialog.onclose=()=>observer.disconnect();
    if(phones&&!saved&&tuning.controls.reflections){
      const {width,depth,height}=tuning.processing;
      resize([cl(width,2,20),cl(depth,2,20),cl(height,2,8)]);
    }
    const original=JSON.stringify(editor.room);
    dialog.showModal();
    observer.observe(canvas);
    select('projection',editor.view);
    load(editor.room);
  }
  // Only expose controls implemented by the renderer. The file paths for
  // personal SOFA measurements are resolved in Kodi's current profile.
  function setupTuning(){
    const area=find('tuning');
    area.innerHTML=`<div class="om-split">
      <div>
        <div class="om-title"><h2 id="audio-installation"></h2><small id="audio-port"></small>
          <div id="audio-configuration" class="om-seg" role="group" aria-label="${tr('Layout to edit')}">
            <button data-layout="20">2.0</button><button data-layout="6">5.1</button><button data-layout="8">7.1</button>
          </div>
        </div>
        <p id="audio-alignment" hidden></p>
        <div id="audio-subtabs" class="om-seg"></div>
        <div class="om-devices"></div>
        <div class="om-tools">
          <button class="om-tool" id="audio-advanced" aria-expanded="false">${tr('Advanced settings')}</button>
          <button id="audio-measures">${tr('Measurements and filters')}${icon('next')}</button>
          <button class="om-main" id="audio-apply">${tr('Apply to next playback')}</button>
          <button class="om-link" id="audio-discard">${tr('Discard changes')}</button>
        </div>
      </div>
      <div>
        <div class="om-title"><h2 id="audio-speaker-title"></h2><small id="audio-arrangement"></small><button class="om-tool" id="audio-edit-layout" hidden>${tr('Edit')}</button></div>
        <div id="audio-plan"></div>
        <div id="audio-more"></div>
        <div class="om-row" id="audio-selection"><strong id="audio-speaker"></strong><small id="audio-values"></small></div>
      </div>
    </div>
    <p role="status" id="audio-notice"></p>
    <div id="audio-expanded" hidden><div id="audio-extra"></div><div class="om-tools"></div></div>`;
    const more=find('more'),subtabs=find('subtabs');
    let tab=0,rendered='',polar=true,centreBusy=false;
    const toggle=find('advanced'),extras=find('extra'), main=area.querySelector('.om-devices');
    const apply=find('apply'),discard=find('discard'),result=find('notice');
    const tools=find('expanded').querySelector('.om-tools');
    let busy=false,data=null,count=0,changed=false,channel='FL',layout=0,wanted=0;
    let beforeBrir;
    const btn=(label,click)=>{
      const el=document.createElement('button');el.className='om-tool';el.textContent=t(label);
      el.onclick=click;tools.append(el);return el;
    };
    find('edit-layout').onclick=()=>editRoom(count,data.tuning,(room,models)=>{
      data.tuning.models=models;
      if(room){
        data.tuning.room=room;
        if(count===2){
          const [width,depth,height]=room.size;
          Object.assign(data.tuning.processing,{width,depth,height});
        }else for(const row of Object.values(data.tuning.controls))delete row.xyz;
      }
      touch();render();
    });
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
    function virtualLayout(){
      const c=data.tuning.controls;
      return count===2&&c.mode==='cascaded'&&c.source!=='brir';
    }
    function geometry(){
      return count!==2||virtualLayout()?data.tuning.room:null;
    }
    function channels(){
      if(count!==2)return data.channels;
      if(!virtualLayout())return [];
      const scene=geometry();
      if(scene)return speakerOrder.filter(k=>Object.hasOwn(scene.positions,k)).map(speakerName);
      return Object.keys(channelNames);
    }
    function describe(){
      text('speaker',t(channelNames[channel]||channel));
      const o=data.tuning.controls[channel];
      text('values',count===2?t('Virtual position'):o.gain.toFixed(1)+' dB · '+o.delay.toFixed(1)+' ms');
    }
    function highlight(){
      describe();
      find('plan').innerHTML=count===20?stereoArt():spatial(count===2,channels(),channel,data.tuning.controls,geometry(),data.tuning.models);
    }
    function pick(name,keyboard=false){
      if(!name||name===channel||busy||page===4)return;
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
    const reset=btn('Restore defaults',()=>edit(structuredClone(data.defaults)));

    const download=btn('Export JSON',()=>{
      const a=document.createElement('a');a.download='Omniphony-'+(count===20?'stereo':count+'ch')+'.json';
      a.href=URL.createObjectURL(new Blob([JSON.stringify({format:'Omniphony tuning',channels:count,
        controls:data.tuning.controls,processing:data.tuning.processing,room:data.tuning.room,models:data.tuning.models},null,2)],{type:'application/json'}));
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
        const model=structuredClone(data.defaults.controls);
        if(count===6||count===8)for(const ch of data.channels){
          const xyz=raw.controls[ch]?.xyz;
          if(xyz!==undefined){
            if(ch==='LFE'||!Array.isArray(xyz)||xyz.length!==3||!xyz.every(Number.isFinite)||
               Math.hypot(...xyz)<.1||Math.hypot(...xyz)>15)throw Error();
            model[ch].xyz=[0,0,0];
          }
        }
        verify(model,raw.controls);
        raw.processing??=structuredClone(data.defaults.processing);
        verify(data.defaults.processing,raw.processing);
        if(raw.room||raw.models){
          const {presets}=await api('omniLayouts');
          const room=raw.room||presets.find(p=>p.layout===(fixedRoom(count)||'7.1'));
          if(count===20||!validRoom(room,presets,count))throw Error();
          if(raw.models && (Array.isArray(raw.models)||typeof raw.models!=='object'||
            Object.entries(raw.models).some(([id,model])=>!Object.hasOwn(room.positions,id)||
              typeof model!=='string'||!Object.hasOwn(cabinetTypes,model)||model==='subwoofer'&&id!=='LFE')))throw Error();
        }
        edit(raw);
      }catch{result.textContent=t('Check the file and speaker layout.');}
    };
    const upload=btn('Import JSON',()=>picker.click());
    tools.append(picker);
    function lock(){
      toggle.disabled=busy||!data;
      const missingRoom=count===2&&data?.tuning.controls.source==='brir'&&!data.brir;
      apply.disabled=busy||!data||!changed||missingRoom;discard.disabled=busy||!changed;
      apply.hidden=discard.hidden=!changed;
      for(const b of [reset,download,upload])b.disabled=busy||!data;
      find('edit-layout').disabled=busy;
      for(const b of area.querySelectorAll('[data-layout]'))
        b.disabled=busy||changed||!!info?.input&&Number(b.dataset.layout)!==layout;
      main.inert=extras.inert=more.inert=subtabs.inert=busy;
      for(const b of root.querySelectorAll('[data-omovie],[data-odefault]')){
        if(busy||changed)b.disabled=true;
        else if(info)b.disabled=!!(pending||info.busy||(b.hasAttribute('data-omovie')&&!info.switchable));
      }
    }
    const touch=()=>{changed=true;result.textContent='';lock();};
    function edit(value){
      beforeBrir=null;
      data.tuning.models=value.models;
      if(value.room)data.tuning.room=value.room;
      else delete data.tuning.room;
      data.tuning.controls=value.controls;
      data.tuning.processing=value.processing;
      touch();render();
    }
    function render(){
      main.replaceChildren();extras.replaceChildren();
      const c=data.tuning.controls,head=count===2,stereo=count===20,gain=page===4;
      const p=data.tuning.processing;
      rendered=[page,info?.serial,info?.generation,info?.stereoMix].join(':');
      more.replaceChildren();subtabs.replaceChildren();
      const withSpeakers=!gain&&!stereo&&tab===0&&(!head||virtualLayout());
      show('selection',withSpeakers);
      show('subtabs',!gain&&!stereo);
      apply.textContent=t(gain?'Save':'Apply to next playback');
      const heading=(container,key)=>{
        const h=document.createElement('h2');h.textContent=t(key);container.append(h);
      };
      const note=(container,key)=>{
        const el=document.createElement('p');el.textContent=t(key);container.append(el);
      };
      if(!gain&&!stereo){
        const labels=head?['Rendering','Acoustics','Head tracking']:['Speakers','Bass management','Spatialisation'];
        labels.forEach((key,i)=>{
          const b=document.createElement('button');b.textContent=t(key);
          b.setAttribute('aria-pressed',i===tab);b.onclick=()=>{tab=i;render();};subtabs.append(b);
        });
      }
      if(!channels().includes(channel))channel='FL';
      text('installation',t(gain?'Output level':head?'Headphone setup':'Speaker setup'));
      text('speaker-title',t(head?virtualLayout()?'Virtual speakers':'Headphones':'Speaker layout'));
      show('edit-layout',withSpeakers);
      const phones=virtualLayout()?(geometry()?.layout||'7.1')+' · '+t('Virtual scene'):
        c.source==='brir'?'BRIR · '+(data.brir?'room.sofa':t('Unavailable')):t('Direct')+' · 2.0';
      text('arrangement',head?phones:(count===6?'5.1':'7.1')+' · '+t('Top view'));
      show('configuration',!head&&!gain);show('port',gain);
      show('measures',!head&&!gain&&!stereo&&tab===0);
      show('plan',gain||stereo||tab!==1);
      if(stereo){
        text('speaker-title',t('Stereo downmix'));
        text('arrangement','5.1 → 2.0');
      }
      if(!head&&tab===2)text('speaker-title',t('Soundstage'));
      select('layout',count);
      function row(owner,key,title,options,unit='',holder=main,commit=null){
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
          if(key==='source'&&c.source!==el.value){
            if(el.value==='brir'){
              beforeBrir={mode:c.mode,reverb:c.reverb,reflections:c.reflections};
              Object.assign(c,{mode:'cascaded',reverb:false,reflections:false});
            }else if(c.source==='brir'){
              Object.assign(c,beforeBrir||{mode:'direct'});
              beforeBrir=null;
            }
          }
          owner[key]=combo?el.value:min===undefined?el.checked:el.valueAsNumber;
          if(commit){commit(owner[key]);return;}
          if(key==='linked'&&p.linked || stereo&&p.linked&&owner===c[channel])
            Object.assign(c[channel==='FL'?'FR':'FL'],c[channel]);
          if(key==='perSpeaker'&&!p.perSpeaker||key==='cutoff'&&!p.perSpeaker)
            for(const v of Object.values(c))v.cutoff=c.LFE.cutoff;
          touch();
          if(['mode','source','reverb','tracking','reflections','diffuse','crossover','perSpeaker',
              'drc','automatic','linked'].includes(key))render();
          else if(!gain)describe();
        };
        return el;
      }
      function centre(holder){
        if(!info?.stereoMix||count!==20)return;
        const {serial,generation}=info;
        const state={centre:info.centre};
        let timerId;
        const field=row(state,'centre','Centre mix',[-10,30,1],'dB',holder,value=>{
          clearTimeout(timerId);
          timerId=setTimeout(async()=>{
            if(!field.isConnected||centreBusy||serial!==info?.serial||generation!==info?.generation)return;
            centreBusy=true;
            const controls=field.closest('.om-adjust');
            controls.inert=true;
            try{
              const response=await api('omniSet',{scope:'centre',serial,generation,centre:value});
              if(info?.serial===serial&&info?.generation===generation){
                info=response;
                if(page===0)highlight();
              }
            }catch{
              result.textContent=t('Check the settings and reload the current configuration.');
              if(field.isConnected)render();
            }finally{centreBusy=false;controls.inert=false;}
          },180);
        });
        note(holder,'Kodi · '+t('Current movie'));
      }
      if(gain){
        const active=info?.input&&info.active&&info.route===count;
        text('arrangement','');
        find('plan').innerHTML=`<div class="om-gain-stats">
          ${stat('gpeak','Peak')}${stat('gspace','Headroom')}${stat('geffective','Applied')}</div>
          <div id="audio-gainmeters"></div>
          <div class="om-title"><strong>30 s</strong><small>${tr('Peak')} · RMS</small><small id="audio-gstate"></small></div>
          <canvas id="audio-gainchart"></canvas>
          <dl>${stat('greduction','Auto reduction')}${stat('gclips','Renderer clips')}${stat('gcorrection','DialNorm')}</dl>`;
        text('speaker-title',t('Renderer PCM'));
        row(p,'master','Master gain',[-24,12,.5],'dB');
        row(p,'automatic','Auto reduction',[]);
        if(p.automatic)row(p,'ceiling','After clipping',[-12,0,.5],'dBFS');
        if(stereo)centre(main);
        if(!active||info.dolby){
          heading(main,'Dolby');
          row(p,'dialnorm','DialNorm',[]);
          const source=document.createElement('small');source.id='audio-gsource';main.append(source);
          row(p,'drc','DRC',[['Off','Off'],['standard/line','Standard'],['heavy/RF','Heavy']]);
          if(p.drc!=='Off')row(p,'weight','Intensity',[0,100,1],'%');
        }else note(main,'No Dolby metadata');
        if(!active||info.dolby)note(main,'DRC / DialNorm · '+t('Settings apply when the next audio stream opens.'));
        lock();gainMeters();return;
      }
      if(head){
        const room=c.source==='brir';
        if(tab===0){
          if(!room)row(c,'mode','Binaural rendering',[['direct','Direct'],['cascaded','Virtual speakers']]);
          row(c,'source','HRTF',[['saf','KEMAR'],['synthetic','Synthetic'],['sofa','SOFA',!data.sofa],['brir','BRIR',!data.brir]]);
          if(!room&&c.source!=='sofa')row(c,'radius','Head radius',[60,120,.5],'mm');
          row(c,'left','Left',[-24,0,.1],'dB');row(c,'right','Right',[-24,0,.1],'dB');
          note(extras,'Local files');
          extras.lastChild.textContent+=' · special://profile/omniphony/ · headphones.sofa · room.sofa';
        }else if(tab===1){
          text('speaker-title',t(room?'BRIR':'Virtual room'));
          row(p,'lfe','LFE',[-20,15,.5],'dB');
          if(room)row(p,'brirLevel','BRIR',[-30,6,.5],'dB',more);
          else{
            row(p,'air','Air absorption',[]);row(p,'equalize','Diffuse-field EQ',[]);
            row(c,'reflections','Early reflections',[]);
            if(c.reflections){
              row(p,'reflectionLevel','Early reflections',[0,100,1],'%');
              row(p,'wall','Wall cutoff',[1000,20000,100],'Hz');
              if(!geometry()){
                row(p,'width','Width',[1,20,.1],'m',more);
                row(p,'depth','Depth',[1,20,.1],'m',more);
                row(p,'height','Height',[1,20,.1],'m',more);
              }
            }
            row(c,'reverb','Reverb',[], '',more);
            if(c.reverb){
              row(p,'reverbLevel','Reverb',[0,100,1],'%');
              row(p,'predelay','Pre-delay',[0,100,1],'ms',more);
              row(c,'decay','Decay',[.1,3,.01],'s',more);
              row(p,'low','RT60 · LF',[.25,4,.05],'×',more);
              row(p,'high','RT60 · HF',[.25,4,.05],'×',more);
            }
          }
        }else{
          row(c,'tracking','Head tracking',[['off','Off'],['nx','Waves Nx · Bluetooth',!data.tracker],
            ['sony','Sony · UDP',!data.tracker]]);
          if(c.tracking!=='off'){
            row(p,'smoothing','Smoothing',[0,99,1],'%');
            row(p,'invert','Invert rotation',[]);
            note(main,c.tracking==='sony'?'Requires a local Sony pose sender on 127.0.0.1, port 4243.':
              'Requires a Waves Nx tracker and Bluetooth LE.');
            more.innerHTML='<div class="om-row"><span>'+tr('Head tracking')+'</span><strong id="audio-orientation"></strong></div>';
          }
          if(room)row(p,'brirLevel','BRIR',[-30,6,.5],'dB');
        }
      }else if(stereo||tab===0){
        const sel=field('select','Channel',main);
        for(const ch of data.channels)sel.add(new Option(t(channelNames[ch]),ch));
        sel.value=channel;sel.onchange=()=>pick(sel.value);
        row(c[channel],'gain','Gain',[-24,0,.1],'dB');
        row(c[channel],'delay','Delay',[0,50,.1],'ms');
        if(stereo){
          row(p,'linked','Link L/R',[]);
          centre(more);
          note(more,'No tagged dialogue');
        }else{
          note(extras,'Speaker gains and relative delays apply to this layout across devices. Keep at least one channel at 0 ms.');
          if(channel!=='LFE'&&!geometry())position(c[channel]);
        }
      }else if(tab===1){
        text('speaker-title',t('Object crossover'));
        const on={bass:c.LFE.cutoff!==0};
        row(on,'bass','Bass management',[],'',main,value=>{
          for(const v of Object.values(c))v.cutoff=value?80:0;
          touch();render();
        });
        if(on.bass){
          row(p,'perSpeaker','Per speaker',[]);
          row(p,'crossover','Filter',[['lr4','Linkwitz-Riley 4'],['fir','FIR']]);
          if(p.crossover==='fir'){
            row(p,'transition','Transition width',[5,200,1],'%');
            note(main,'FIR · ~100 ms');
          }
          if(p.perSpeaker){
            for(const ch of data.channels)row(c[ch],'cutoff',channelNames[ch],[30,200,1],'Hz',more);
          }else row(c.LFE,'cutoff','Object crossover',[30,200,1],'Hz',more);
        }
        note(main,'Set 30–200 Hz to send object bass to the subwoofer, or 0 to disable. The original LFE feed is preserved.');
      }else{
        row(p,'phantom','Phantom sources',[['off','Off'],['broadband','Broadband'],['spectral','Spectral']]);
        row(p,'surround','Surround',[['side','Side'],['back','Rear']]);
        note(main,'Height speakers required');
        row(p,'distance','Distance',[['none','Off'],['linear','Linear'],['quadratic','Quadratic'],['inverse-square','1 / r²']]);
        row(p,'diffuse','Distance diffusion',[]);
        if(p.diffuse){
          row(p,'threshold','Threshold',[.1,10,.1],'×');
          row(p,'curve','Curve',[.1,8,.1],'×',more);
        }
      }
      function position(speaker){
        const name=channel;
        const preset={custom:!!speaker.xyz};
        row(preset,'custom','Custom position',[],'',main,on=>{
          if(on)speaker.xyz=[name==='C'?0:name[1]==='L'?-1:1,name[0]==='B'?-1:name[0]==='S'?0:1,0];
          else delete speaker.xyz;
          touch();render();
        });
        if(!speaker.xyz)return;
        const [x,y,z]=speaker.xyz,deg=Math.PI/180;
        const values={x,y,z,r:Math.hypot(x,y,z),az:Math.atan2(x,y)/deg,el:Math.atan2(z,Math.hypot(x,y))/deg};
        const fmt=v=>Math.round(v*100)/100;
        Object.keys(values).forEach(key=>values[key]=fmt(values[key]));
        row({unit:polar?'polar':'xyz'},'unit','Position',[['polar',t('Distance')+' · °'],['xyz','X Y Z']],'',main,v=>{polar=v==='polar';render();});
        const update=()=>{
          const {x,y,z,r,az,el}=values;
          speaker.xyz=polar?[r*Math.cos(el*deg)*Math.sin(az*deg),r*Math.cos(el*deg)*Math.cos(az*deg),r*Math.sin(el*deg)]:[x,y,z];
          touch();highlight();
        };
        if(polar){
          row(values,'r','Distance',[.1,15,.01],'m',more,update);
          row(values,'az','Azimuth',[-180,180,.01],'°',more,update);
          row(values,'el','Elevation',[-90,90,.01],'°',more,update);
        }else for(const key of ['x','y','z'])row(values,key,key.toUpperCase(),[-15,15,.01],'m',more,update);
      }
      highlight();lock();
    }
    async function exchange(n,save=false){
      if(busy)return;
      if(save){
        for(const el of area.querySelectorAll('input,select')){
          if(!el.reportValidity())return;
        }
        if(n!==2&&n!==20&&!Object.values(data.tuning.controls).some(v=>v.delay===0)){
          result.textContent=t('Keep at least one channel at 0 ms.');return;
        }
        if(n!==2&&n!==20&&Object.values(data.tuning.controls).some(v=>v.cutoff>0&&v.cutoff<30)){
          result.textContent=t('Set 30–200 Hz to send object bass to the subwoofer, or 0 to disable. The original LFE feed is preserved.');return;
        }
      }
      busy=true;lock();
      try{
        const response=await api(save?'omniSaveTuning':'omniTuning',save?{channels:n,tuning:data.tuning}:{channels:n});
        if(!area.isConnected)return;

        if(count!==n)tab=0;
        if(!save)beforeBrir=null;
        data=response;changed=false;count=n;

        render();
        alignment();
        result.textContent=save&&page!==4?t('Settings apply when the next audio stream opens.'):'';
      }catch{result.textContent=t('Check the settings and reload the current configuration.');}
      finally{busy=false;lock();}
    }
    function alignment(){
      if(!info)return;
      const actual=info.stereo?'2.0':({6:'5.1',8:'7.1'})[info.roomChannels];
      const port=info.roomDevice||'';
      const editing=count===2?t('Headphones'):count===20?'2.0':count===8?'7.1':'5.1';
      text('port',page===4?editing:count===2?port:[port,actual].filter(Boolean).join(' · '));
      find('port').title=find('port').textContent;
      find('configuration').title=[t('Layout to edit'),port,actual].filter(Boolean).join(' · ');
      show('alignment',!!count&&count!==2&&count!==(info.stereo?20:info.roomChannels));
      text('alignment',t('To use these settings, set Kodi PCM channels to {layout}.').replace('{layout}',count===20?'2.0':count===8?'7.1':'5.1'));
    }
    return n=>{
      if(data&&rendered!==[page,info?.serial,info?.generation,info?.stereoMix].join(':'))render();
      alignment();
      if(layout!==n||page===4&&!changed||info?.input&&!changed&&wanted!==n){
        layout=n;wanted=n;
      }
      if(changed){
        if(wanted!==count)result.textContent=t('Discard or apply the changes to the previous layout.');
        lock();return;
      }
      if(!busy&&(!data||count!==wanted))exchange(wanted);
    };
  }
  const liveMonitor=()=>page===0&&!!info?.input&&(info.active===3||(info.music&&info.active!==0));
  async function poll(token){
    if(token!==epoch||!open||document.hidden)return;
    try{
      if(!info||performance.now()>=nextStatus){
        const s=await api('omniStatus');
        if(token!==epoch)return;
        if(info?.serial!==s.serial||info?.active!==s.active||info?.generation!==s.generation)clearScope();
        info=s;refreshLabels();nextStatus=performance.now()+900;
      }
      if(page===1||page===3||page===4||liveMonitor()||(page===0&&info.active===2&&info.tracking===2)){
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
    if(token===epoch&&open)timer=setTimeout(()=>poll(token),page===1?80:page===4||liveMonitor()||info?.tracking===2?125:page===3?300:900);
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
    const music=info.input?info.music:musicDefault;
    const expected=music?info.musicDefault:info.default;
    const params=omovie===undefined?{scope:music?'musicDefault':'default',expected,mode:Number(odefault??info.active)}:
      {scope:music?'music':'movie',serial:info.serial,mode:Number(omovie)};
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
      find('layout-editor')?.close();
      find('options')?.close();
      window.CB1Correction?.dispose();
      root.replaceChildren();
    }
  },translate(){if(open){clearScope();build();}}};
};
