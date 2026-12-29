/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';

// An observer of VideoPlayer. No browser audio stream or secondary media clock.
window.CB1Audio = function mountAudio(root, api, t, notice) {
  const modes=['Kodi','Omniphony · Speakers','Omniphony · Headphones'];
  const tabs=['Audio rendering','3D scene','Room correction','Diagnostics'];
  const colours=['#6acbff','#cca2ff','#ffbc63','#64efbc','#ff8c84','#ffdb6e','#4fe2ee','#99a1ff','#ff9ddb','#beed82'];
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
  let yaw=-.42, tilt=.44, zoom=1, mode=0, picked=null, trail=true, drag=null, poses=[], lastKey='';
  const speakers={L:[-1,1,0],C:[0,1,0],R:[1,1,0],LFE:[1,1,-1],SL:[-1,0,0],SR:[1,0,0],BL:[-1,-1,0],BR:[1,-1,0]};
  function stat(id,label){return '<div><dt>'+tr(label)+'</dt><dd id="audio-'+id+'">—</dd></div>';}
  function build(){
    root.innerHTML='<header><h1>Audio : Omniphony</h1><span id="audio-route"></span></header>'+
      '<div class="om-tabs">'+buttons('otab',tabs)+'</div>'+
      '<div id="audio-render">'+
       '<div class="om-grid"><section class="panel"><h2>'+tr('Audio for this movie')+'</h2>'+
        '<div class="om-options">'+buttons('omovie',modes)+'</div><p id="audio-why"></p>'+
        '<dl>'+stat('source','Input')+stat('device','Output')+stat('renderer','Renderer')+'</dl>'+
        '<div id="audio-tracker" hidden><span id="audio-pose" role="status"></span><button id="audio-recenter">'+tr('Recenter')+'</button></div></section>'+
       '<section class="panel"><h2>'+tr('Default audio renderer')+'</h2>'+
        '<div class="om-options">'+buttons('odefault',modes)+'</div>'+
        '<p>'+tr('Choose the audio renderer for new movies. Kodi retains your decoding and passthrough settings.')+'</p>'+
        '<button id="audio-save" class="om-action">'+tr('Use this audio renderer by default')+'</button></section></div>'+
       '<div class="om-advanced"><button id="audio-advanced" aria-expanded="false">'+tr('Advanced settings')+'</button>'+
       '<section id="audio-tuning" class="panel" hidden></section></div></div>'+
      '<div id="audio-scene" class="om-grid"><section class="panel om-stage"><div class="om-head"><h2>'+tr('3D scene')+'</h2><strong id="audio-count"></strong></div>'+
        '<div class="om-tabs">'+buttons('oview',['Perspective','Top view','Front view','Energy map'])+'</div>'+
        '<canvas id="audio-room" aria-label="'+tr('3D scene')+'"></canvas>'+
        '<div class="om-footer"><button id="audio-trail">'+tr('Trails')+'</button><button id="audio-reset">'+tr('Reset view')+'</button>'+
        '<span id="audio-focus"></span></div></section>'+
       '<section class="panel om-levels"><h2>'+tr('Object levels')+'<small>dBFS</small></h2><div id="audio-objects"></div>'+
        '<h2 id="audio-channels"></h2><div id="audio-meters"></div><h2>'+tr('Overall level')+'<small>dBFS</small></h2>'+
        '<canvas id="audio-history"></canvas><div class="om-head"><span id="audio-peak"></span><span id="audio-rms"></span></div></section></div>'+
      '<section class="panel" id="audio-correction"></section>'+
      '<section class="panel" id="audio-diag"><h2>'+tr('Diagnostics')+'</h2><dl>'+
        [['version','Omniphony'],['wanted','Requested'],['actual','Renderer'],['codec','Input'],['stream','Output'],['sample','Sample rate'],['delay','Latency'],['declared','Declared objects'],['audible','Active objects'],['reason','Status']].map(([key,l])=>stat(key,l)).join('')+
        '</dl><button id="audio-report" class="om-action">'+tr('Export JSON')+'</button></section>'+
      '<p id="audio-error" role="status" hidden></p>';
    setupTuning();
    bindRoom();
    window.CB1Correction?.mount(find('correction'),{api,t,notice});
    setPage(page);
  }
  function select(key,n){
    root.querySelectorAll('[data-'+key+']').forEach(b=>b.setAttribute('aria-pressed', Number(b.dataset[key])===n));
  }
  function setPage(next){
    page=next;select('otab',page);select('oview',mode);
    ['render','scene','correction','diag'].forEach((id,i)=>show(id,i===page));
    find('trail').setAttribute('aria-pressed',trail);
    if(page===1)draw();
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
  function refreshLabels(){
    const a=info;
    text('why',caption());
    text('route',a.input?[a.input,t(modes[a.active]),a.output].filter(Boolean).join('   ›   '):'');
    show('route',!!a.input);
    select('omovie',a.input?a.active:-1);select('odefault',a.default);
    root.querySelectorAll('[data-omovie]').forEach(b=>b.disabled=pending||!a.switchable);
    root.querySelectorAll('[data-odefault]').forEach(b=>b.disabled=pending||!!a.busy);
    find('save').disabled=pending||a.busy||!a.input||a.active!==a.requested||a.active===a.default;
    for(const id of ['source','codec'])text(id,a.input||'—');
    for(const id of ['device','stream'])text(id,a.output||'—');
    for(const id of ['renderer','actual'])text(id,a.input?t(modes[a.active]):'—');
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
    if(lastKey!==key || Number(next.seq)<Number(frame?.seq))clearScope();
    lastKey=key;
    if(next.seq===frame?.seq)return;
    frame=next;
    const valid=next.active && next.rate && Number(next.seq)>0;
    if(valid){
      const time=performance.now();
      record.push({time,peak:Math.max(0,...next.meters.map(x=>x.peak)),rms:next.rms,objects:next.objects});
      while(record.length && time-record[0].time>5000)record.shift();
    }
    text('sample',valid?fmt(next.rate)+' Hz':'—');
    text('delay',valid?(1000*next.latency/next.rate).toFixed(2)+' ms':'—');
    text('declared',valid?next.objects.length:'—');text('audible',valid?next.audible:'—');
    text('count',valid?next.audible+' '+t(next.audible===1?'active object':'active objects'):'—');
    const active=valid?next.objects.filter(o=>o.active):[];
    meters('objects',active,valid?(next.objects.length?'No active objects':'Channel-based audio'):caption());
    meters('meters',valid?next.meters:[],'');
    text('channels',t(next.active===2?'Headphones':'Speakers'));
    text('peak',t('Peak')+' '+(valid?db(record.at(-1).peak)+' dBFS':'—'));
    text('rms','RMS '+(valid?db(next.rms)+' dBFS':'—'));
    if(page===1)draw();
  }
  function meters(id,items,fallback){
    const node=find(id);
    const key=items.length?items.map(item=>item.channel??item.index).join('/'):fallback;
    if(node.dataset.layout!==key){
      node.dataset.layout=key;
      node.classList.toggle('om-many',items.length>10);
      node.replaceChildren();
      if(!items.length)node.textContent=t(fallback);
      for(const row of items){
        const div=document.createElement(row.channel?'div':'button');
        div.className='om-meter';
        if(!row.channel){
          div.dataset.object=String(row.index);
          div.style.setProperty('--pin',colours[row.index%colours.length]);
        }
        div.innerHTML='<span>'+esc(row.channel??('#'+row.index))+'</span><b><i></i></b><small></small>';
        node.append(div);
      }
    }
    items.forEach((v,i)=>{
      const row=node.children[i];
      row.querySelector('i').style.clipPath='inset(0 '+(100-fill(v.peak))+'% 0 0)';
      row.querySelector('small').textContent=db(v.peak);
      if(!v.channel)row.setAttribute('aria-pressed',v.index===picked);
    });
  }
  function clearScope(){
    frame=null;record=[];picked=null;poses=[];lastKey='';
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
  function draw(){
    if(!open||page!==1)return;
    const r=surface('room'),histo=surface('history');
    if(!r||!histo)return;
    const palette=getComputedStyle(root),ink=key=>palette.getPropertyValue('--'+key).trim();
    const fg=ink('text'),muted=ink('muted'),accent=ink('green'),blue=ink('scope-input')||'#77cffe';
    const {w,h,c}=r;
    const line=(a,b,color,width=1)=>{
      c.strokeStyle=color;c.lineWidth=width;c.beginPath();c.moveTo(...a);c.lineTo(...b);c.stroke();
    };
    const dot=(x,y,n,f)=>{c.fillStyle=f;c.beginPath();c.arc(x,y,n,0,Math.PI*2);c.fill();};
    const proj=([x,y,z])=>{
      const a=mode?0:yaw,b=mode===2?0:mode?Math.PI/2:tilt;
      const X=x*Math.cos(a)+y*Math.sin(a),Y=y*Math.cos(a)-x*Math.sin(a);
      const k=zoom*Math.min(w/(mode?2.45:3.34),h/(mode?2.5:3.42));
      return [w/2+X*k,h/2-(z*Math.cos(b)+Y*Math.sin(b))*k];
    };
    if(!frame?.active||!record.length){
      c.fillStyle=muted;c.font='15px system-ui';c.textAlign='center';
      c.fillText(frame?.active?t('Waiting for audio'):caption(),w/2,h/2,w-24);
      return;
    }
    const mesh=(v,w)=>line(proj(v),proj(w),muted);
    c.globalAlpha=.18;
    for(let i=0;i<=12;i++){
      const n=i/6-1;
      mesh([n,-1,-1],[n,1,-1]);mesh([-1,n,-1],[1,n,-1]);
    }
    c.globalAlpha=.62;
    for(const a of [-1,1])for(const b of [-1,1]){
      mesh([a,b,-1],[a,b,1]);mesh([a,-1,b],[a,1,b]);mesh([-1,a,b],[1,a,b]);
    }
    c.globalAlpha=.2;c.fillStyle=blue;c.beginPath();
    for(const [x,z] of [[-.67,.03],[.67,.03],[.67,.78],[-.67,.78]])c.lineTo(...proj([x,1,z]));
    c.fill();c.globalAlpha=1;
    const list=frame.active===2?Object.keys(speakers):frame.meters.map(m=>m.channel);
    c.textAlign='center';c.font='600 11px system-ui';
    for(const label of list){
      if(!speakers[label])continue;
      const [x,y]=proj(speakers[label]);
      c.fillStyle=blue;c.fillRect(x-6,y-8,12,16);dot(x,y+1,4,ink('bg'));dot(x,y-5,1.3,ink('bg'));
      c.fillStyle=fg;c.fillText(label,x,y-14);
    }
    dot(w/2,h/2,8,accent);dot(w/2,h/2,5,ink('bar'));
    const prev=new Map();poses=[];
    for(const block of (trail||mode===3?record:[record.at(-1)])){
      for(const o of block.objects){
        if(!o.active)continue;
        const tint=colours[o.index%colours.length];
        const at=proj([o.x,o.y,o.z]);
        const age=(record.at(-1).time-block.time)/5000;
        c.globalAlpha=(picked!==null&&picked!==o.index)?.24:Math.max(.06,1-age);
        if(mode===3){
          const n=6+14*fill(o.peak)/100;
          const gradient=c.createRadialGradient(...at,0,...at,n);
          gradient.addColorStop(0,'#ffb97080');gradient.addColorStop(1,'#44afff00');dot(...at,n,gradient);
        }
        const last=prev.get(o.index);
        if(last&&trail&&block.time-last.time<350)line(last.at,at,tint,1.25);
        prev.set(o.index,{at,time:block.time});
        if(block!==record.at(-1))continue;
        poses.push({...o,at});
        const r=picked===o.index?9:frame.audible>25?4.5:6.5;
        c.setLineDash([3,5]);line(at,proj([o.x,o.y,-1]),tint);c.setLineDash([]);
        c.shadowBlur=14;c.shadowColor=tint;dot(...at,r,tint);c.shadowBlur=0;dot(at[0]-1.5,at[1]-1.5,r*.32,'white');
      }
    }
    c.globalAlpha=1;
    const point=poses.find(v=>v.index===picked);
    text('focus',point?'#'+point.index+' · '+db(point.peak)+' dBFS':'');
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
  // Only expose controls implemented by the renderer. The file paths for
  // personal SOFA measurements are resolved in Kodi's current profile.
  function setupTuning(){
    const area=find('tuning');
    const toggle=find('advanced');
    let busy=false, data=null, count=0, changed=false;
    const field=(tag,label,attrs={})=>{
      const wrap=document.createElement('label');
      const el=document.createElement(tag);
      const span=document.createElement('span');span.textContent=t(label);
      Object.assign(el,attrs);wrap.append(span,el);area.append(wrap);return el;
    };
    const btn=(label,click)=>{
      const el=document.createElement('button');el.type='button';el.textContent=t(label);
      el.onclick=click;area.append(el);return el;
    };
    const types=field('select','Render layout');
    for(const [key,name] of [[6,'5.1'],[8,'7.1'],[2,'Headphones']])
      types.add(new Option(t(name),String(key)));
    const main=document.createElement('div'),result=document.createElement('p');
    main.className='om-devices';result.setAttribute('role','status');
    area.append(main,result);
    const controls=document.createElement('div');controls.className='om-tools';
    const apply=btn('Apply to next playback',()=>exchange(count,true));
    const reset=btn('Restore defaults',()=>edit(structuredClone(data.defaults.controls)));
    const discard=btn('Discard changes',()=>exchange(count));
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
    controls.append(apply,reset,discard,upload,download,picker);area.append(controls);
    function lock(){
      types.disabled=busy||changed;toggle.disabled=busy;
      apply.disabled=busy||!data||!changed;discard.disabled=busy||!changed;
      for(const b of [reset,download,upload])b.disabled=busy||!data;
      main.inert=busy;
    }
    const touch=()=>{changed=true;result.textContent='';lock();};
    function edit(value){
      data.tuning.controls=value;touch();render();
    }
    function render(){
      main.replaceChildren();
      const c=data.tuning.controls;
      function row(owner,key,title,options,unit=''){
        const [min,max,step]=options;
        const combo=Array.isArray(min);
        const el=field(combo?'select':'input',title);
        main.append(el.parentNode);
        if(combo){
          for(const [value,name,disabled] of options){
            const o=new Option(t(name),value);
            o.disabled=!!disabled;el.add(o);
          }
          el.value=owner[key];
        }else if(min===undefined){
          el.type='checkbox';el.checked=owner[key];
        }else{
          Object.assign(el,{type:'number',min,max,step,value:owner[key]});
          const u=document.createElement('small');u.textContent=unit;el.after(u);
        }
        el.oninput=()=>{
          owner[key]=combo?el.value:min===undefined?el.checked:el.valueAsNumber;
          if(key==='source'&&el.value==='brir'){c.mode='cascaded';c.reverb=false;c.reflections=false;}
          if(key==='cutoff')for(const v of Object.values(c))v.cutoff=owner[key];
          touch();
          if(key==='source'||key==='reverb'||key==='tracking')render();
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
        row(c,'left','Left',[-24,0,.1],'dB');row(c,'right','Right',[-24,0,.1],'dB');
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
        main.append(note);
      }else{
        const labels=['Channel','Gain','Delay'];
        for(const label of labels){const h=document.createElement('strong');h.textContent=t(label);main.append(h);}
        for(const ch of data.channels){
          const h=document.createElement('b');h.textContent=ch;main.append(h);
          row(c[ch],'gain',ch+' · '+t('Gain'),[-24,0,.1],'dB');
          row(c[ch],'delay',ch+' · '+t('Delay'),[0,50,.1],'ms');

        }
        row(c.LFE,'cutoff','Object crossover',[0,200,1],'Hz');
        main.lastChild.className='om-crossover';
        const note=document.createElement('p');
        note.textContent=t('Speaker gains and relative delays apply to this layout across devices. Keep at least one channel at 0 ms.')+' '+t('Set 30–200 Hz to send object bass to the subwoofer, or 0 to disable. The original LFE feed is preserved.');
        main.append(note);
      }
      main.classList.toggle('om-speaker-layout',count!==2);
      lock();
    }
    async function exchange(n,save=false){
      if(busy)return;
      if(save){
        for(const el of main.querySelectorAll('input,select')){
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
        data=response;changed=false;count=n;types.value=String(n);
        render();
        result.textContent=t('Settings apply when the next audio stream opens.');
      }catch{types.value=String(count);result.textContent=t('Check the settings and reload the current configuration.');}
      finally{busy=false;lock();}
    }
    types.onchange=()=>exchange(Number(types.value));
    toggle.onclick=()=>{
      area.hidden=!area.hidden;toggle.setAttribute('aria-expanded',!area.hidden);
      if(!area.hidden&&!data)exchange(info?.active===2?2:info?.roomChannels||6);
    };
  }
  function bindRoom(){
    const canvas=find('room');
    canvas.onpointerdown=e=>{
      drag=[e.clientX,e.clientY,yaw,tilt];canvas.setPointerCapture(e.pointerId);
    };
    canvas.onpointermove=e=>{
      if(!drag||mode)return;
      yaw=drag[2]+(e.clientX-drag[0])*.009;
      tilt=Math.max(-.24,Math.min(1.45,drag[3]-(e.clientY-drag[1])*.009));draw();
    };
    canvas.onpointerup=e=>{
      if(drag&&Math.hypot(e.clientX-drag[0],e.clientY-drag[1])<6){
        const box=canvas.getBoundingClientRect();
        picked=poses.find(o=>Math.hypot((e.clientX-box.x)*canvas.clientWidth/box.width-o.at[0],
          (e.clientY-box.y)*canvas.clientHeight/box.height-o.at[1])<16)?.index??null;
      }
      drag=null;draw();
    };
    canvas.onpointercancel=()=>{drag=null;};
    canvas.onwheel=e=>{e.preventDefault();zoom=Math.min(2.4,Math.max(.6,zoom*Math.exp(-e.deltaY*.001)));draw();};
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
        if(next.serial===info.serial&&next.active===info.active)updateLevels(next);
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
    const {otab,oview,object,omovie,odefault}=button.dataset;
    if(otab!==undefined){setPage(Number(otab));return;}
    if(oview!==undefined){mode=Number(oview);select('oview',mode);draw();return;}
    if(object!==undefined){picked=picked===Number(object)?null:Number(object);draw();return;}
    if(button===find('trail')){trail=!trail;button.setAttribute('aria-pressed',trail);draw();return;}
    if(button===find('reset')){tilt=.44;yaw=-.42;zoom=1;picked=null;draw();return;}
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
    if(on)build();else window.CB1Correction?.dispose();
  },translate(){if(open){clearScope();build();}}};
};
