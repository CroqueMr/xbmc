/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';

// WAV imports are mono. Never use decodeAudioData here, since it silently
// converts the filter to the browser's output sample rate.
window.CB1Correction=(()=>{
  function readWav(bytes,stored=null) {
    const d=new DataView(bytes);
    const id=pos=>String.fromCharCode(...new Uint8Array(bytes,pos,4));
    if(id(0)!=='RIFF'||id(8)!=='WAVE'||d.getUint32(4,true)>bytes.byteLength-8)throw Error('wav');
    let fmt,channels,rate,bits,pcm,size;
    for(let i=12;i+8<=bytes.byteLength;){
      const key=id(i),n=d.getUint32(i+4,true);i+=8;
      if(n>bytes.byteLength-i)throw Error('chunk');
      if(key==='fmt '&&n>=16) {
        fmt=d.getUint16(i,true);channels=d.getUint16(i+2,true);
        rate=d.getUint32(i+4,true);bits=d.getUint16(i+14,true);
        if(fmt===65534&&n>=40)fmt=d.getUint16(i+24,true);
      }else if(key==='data'){pcm=i;size=n;}
      i+=n+(n&1);
    }
    const width=bits/8;
    const stride=width*channels;
    if(stored&&(fmt!==3||bits!==32||rate!==stored.file_sample_rate||size/stride!==stored.frames||
       !stored.accepted_for_analysis||stored.clipped_samples!==0||
       stored.segments?.join('/')!=='reference_before/speaker/reference_after'||
       !Number.isFinite(stored.sample_rate_hz)||Math.abs(stored.sample_rate_hz/rate-1)>.05||
       !Number.isSafeInteger(stored.anchor_frame)||stored.anchor_frame<0||stored.anchor_frame>=stored.frames))throw Error('response');
    if(!pcm||channels!==(stored?3:1)||rate<32000||rate>192000||size%stride||!size||size/stride>rate*1.5||
      !((fmt===3&&bits===32)||(fmt===1&&[16,24,32].includes(bits))))throw Error('format');
    const data=new Float32Array(size/stride);
    if(stored)pcm+=width;
    let power=0;
    for(let i=0;i<data.length;++i,pcm+=stride){
      const y=fmt===3?d.getFloat32(pcm,true):bits===16?d.getInt16(pcm,true)/32768:
        bits===24?(d.getUint16(pcm,true)+(d.getInt8(pcm+2)<<16))/8388608:d.getInt32(pcm,true)/2147483648;
      if(!Number.isFinite(y)||Math.abs(y)>4)throw Error('range');
      data[i]=y;power+=y*y;
    }
    if(power<1e-12||power>16)throw Error('level');
    return {data,rate:stored?.sample_rate_hz??rate,stored};
  }
  function unpack(b64){
    const raw=atob(b64),d=new DataView(new ArrayBuffer(raw.length));
    for(let i=0;i<raw.length;i++)d.setUint8(i,raw.charCodeAt(i));
    return Float32Array.from({length:raw.length/4},(_,i)=>d.getFloat32(i*4,true));
  }
  function pack(data) {
    const view=new DataView(new ArrayBuffer(4*data.length));
    data.forEach((v,i)=>view.setFloat32(4*i,v,true));
    const u=new Uint8Array(view.buffer);
    let raw='';
    for(let i=0;i<u.length;i+=4096)raw+=String.fromCharCode(...u.subarray(i,i+4096));
    return btoa(raw);
  }

  // Radix-2 FFT. One transform per loaded response, no work in the level poll.
  function response(input,rate,anchor=0) {
    let n=4096;
    while(n<input.length)n*=2;
    const a=new Float64Array(n),b=new Float64Array(n);
    a.set(input);
    for(let i=1,j=0;i<n;++i){
      let bit=n>>1;
      for(;j&bit;bit>>=1)j^=bit;
      j^=bit;
      if(i<j)[a[i],a[j]]=[a[j],a[i]];
    }
    for(let w=2;w<=n;w*=2){
      const delta=-2*Math.PI/w;
      for(let j=0;j<w/2;++j){
        const x=Math.cos(delta*j),y=Math.sin(delta*j);
        for(let l=j;l<n;l+=w){
          const r=l+w/2,re=a[r]*x-b[r]*y,im=a[r]*y+b[r]*x;
          a[r]=a[l]-re;b[r]=b[l]-im;a[l]+=re;b[l]+=im;
        }
      }
    }
    const db=new Float32Array(n/2+1),delay=new Float32Array(n/2+1);
    db[0]=20*Math.log10(Math.max(1e-7,Math.abs(a[0])));
    for(let k=1;k<=n/2;++k){
      db[k]=20*Math.log10(Math.max(1e-7,Math.hypot(a[k],b[k])));
      // Keep the full response for magnitude and unwrap the phase step about the measurement anchor.
      const offset=-Math.atan2(b[k]*a[k-1]-a[k]*b[k-1],a[k]*a[k-1]+b[k]*b[k-1])*n/(2*Math.PI)-anchor;
      delay[k]=1000*(offset-n*Math.round(offset/n))/rate;
    }
    return {db,delay,rate,n};
  }
  const maxdb=series=>series.reduce((a,b)=>Math.max(a,b),-150);

  // Evaluate the remaining impulse at each time slice. A backward Goertzel
  // pass per frequency avoids a full FFT for every slice and every redraw.
  function waterfall(s,ms,smoothing){
    const {input,rate,anchor,low,high}=s;
    const end=Math.min(300,high),frames=Math.min(input.length-anchor-1,Math.floor(ms*rate/1000));
    if(low>=end||frames<1)return null;
    const slices=Math.min(frames,53),width=241,span=Math.log2(end/low);
    const rows=Array.from({length:slices+1},()=>new Float64Array(width));
    for(let i=0;i<width;i++){
      const c=2*Math.cos(2*Math.PI*low*2**(i*span/(width-1))/rate);
      let a=0,b=0,k=anchor+frames+1;
      for(let j=slices;j>=0;j--){
        const start=anchor+Math.round(j*frames/slices);
        while(k>start){
          const q=input[--k]+c*a-b;
          b=a;a=q;
        }
        rows[j][i]=Math.max(0,a*a+b*b-c*a*b);
      }
    }
    const half=Math.round(smoothing*(width-1)/(2*span));
    let peak=0;
    for(const row of rows){
      const sums=new Float64Array(width+1);
      for(let i=0;i<width;i++)sums[i+1]=sums[i]+row[i];
      for(let i=0;i<width;i++){
        const a=Math.max(0,i-half),b=Math.min(width,i+half+1);
        row[i]=(sums[b]-sums[a])/(b-a);
        peak=Math.max(peak,row[i]);
      }
    }
    if(!peak)return null;
    for(const row of rows)for(let i=0;i<width;i++)
      row[i]=Math.max(0,1+Math.log10(row[i]/peak)/4);
    return {rows,low,end,duration:frames*1000/rate};
  }

  // Peak arrival is the centre of the loudest four-cycle Hann window at
  // each frequency. Use a sliding DFT for its centre and two side bins.
  function arrival(s){
    const {input,rate,low,high}=s;
    return Array.from({length:161},(_,i)=>{
      const f=low*(high/low)**(i/160),half=Math.max(2,Math.round(2*rate/f));
      const size=2*half,omega=2*Math.PI*f/rate;
      const bins=[-1,0,1].map(k=>{
        const angle=omega+k*2*Math.PI/size;
        return {x:Math.cos(angle),y:Math.sin(angle),a:0,b:0};
      });
      const cx=Math.cos(size*omega),cy=Math.sin(size*omega);
      let peak=0,index=0;
      for(let j=0;j<input.length+half;j++){
        const incoming=j<input.length?input[j]:0,outgoing=j>=size?input[j-size]:0;
        for(let k=0;k<3;k++){
          const bin=bins[k],a=bin.a;
          bin.a=bin.x*a-bin.y*bin.b+incoming-cx*outgoing;
          bin.b=bin.y*a+bin.x*bin.b-cy*outgoing;
        }
        const re=2*bins[1].a-bins[0].a-bins[2].a,im=2*bins[1].b-bins[0].b-bins[2].b;
        const power=re*re+im*im;
        if(power>peak){peak=power;index=j-half;}
      }
      return [f,1000*Math.max(0,index-s.anchor)/rate];
    });
  }

  let link;
  function mount(el,{api,t,notice}){
    link?.dispose();
    let live=true,bank=null,stored=null,channels=[],count=6,selected='FL',busy=false,status=null;
    let companion={},dirty=false,series=[],chart=0,message='',sourceData={},channelNames={};
    const sections=['Frequency response','Signed impulse','Group delay','Envelope','Decay','3D decay','Arrival by frequency'];
    const names={FL:'Front left',FR:'Front right',C:'Centre',LFE:'Subwoofer',SL:'Surround left',SR:'Surround right',BL:'Rear left',BR:'Rear right'};
    const node=(name,text='',style='')=>{
      const v=document.createElement(name);v.textContent=text;v.className=style;return v;
    };
    const group=(style,...items)=>{
      const v=node('div','',style);v.append(...items);return v;
    };
    const button=(label,fn,style='om-tool',path)=>{
      const b=node('button',t(label),style);b.type='button';b.onclick=fn;
      if(path){
        const svg=document.createElementNS('http://www.w3.org/2000/svg','svg');
        svg.setAttribute('viewBox','0 0 24 24');svg.setAttribute('aria-hidden','true');
        const p=document.createElementNS(svg.namespaceURI,'path');p.setAttribute('d',path);
        svg.append(p);b.prepend(svg);
      }
      return b;
    };
    const row=(label,item,note)=>{
      const title=node('span',t(label));
      if(note)title.append(note);
      return group('om-row',title,typeof item==='string'?node('b',item):item);
    };
    const picker=(label,items=[],style='')=>{
      const v=node('select','',style);v.setAttribute('aria-label',t(label));
      items.forEach((s,i)=>v.add(new Option(t(s),String(i))));
      return v;
    };
    let analysing=false,angle=0;
    const layout=picker('Render layout'),speaker=picker('Speaker',[],'om-room-channel');
    const graph=picker('Acoustic analysis',sections,'om-chart');
    const source=picker('Source'),duration=picker('Window'),smooth=picker('Smoothing',['None','1/12 octave','1/6 octave']);
    const state=node('p','','om-tip'),result=node('p','','om-tip');
    state.setAttribute('role','status');result.setAttribute('role','status');
    for(const [n,label] of [[2,'2.0'],[3,'2.1'],[6,'5.1'],[8,'7.1']])layout.add(new Option(label,String(n)));
    layout.onchange=()=>load(Number(layout.value));
    speaker.onchange=()=>{selected=speaker.value;refresh();};
    const select=node('input');select.type='file';select.multiple=true;select.accept='.json,.wav';select.hidden=true;
    const measurements=node('input');measurements.type='file';measurements.multiple=true;measurements.accept='.json,.wav';measurements.hidden=true;
    const pickMeasure=button('Import measurement',()=>measurements.click());
    const apply=button('Apply to next playback',()=>save(),'om-main');
    const revert=button('Discard changes',()=>load(count));
    const remove=button('Remove filter',()=>{
      if(restricted()){
        bank.filters={};delete bank.alignment;companion={};dirty=true;refresh();return;
      }
      if(!bank||!bank.filters[selected])return;
      delete bank.filters[selected];delete companion[selected];delete channelNames[selected];dirty=true;message='';refresh();
    });
    const importWav=button('Import filters',()=>select.click(),'om-link','M12 3v12m-5-5 5 5 5-5M3 15v4a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-4');
    const exp=button('Export filters',()=>{
      const a=document.createElement('a');
      a.download='Omniphony-'+layout.selectedOptions[0].text+'.json';
      a.href=URL.createObjectURL(new Blob([JSON.stringify({format:'CB1-Omniphony-1',count,bank})],{type:'application/json'}));
      a.click();setTimeout(()=>URL.revokeObjectURL(a.href),2000);
    });
    const start=button('New measurement',()=>{
      openDialog('Measure the room');
      session.append(row('Speaker',t(names[selected])),node('p',t('Select response.json and response.wav from an accepted Companion take, or a mono impulse response. Import the correction filters separately.')),
        group('om-room-actions',pickMeasure,capture));
    },'om-link','M8 6a4 4 0 0 1 8 0v6a4 4 0 0 1-8 0ZM4 11a8 8 0 0 0 16 0M12 19v3m-3 0h6');
    const guide=node('dialog','','om-dialog'),title=node('h2'),session=group('om-acoustic');
    const capture=button('Measure with microphone',()=>send('scan'),'om-main');
    const stop=button('Cancel',()=>endSession('',false,screen==='saved'));
    const close=button('',()=>stop.click(),'om-room-close','M5 5l14 14M19 5 5 19');
    close.setAttribute('aria-label',t('Close'));
    title.id='om-room-dialog-title';guide.setAttribute('aria-labelledby',title.id);
    guide.append(group('om-title',title,close),session);
    guide.oncancel=e=>{e.preventDefault();stop.click();};
    function openDialog(heading){
      title.textContent=t(heading);session.replaceChildren();
      stop.textContent=t('Cancel');stop.className='om-tool';
      if(!guide.open)guide.showModal();
      guide.scrollTop=0;
    }
    const list=button('Correction filters',()=>{
      openDialog('Correction filters');
      session.append(row('Format',(bank.rate/1000)+' kHz · '+layout.selectedOptions[0].text));
      for(const ch of channels){
        const align=bank.alignment?.[ch];
        const value=align?align.gain_db.toFixed(2)+' dB · '+align.delay_ms.toFixed(2)+' ms':
          bank.filters[ch]?channelNames[ch]||t('Filter'):t('No filter');
        session.append(row(ch,value));
      }
      const buttons=group('om-room-actions',stop);
      if(dirty){
        const confirm=button('Apply to next playback',()=>{guide.close();save();},'om-main');
        confirm.disabled=apply.disabled;buttons.append(confirm);
      }else stop.textContent=t('Done');
      session.append(buttons);
    },'om-link');
    list.setAttribute('aria-label',t('Correction filters'));
    let previousCurves=null,previousChart=0,microphone='';
    let waiting=false,active=false,job='',sequence=0,clock=0,screen='',savedWarning='',visible=false;
    const restricted=()=>!!bank?.alignment;
    const activePage=()=>live&&visible&&!document.hidden&&el.isConnected&&el.getClientRects().length!==0;
    function endSession(reason='',keepUndo=false,done=false){
      ++sequence;
      clearTimeout(clock);
      if(job&&!(keepUndo&&screen==='saved'))api('omniMeasure',{action:done?'done':'cancel',job}).catch(()=>{});
      if(screen==='review'&&previousCurves){companion=previousCurves;chart=previousChart;previousCurves=null;}
      job='';waiting=false;active=false;screen='';stop.disabled=false;
      session.replaceChildren();
      if(live&&reason){
        openDialog('Room correction');stop.textContent=t('Done');
        session.append(node('p',t(reason)),group('om-room-actions',stop));
      }else guide.close();
      if(live)refresh();
    }
    function onHide(){
      if(active&&!activePage()&&screen!=='saved'&&screen!=='review')endSession('Measurement stopped.');
    }
    const fail={
      'invalid-input':'Select an available microphone input.',
      'check-output':'Stop playback. Select a 48 kHz PCM output matching the speaker layout and check the volume.',
      'manual-controls':'Reset speaker gains, delays and crossover before measuring.',
      'invalid-or-stale-room':'Check the stored correction. No settings were changed.',
      'busy':'A measurement is already open.',
      'stale':'The setup has changed. Start again.'
    };
    document.addEventListener('visibilitychange',onHide);
    async function send(action,args={}){
      if(!activePage()||busy||dirty||waiting)return;
      if(action==='scan'&&active)return;
      waiting=true;
      stop.disabled=action==='apply'||action==='restore';
      const key=++sequence;
      clearTimeout(clock);
      if(action==='scan'){
        active=true;screen='scanning';controls();savedWarning='';
        openDialog('Measure the room');
        session.append(node('p',t('Looking for microphones…')),group('om-room-actions',stop));
      }
      try{
        // Retry only a read of this job. Never replay a sweep or a bank change.
        const request={action,...job?{job}:{},...args};
        let data;
        for(let attempt=0; ;++attempt){
          try{data=await api('omniMeasure',request);break;}
          catch(e){
            if(action!=='poll'||attempt>=2||!['owner-busy','owner-timeout'].includes(e.message))
              throw e;
            await new Promise(resolve=>setTimeout(resolve,100));
            if(key!==sequence||!activePage())return;
          }
        }
        if(key!==sequence||(!activePage()&&!['saved','restored'].includes(data.phase))){
          // endSession already cancelled any job known when this request started.
          if(data.job&&!request.job&&data.phase!=='saved')
            api('omniMeasure',{action:'cancel',job:data.job}).catch(()=>{});
          return;
        }
        job=data.job;waiting=false;
        if(!job||!data.phase)throw Error();
        showStep(data);
        if(['scanning','starting','recording'].includes(data.phase))
          clock=setTimeout(()=>send('poll'),450);
      }catch(e){
        if(key!==sequence)return;
        waiting=false;
        if(action==='apply'||action==='restore'){
          try{
            const last=await api('omniMeasure',{action:'resume'});
            if(key!==sequence)return;
            if(action==='apply'&&last.phase==='saved'&&last.job===job){showStep(last);return;}
            if(action==='restore'&&last.phase==='idle'){endSession(t('Reloading the current correction.'));load(count);return;}
          }catch{}
        }
        if(screen==='saved'){
          session.querySelector('.om-undo-error')?.remove();
          session.append(node('p',t(fail[e.message]||'Cannot restore the previous correction.'),'om-undo-error'));
        }else endSession(fail[e.message]||'Measurement unavailable. Check Kodi and the audio output.');
      }finally{if(key===sequence){waiting=false;stop.disabled=false;}}
    }
    function showStep(data){
      const phase=data.phase;
      const line=s=>session.append(node('p',s,'om-tip'));
      if(['starting','recording'].includes(phase)){
        const labels={prepare:'Preparing',input:'Opening input',check:'Checking the microphone',
          sweep:'Measuring',tail:'Listening for decay',save:'Saving',analyse:'Analysing'};
        const channel=Number.isInteger(data.channel)&&['sweep','tail','analyse'].includes(data.step)
          ?channels[data.channel]:null;
        if(screen!=='recording'){
          screen='recording';openDialog('Measuring');
          stop.textContent=t('Stop measurement');
          const progress=group('om-progress');progress.setAttribute('role','status');
          session.append(row('Installation',layout.selectedOptions[0].text),progress);
          line(t('Stay quiet during the sweep.'));
          session.append(group('om-room-actions',stop));
        }
        const progress=session.querySelector('.om-progress');
        const bar=node('progress');bar.setAttribute('aria-label',t('Measuring'));
        const pass=Number.isInteger(data.pass)?t('Pass')+' '+(data.pass+1)+' / 2':'';
        if(channel){
          bar.max=count;bar.value=data.channel+1;
        }
        progress.replaceChildren(row('Speaker',channel?t(names[channel]):'—'),bar,row('Status',[t(labels[data.step]||'Preparing'),pass].filter(Boolean).join(' · ')));
        return;
      }
      if(phase==='scanning')return;
      screen=phase;controls();
      if(phase==='devices'){
        const inputs=Object.keys(data.devices);
        if(!inputs.length)return endSession('No compatible microphone found. Connect a 48 kHz input or import a measurement.');
        openDialog('Measure the room');
        const mic=picker('Microphone'),channel=picker('Input channel');
        for(const name of inputs)mic.add(new Option(name,name));
        mic.onchange=()=>{
          channel.replaceChildren();
          for(let i=1;i<=data.devices[mic.value];i++)channel.add(new Option(String(i),String(i)));
        };
        mic.onchange();
        const prepare=button('Review setup',()=>send('prepare',{input:mic.value,channel:Number(channel.value),channels:count}),'om-main');
        session.append(node('p',t('Place the microphone at ear height at the main seat. Keep the amplifier volume constant.')),
          row('Microphone',mic),row('Input channel',channel),row('Installation',layout.selectedOptions[0].text),
          row('Sampling','48 kHz'),group('om-room-actions',stop,prepare));
        return;
      }
      if(phase==='armed'){
        openDialog('Review setup');
        microphone=data.input;
        session.append(row('Microphone',data.input+' · '+t('Channel')+' '+data.channel),row('Sampling','48 kHz'),
          row('Output',data.device+' · '+layout.selectedOptions[0].text),row('Kodi',data.volume+' %'));
        line(t('Place the microphone at the listening position. Two passes, −36 dBFS. Check your amplifier volume before starting.'));
        line(t('Confirm within 60 seconds. Keep this page open. Stop in Kodi cancels the measurement. Temporary recordings are deleted after analysis.'));
        if(!data.calibrated)line(t('No microphone calibration file. The result includes the microphone response.'));
        if(data.replace)savedWarning=t('Applying the proposal replaces every previous filter, including filters for skipped speakers.');
        const go=button('Start measurement',()=>send('start',{confirmed:true}),'om-main');
        session.append(group('om-room-actions',stop,go));
        return;
      }
      if(phase==='review'){
        openDialog('Proposed correction');
        session.append(row('Installation',data.device+' · '+layout.selectedOptions[0].text+' · 48 kHz'),row('Microphone',microphone),
          row('Speaker',speaker),plot);
        const rows=node('div','','om-align'),issues=new Set(data.warnings);
        for(const row of data.outputs){
          const id=row.output_id,target=data.targets[id];
          const item=node('div','');
          item.append(node('strong',id));
          if(target){
            item.append(node('span',target.gain_db.toFixed(2)+' dB'),node('span',target.delay_ms.toFixed(2)+' ms'),
              node('span',t('Headroom')+' '+Math.max(0,row.headroom_db).toFixed(2)+' dB'));
            for(const warning of row.warnings)issues.add(warning);
          }else{
            item.append(node('span',t('No filter')));
            issues.add(id+' · '+t(row.refusal));
          }
          rows.append(item);
        }
        session.append(rows);
        line(t('Review and apply within 15 minutes.'));
        if(savedWarning)line(savedWarning);
        const warnings=[...issues];
        const shown=warnings.filter(w=>!(w.startsWith('No microphone calibration: the correction')&&warnings.some(v=>v.startsWith('No microphone calibration: the treble'))) &&
            !(/^Designed from one position(?: only)?:/.test(w)&&warnings.some(v=>v.startsWith('Main seat only:'))));
        for(const warning of shown)line(t(warning));
        session.append(group('om-room-actions',stop,button('Apply correction',()=>send('apply',{confirmed:true}),'om-main')));
        previousCurves=companion;previousChart=chart;companion={};
        for(const curve of data.curves){
          if(data.targets[curve.output_id])companion[curve.output_id]={
            points:curve.curves,headroom:data.outputs.find(o=>o.output_id===curve.output_id).headroom_db
          };
        }
        selected=Object.keys(data.targets)[0]||selected;chart=0;
        refresh();
        return;
      }
      if(phase==='saved'||phase==='restored'){
        previousCurves=null;
        if(data.channels){count=data.channels;layout.value=String(count);}
        if(phase==='saved'){
          openDialog('Correction saved');
          session.append(row('Installation',layout.selectedOptions[0].text),row('Sampling','48 kHz'));
          line(t('Saved for next playback.'));
          line(t('You can restore the previous correction for 15 minutes. Stop playback first.'));
          stop.textContent=t('Done');stop.className='om-main';
          session.append(group('om-room-actions',button('Restore previous correction',()=>send('restore',{confirmed:true})),stop));
        }else endSession('Previous correction restored.');
        load(count);
        return;
      }
      const why={timing:'The audio clock was interrupted. No correction was applied.',space:'Not enough temporary storage.',changed:'Audio output or volume changed.',
        expired:'Measurement stopped.',cancelled:'Measurement stopped.',silence:'No microphone signal. Check the input and microphone power.',
        capture:data.captureFlags===8?'Microphone timing was interrupted. Repeat the measurement.':
          'The microphone signal was interrupted. Check the input.',clipping:'Microphone clipping. Lower the input gain.',
        references:'Sweep references were unclear. Check speaker routing and microphone position, then measure again.',
        qualification:'Companion declined this measurement. No correction was applied.'};
      endSession(why[data.reason]||why[phase]||'Measurement failed. No settings were changed.');
    }
    const canvas=node('canvas'),caption=node('p'),legend=group('om-key');
    const plot=group('om-plot',legend,canvas,caption);
    const device=node('b'),filterCount=node('b'),measurement=node('small'),filterNote=node('small'),summary=node('b');
    const actions=group('om-room-actions',exp,remove,revert,apply);
    const external=row('External filters',importWav);
    const overview=group('om-overview',group('om-title',node('h2',t('Room correction')),layout),
      row('Installation',device),row('Correction filters',list,filterNote),
      row('Measurements',start,measurement),external,actions,state,result);
    const chartTitle=group('om-title',node('h2',t('Frequency response')),speaker);
    const inspect=button('Measurements and 3D decay',()=>openAnalysis(true),'om-tool','M3 3v17h18M5 15l4-7 5 5 7-9');
    const back=button('Back to correction',()=>openAnalysis(false),'om-tool','M15 5l-7 7 7 7');
    const reset=button('Recenter',()=>{angle=0;draw();},'om-link','M4 4v6h6M4 10a8 8 0 1 1 1 7');
    const hint=node('p'),channelSlot=row('Speaker',speaker),sourceSlot=row('Source',source);
    const sampling=node('b'),position=node('b'),positionSlot=row('Position',position);
    const windowSlot=row('Window',duration),smoothSlot=row('Smoothing',smooth);
    const analysis=group('om-analysis',node('h2',t('Room measurements')),row('Installation',summary),channelSlot,positionSlot,
      windowSlot,smoothSlot,row('Sampling',sampling),sourceSlot,node('p',t('Use a measured impulse to analyse room decay. Movie audio cannot measure reverberation.'),'om-tip'));
    const controlsBar=group('om-room-actions',hint,reset);
    const main=group('om-room-main',chartTitle,plot,inspect);
    const analysisTitle=group('om-title',node('h2',t('Acoustic analysis')),graph);
    const space=group('om-room-grid',overview,analysis,main);
    const installation=node('b'),output=node('b');
    const rail=group('om-room-rail',group('',node('small',t('Installation')),installation),group('',node('small',t('Filtering')),filterCount),group('',node('small',t('Output')),output));
    el.replaceChildren(select,measurements,back,space,rail,guide);
    positionPlot();controls();
    graph.onchange=()=>{chart=Number(graph.value);configurePlot();};
    source.onchange=configurePlot;
    duration.onchange=smooth.onchange=draw;
    smooth.selectedIndex=1;
    function openAnalysis(on){
      analysing=on;
      chart=on&&sourceData[selected]?5:0;
      graph.value=String(chart);
      refresh();
      window.scrollTo(0,0);
      (on?graph:inspect).focus({preventScroll:true});
    }
    function positionPlot(){
      if(screen==='review')return;
      overview.hidden=rail.hidden=inspect.hidden=analysing;
      analysis.hidden=back.hidden=controlsBar.hidden=!analysing;
      space.classList.toggle('om-analysing',analysing);
      const slot=analysing?channelSlot:chartTitle;
      if(speaker.parentElement===slot&&plot.parentElement===main)return;
      slot.append(speaker);
      main.replaceChildren(analysing?analysisTitle:chartTitle,plot,analysing?controlsBar:inspect);
    }
    function inform(){
      if(!bank)return;
      const name=layout.selectedOptions[0].text;
      const active=status?.active===1&&status?.room&&Number(status.room)===Number(stored?.revision)&&status.renderChannels===count;
      state.textContent=active?name+' · '+t('Room correction active'):
        status?.roomChannels!==count?t('Requires the matching Kodi speaker layout. Headphones bypass room correction.'):
        t('Saved filters take effect when the next speaker stream opens.');
      if(bank&&!status?.roomDevice&&bank.filters&&Object.keys(bank.filters).length)
        state.textContent=t('Open a matching multichannel PCM output in Kodi to enable correction.');
      const route=status?.roomChannels===count?status?.roomDevice:'';
      setText(device,[route,name].filter(Boolean).join(' · '));
      setText(installation,[bank.device,name].filter(Boolean).join(' · '));
      setText(output,route||'—');
      result.textContent=message;
      controls();
    }
    function setText(el,text){
      if(el.textContent!==text)el.textContent=text;
    }
    function sameOutput(){
      const key=value=>String(value||'').replace(/^(ALSA:.*),AES3=0x[0-9a-fA-F]{2}$/,'$1');
      return key(bank.device)===key(status?.roomDevice);
    }
    function controls(){
      const loaded=!!bank&&!busy;
      layout.disabled=active||busy||dirty;
      capture.disabled=!loaded||dirty;
      external.hidden=exp.hidden=restricted();
      for(const b of [start,importWav,pickMeasure,exp,list,inspect])b.disabled=active||!loaded;
      speaker.hidden=!bank;speaker.disabled=!loaded;
      revert.hidden=!!bank&&!dirty;apply.hidden=!dirty;
      revert.disabled=busy||(!dirty&&loaded);apply.disabled=!loaded||!dirty||(Object.keys(bank.filters).length>0&&
        (!status?.roomDevice||status.roomChannels!==count||!sameOutput()));
      setText(remove,t(restricted()?'Remove correction':'Remove filter'));
      remove.hidden=!restricted()&&!bank?.filters[selected];
      remove.disabled=active||!loaded||remove.hidden;
    }
    async function load(n){
      busy=true;controls();
      try{
        const data=await api('omniRoom',{channels:n});
        if(!live)return;
        if(!data.bank||!data.channels?.length)throw Error();
        count=n;channels=data.channels;stored=data.bank;bank=structuredClone(stored);
        dirty=false;message='';channelNames={};sourceData={};companion={};selected=channels[0];
      }catch{message=t('Cannot read room correction.');layout.value=String(count);}
      finally{busy=false;if(live)refresh();}
    }
    async function save(){
      if(!dirty||busy||!bank||active)return;
      busy=true;controls();
      try{
        const data=await api('omniSaveRoom',{channels:count,bank});
        if(!live)return;
        if(!data.bank)throw Error();
        stored=data.bank;bank=structuredClone(stored);dirty=false;
        message=t('Saved for next playback.');
      }catch{message=t('Filters not saved. Check the files or reload the current settings.');}
      finally{busy=false;if(live)refresh();}
    }
    async function importFiles(files,measurement){
      if(!files.length||!bank||busy)return;
      busy=true;controls();
      try{
        if(files.length>count+2||files.some(f=>f.size>4000000))throw Error();
        const next=structuredClone(bank),names={...channelNames};
        const manifests=files.filter(f=>/\.json$/i.test(f.name)&&f.name!=='room-correction-curves.json');
        if(manifests.length>1)throw Error();
        const manifest=manifests.length?JSON.parse(await manifests[0].text()):null;
        const batch=files.filter(f=>/\.wav$/i.test(f.name)),used=new Set();
        if(measurement){
          const file=batch[0];
          if(batch.length!==1||manifest&&(manifest.response_file!==file.name||
             String(manifest.output_id).toUpperCase()!==selected))throw Error();
          delete companion[selected];sourceData[selected]={...readWav(await file.arrayBuffer(),manifest),name:file.name};
          message='';guide.close();return;
        }
        if(batch.some(f=>/^(response|recording)\.wav$/i.test(f.name)))throw Error();
        const curvesFile=files.find(f=>f.name==='room-correction-curves.json');
        const curves=curvesFile?JSON.parse(await curvesFile.text()):[];
        if(!Array.isArray(curves)||curves.length>count||curvesFile&&!manifest?.outputs)throw Error();
        const companionData=manifest?{}:{...companion};
        const skipped=[];
        if(manifest?.format==='CB1-Omniphony-1'){
          if(manifest.count!==count||batch.length||!manifest.bank?.rate||!manifest.bank.filters)throw Error();
          next.filters={};next.rate=manifest.bank.rate;
          for(const [ch,value] of Object.entries(manifest.bank.filters)){
            if(!channels.includes(ch)||typeof value!=='string'||value.length>1900000)throw Error();
            const samples=unpack(value);
            if(!samples.length||!samples.every(v=>Number.isFinite(v)&&Math.abs(v)<=4)||pack(samples)!==value)throw Error();
            next.filters[ch]=value;names[ch]=manifests[0].name;
          }
        }else{
          if(!batch.length||manifest&&!Array.isArray(manifest.outputs))throw Error();
          if(manifest){
            if(manifest.schema_version!==1||manifest.outputs.some(r=>r.file&&!batch.find(f=>f.name===r.file)))throw Error();
            if(new Set(manifest.outputs.map(r=>r.output_id)).size!==manifest.outputs.length||
                manifest.outputs.filter(r=>r.file).length!==batch.length)throw Error();
            for(const r of manifest.outputs)if(r.refusal)skipped.push(r.output_id);
            next.filters={};
          }
          for(const file of batch){
            const row=manifest?.outputs.find(x=>x.file===file.name);
            if(manifest&&(!row||row.refusal))throw Error();
            const label=String(row?.output_id||file.name.split('.')[0]).toUpperCase();
            const key=({L:'FL',R:'FR',FC:'C',LS:'SL',RS:'SR',LB:'BL',RB:'BR'})[label]||label;
            const ch=channels.includes(key)?key:batch.length===1&&!manifest?selected:'';
            if(!channels.includes(ch)||used.has(ch))throw Error();
            used.add(ch);
            const {data,rate}=readWav(await file.arrayBuffer());
            if(row&&(row.sample_rate!==rate||row.taps!==data.length||!Number.isFinite(row.headroom_db)))throw Error();
            delete companionData[ch];
            if(row){
              const points=curves.find(q=>q.output_id===row.output_id)?.curves;
              if(curvesFile){
                const x=points?.frequency_hz;
                if(!Array.isArray(x)||x.length<2||x.length>65536||
                  !x.every((f,i)=>Number.isFinite(f)&&f>=0&&(!i||f>x[i-1])))throw Error();
                for(const key of ['target_db','measured_db','predicted_db','filter_db','correction_db']){
                  if(!Array.isArray(points[key])||points[key].length!==x.length||!points[key].every(Number.isFinite))throw Error();
                }
              }
              companionData[ch]={points,headroom:row.headroom_db};
            }
            {
              if(Object.keys(next.filters).some(k=>k!==ch)&&next.rate!==rate)throw Error();
              next.filters[ch]=pack(data);next.rate=rate;names[ch]=file.name;
            }
          }
        }
        if(JSON.stringify(next).length>1900000)throw Error();
        if(!status?.roomDevice||status.roomChannels!==count)throw Error('route');
        if(!manifest&&Object.keys(bank.filters).length&&!sameOutput())throw Error('route');
        next.device=status.roomDevice;
        bank=next;dirty=true;channelNames=names;selected=[...used][0]||selected;
        companion=companionData;message=skipped.length?t('No filter')+' · '+skipped.join(', '):'';guide.close();
      }catch(e){guide.close();message=t(e.message==='route'?'Open a matching multichannel PCM output in Kodi to enable correction.':'Check channel names, sample rates and mono WAV files.');}
      finally{busy=false;select.value='';measurements.value='';if(live)refresh();}
    }
    select.onchange=()=>importFiles(Array.from(select.files),false);
    measurements.onchange=()=>importFiles(Array.from(measurements.files),true);
    function refresh(){
      positionPlot();controls();inform();
      if(!bank){result.textContent=message;draw();return;}
      const reviewing=screen==='review',ir=reviewing?null:sourceData[selected];
      const raw=!reviewing&&bank.filters[selected]?unpack(bank.filters[selected]):null;
      const keys=Object.keys(bank.filters);
      speaker.replaceChildren();
      for(const ch of channels){
        const filter=reviewing?!!companion[ch]:!!bank.filters[ch];
        const name=t(names[ch]||ch);
        const option=new Option(name,ch);
        option.title=[ch,filter?t(reviewing?'Proposed':'Filter'):t('Unfiltered'),!reviewing&&sourceData[ch]?t('Measured'):''].filter(Boolean).join(' · ');
        speaker.add(option);
      }
      speaker.value=selected;
      list.textContent=filterCount.textContent=keys.length?keys.length+' / '+channels.length+' FIR':t('No filter');
      filterNote.textContent=raw?[selected,bank.rate/1000+' kHz',raw.length+' '+t('taps')].join(' · '):t('One FIR impulse per channel');
      measurement.textContent=[selected,ir?ir.stored?.microphone_id||ir.name:t('No measurement')].join(' · ');
      summary.textContent=layout.selectedOptions[0].text;
      series=[];
      function add(input,rate,name,colour,stored){
        const signal=stored?.signal;
        const low=Math.max(20,Number.isFinite(signal?.start_hz)?signal.start_hz:20);
        const high=Math.min(20000,rate/2,Number.isFinite(signal?.end_hz)?signal.end_hz:20000);
        const anchor=stored?.anchor_frame??0;
        series.push({input,rate,name:t(name),colour,low,high,anchor,...response(input,rate,anchor)});
      }
      if(ir)add(ir.data,ir.rate,'Measured','--scope-input',ir.stored);
      if(raw)add(raw,bank.rate,'Filter','#cca2ff');
      const aux=companion[selected],points=aux?.points;
      if(points){
        const extra=[['measured_db','Measured','--scope-input'],['predicted_db','Predicted','--green'],['target_db','Target','#ffcc7b']];
        if(reviewing)extra.push(['filter_db','Filter','#cca2ff']);
        for(const [key,name,colour] of extra)
          series.push({db:points[key],freq:points.frequency_hz,rate:reviewing?48000:bank.rate,name:t(name),colour,dashed:key==='target_db'});
      }else if(ir&&raw){
        const a=series[0],h=series[1];
        const step=a.rate*h.n/(a.n*h.rate);
        const prediction=a.db.map((v,i)=>{
          const k=Math.min(i*step,h.db.length-1),lo=Math.floor(k);
          return v+h.db[lo]+(k-lo)*(h.db[Math.ceil(k)]-h.db[lo]);
        });
        series.push({db:prediction,rate:a.rate,n:a.n,name:t('Predicted'),colour:'--green',low:a.low,high:Math.min(a.high,h.high)});
      }
      caption.textContent=raw?(channelNames[selected]||selected)+'   ·   '+t('Maximum gain')+' '+maxdb(series.find(s=>s.input===raw).db).toFixed(1)+' dB':'';
      if(aux)caption.textContent+=(caption.textContent?'   ·   ':'')+'Companion · '+t('Required headroom')+' '+Math.max(0,aux.headroom).toFixed(1)+' dB';
      const prev=source.value;
      source.replaceChildren();
      for(const [i,s] of series.entries()){
        if(!s.input)continue;
        source.add(new Option(s.input===ir?.data?ir.stored?.microphone_id||ir.name:s.name,String(i)));
      }
      if(source.options[prev])source.value=prev;
      position.textContent=ir?.stored?.position_id==='main-seat'?t('Main seat'):ir?.stored?.position_id||'';
      configurePlot();
    }
    function configurePlot(){
      if(chart===5)source.selectedIndex=0;
      const s=series[Number(source.value)];
      source.disabled=source.length<2||chart===5;
      sourceSlot.hidden=!s?.input;
      positionSlot.hidden=!position.textContent||source.selectedIndex!==0;
      sampling.textContent=s?.rate?+(s.rate/1000).toFixed(3)+' kHz':'—';
      const ms=s?.input?(s.input.length-s.anchor-(chart===5?1:0))*1000/s.rate:0;
      const prev=duration.value;
      duration.replaceChildren(new Option(t('Full length'),'0'));
      for(const n of [50,100,250,500,750,1000])if(n<ms)duration.add(new Option(n+' ms',String(n)));
      duration.value=Number(prev)<ms?prev:'0';
      if(duration.selectedIndex<0)duration.selectedIndex=0;
      windowSlot.hidden=![1,3,4,5].includes(chart)||!ms;
      smoothSlot.hidden=![0,2,5].includes(chart);
      caption.hidden=analysing;
      reset.hidden=chart!==5;
      legend.hidden=analysing;
      canvas.classList.toggle('om-waterfall',chart===5);
      canvas.tabIndex=chart===5?0:-1;
      canvas.setAttribute('aria-label',t(sections[chart])+' · '+selected);
      draw();
    }
    let drag=null;
    canvas.onpointerdown=e=>{
      if(chart!==5)return;
      drag={x:e.clientX,angle};canvas.setPointerCapture(e.pointerId);
    };
    canvas.onlostpointercapture=()=>{drag=null;};
    function rotate(value){angle=Math.max(-1,Math.min(1,value));draw();}
    canvas.onpointermove=e=>{if(drag)rotate(drag.angle+3*(e.clientX-drag.x)/canvas.clientWidth);};
    canvas.onkeydown=e=>{
      if(chart!==5||!['ArrowLeft','ArrowRight'].includes(e.key))return;
      e.preventDefault();rotate(angle+(e.key==='ArrowRight'?.1:-.1));
    };
    function draw(){
      if(!canvas.clientWidth||!live)return;
      const w=canvas.clientWidth,h=canvas.clientHeight,r=Math.min(2,window.devicePixelRatio||1);
      const ctx=canvas.getContext('2d');
      canvas.width=Math.round(w*r);canvas.height=Math.round(h*r);ctx.scale(r,r);
      const css=getComputedStyle(el),muted=css.getPropertyValue('--muted'),grid=css.getPropertyValue('--line');
      const accent=css.getPropertyValue('--green'),ink=css.getPropertyValue('--text');
      const colour=s=>s.colour.startsWith('--')?css.getPropertyValue(s.colour):s.colour;
      const s=series[Number(source.value)];
      const detail=analysing&&screen!=='review';
      const shown=detail?(s?.input?[s]:[]):series;
      const smoothing=detail?[0,1/12,1/6][smooth.selectedIndex]:0;
      const ms=Number(duration.value)||(s?.input?(s.input.length-s.anchor)*1000/s.rate:0);
      const narrow=w<470;
      ctx.font=(narrow?'12':'14')+'px "Segoe UI",sans-serif';ctx.textBaseline='middle';
      function label(text,x,y,align='center',color=muted){
        ctx.textAlign=align;ctx.fillStyle=color;ctx.fillText(text,x,y);
      }
      function rule(x,y,u,v){
        ctx.beginPath();ctx.moveTo(x,y);ctx.lineTo(u,v);ctx.strokeStyle=grid;ctx.stroke();
      }
      function headings(left,right,x){
        ctx.save();ctx.font='600 '+(narrow?13:15)+'px "Segoe UI",sans-serif';
        const start=Math.min(x,Math.max(0,w-ctx.measureText(left+right).width-22));
        label(left,start,20,'left',ink);label(right,w-10,20,'right');ctx.restore();
      }
      function empty(){
        ctx.fillStyle=muted;ctx.textAlign='center';
        const prompt=t(detail?'Import an impulse response for this view.':'No measurement or filter');
        const size=Math.min(w,ctx.measureText(prompt).width+18);
        ctx.clearRect((w-size)/2,h/2-12,size,24);
        ctx.fillText(prompt,w/2,h/2,w-24);
      }
      legend.replaceChildren(...shown.map(s=>{
        const item=node('span',s.name);item.style.setProperty('--swatch',shown.length===1?accent:colour(s));
        if(s.dashed)item.className='om-target';return item;
      }));
      hint.textContent=s?.input?selected+' · '+source.selectedOptions[0].text:'';
      if(chart===5){
        if(!sourceData[selected]||s?.input!==sourceData[selected].data){empty();return;}
        const cache=ms+'/'+smoothing;
        if(s.cache!==cache){s.water=waterfall(s,ms,smoothing);s.cache=cache;}
        if(!s.water){empty();return;}
        const {rows,low,end,duration:time}=s.water;
        hint.textContent=t('Drag to rotate')+' · '+low+'–'+end+' Hz · '+t('Relative level')+' (dB)';
        const left=narrow?44:65,foot=h-46,room=w-left-(narrow?43:53);
        const depthX=room*(.28+angle*.14),depthY=(foot-56)*(.5-angle*.09);
        const width=room-depthX,height=foot-56-depthY;
        const X=(x,z)=>left+width*x+depthX*z,Y=(y,z)=>foot-height*y-depthY*z;
        headings(t('Relative level'),t('Time after impulse'),left);
        for(let i=0;i<=4;i++){
          const y=i/4;
          rule(left,Y(y,0),X(0,1),Y(y,1));rule(X(0,1),Y(y,1),X(1,1),Y(y,1));
          label(i*10-40,left-12,Y(y,0),'right');
        }
        label('dB',left-12,Y(1,0)-23,'right');
        const ticks=[low,30,40,50,63,80,100,125,160,200,250,end];
        let last=-Infinity;
        for(const f of ticks){
          if(f<low||f>end)continue;
          const x=Math.log(f/low)/Math.log(end/low);
          if(X(x,0)-last<27||f!==end&&X(1,0)-X(x,0)<27)continue;
          last=X(x,0);rule(last,foot,X(x,1),Y(0,1));label(f,last,foot+17);
        }
        for(let i=0;i<=5;i++){
          const z=i/5;
          rule(X(0,z),Y(0,z),X(1,z),Y(0,z));
          label((z*time).toFixed(time<10?2:0),X(1,z)+10,Y(0,z),'left');
        }
        label('Hz',X(1,0),h-9);label('ms',w-20,Y(0,1)-24);
        for(let j=rows.length-1;j>=0;j--){
          const z=j/(rows.length-1),row=rows[j];
          const color='rgb('+Math.round(104+11*z)+','+Math.round(236-58*z)+','+Math.round(167+85*z)+')';
          ctx.beginPath();
          row.forEach((v,i)=>ctx.lineTo(X(i/(row.length-1),z),Y(v,z)));
          ctx.strokeStyle=color;ctx.lineWidth=j?1.25:2.5;ctx.globalAlpha=j%5?.72:.97;ctx.stroke();
          ctx.lineTo(X(1,z),Y(0,z));ctx.lineTo(X(0,z),Y(0,z));
          ctx.fillStyle=css.getPropertyValue('--bg');ctx.globalAlpha=.35;ctx.fill();
          ctx.fillStyle=color;ctx.globalAlpha=.036;ctx.fill();
        }
        return;
      }
      const hz=[0,2,6].includes(chart);
      const left=narrow?38:55,right=w-(narrow?17:28),top=detail?55:38,foot=h-(narrow?34:49);
      const ww=right-left,hh=foot-top;
      let lo=-15,hi=15,ticks=6;
      if(chart===0&&shown.length){
        const peak=Math.max(...shown.map(q=>maxdb(q.db)));
        hi=Math.max(15,Math.ceil(peak/5)*5);
        lo=Math.min(-15,...shown.map(q=>Math.ceil(maxdb(q.db)/5)*5-15));
        ticks=(hi-lo)/5;
        if(ticks>8){const step=ticks>14?20:10;ticks=Math.ceil((hi-lo)/step);lo=hi-ticks*step;}
      }
      if(chart===1){lo=-1;hi=1;ticks=2;}
      if(chart===2){lo=-20;hi=Math.max(40,Math.ceil(ms*.6/20)*20);ticks=3;}
      if(chart===3||chart===4){lo=-70;hi=0;ticks=7;}
      if(chart===6&&s?.input&&s.high>s.low){
        s.arrival??=arrival(s);
        lo=0;hi=Math.max(50,Math.ceil(Math.max(...s.arrival.map(p=>p[1]))/10)*10);ticks=5;
      }
      const X=f=>left+ww*Math.log10(f/20)/3;
      const Y=v=>Math.min(foot,Math.max(top,foot-hh*(v-lo)/(hi-lo)));
      if(detail)headings(t(['Response · dB','Normalized amplitude','Delay · ms','Relative level · dB','Relative level · dB','','Arrival · ms'][chart]),t(hz?'Frequency · Hz':'Time · ms'),left);
      else{label('dB',6,11,'left');label('Hz',right,h-8);}
      if(!shown.length&&detail){empty();return;}
      for(let i=0;i<=ticks;i++){
        const val=lo+(hi-lo)*i/ticks,y=Y(val);rule(left,y,right,y);
        label((!detail&&val>0?'+':'')+Math.round(val),left-9,y,'right');
      }
      if(hz){
        const frequencies=narrow?[20,50,100,250,500,1000,2500,5000,20000]:
          detail?[20,50,100,200,500,1000,2000,5000,10000,20000]:[20,40,80,150,300,600,1000,2000,5000,10000,20000];
        for(const f of frequencies){
          rule(X(f),top,X(f),foot);
          label(f>=1000?f/1000+'k':f,X(f),foot+16);
        }
      }else{
        const steps=narrow?4:5;
        for(let i=0;i<=steps;i++){
          const x=left+ww*i/steps;rule(x,top,x,foot);
          label((ms*i/steps).toFixed(ms<1?3:ms<10?1:0),x,foot+17);
        }
      }
      if(!shown.length){empty();return;}
      for(const q of shown){
        ctx.lineWidth=detail?1.7:2.2;ctx.strokeStyle=detail||shown.length===1?accent:colour(q);ctx.beginPath();
        ctx.setLineDash(q.dashed?[7,6]:[]);
        ctx.globalAlpha=shown.length>1&&q.colour==='--scope-input'?.55:1;
        if(q.freq){
          for(let k=0;k<q.freq.length;++k){
            const f=q.freq[k];if(f<20||f>20000)continue;
            ctx.lineTo(X(f),Y(q.db[k]));
          }
        }else if(chart===6){
          q.arrival?.forEach(([f,y])=>ctx.lineTo(X(f),Y(y)));
        }else if(hz){
          const values=chart===2?q.delay:q.db;
          const half=2**(smoothing/2);
          for(let px=0;px<=ww;px++){
            const f=20*1000**(px/ww);
            if(f<q.low||f>q.high)continue;
            const bin=f*q.n/q.rate;
            const first=Math.max(1,Math.round(bin/half)),last=Math.max(first,Math.min(values.length-1,Math.round(bin*half)));
            let y=0;
            for(let k=first;k<=last;k++)y+=values[k];
            ctx.lineTo(left+px,Y(y/(last-first+1)));
          }
        }else{
          const input=q.input.subarray(q.anchor);
          const length=input.length,limit=Math.min(length,Math.round(ms*q.rate/1000));
          const peak=input.reduce((v,k)=>Math.max(v,Math.abs(k)),0);
          if(chart===4&&!q.decay){
            // Schroeder energy decay of the actual impulse.
            let energy=0;q.decay=new Float64Array(length);
            for(let i=length-1;i>=0;i--)q.decay[i]=energy+=input[i]*input[i];
          }
          for(let px=0;px<=ww;px++){
            const i=Math.min(limit-1,Math.floor(px*limit/ww));
            const j=Math.min(limit,Math.max(i+1,Math.floor((px+1)*limit/ww)));
            let y;
            if(chart===4)y=10*Math.log10(Math.max(1e-8,q.decay[i]/q.decay[0]));
            else {
              y=0;
              for(let k=i;k<j;k++)if(Math.abs(input[k])>Math.abs(y))y=input[k];
              y/=peak;
              if(chart===3)y=20*Math.log10(Math.max(.00001,Math.abs(y)));
            }
            ctx.lineTo(left+px,Y(y));
          }
        }
        ctx.stroke();
      }
    }
    const observer=new ResizeObserver(()=>draw());
    observer.observe(canvas);
    let begun=false;
    link={
      dispose(){live=false;document.removeEventListener('visibilitychange',onHide);endSession('',true);observer.disconnect();},
      update(s,show){
        visible=show;onHide();status=s;
        if(!begun&&show){begun=true;count=[2,3,6,8].includes(status.roomChannels)?status.roomChannels:6;layout.value=String(count);load(count).then(async()=>{
            const key=sequence;
            try{
              const last=await api('omniMeasure',{action:'resume'});
              if(key!==sequence||!activePage()||active||dirty||last.phase!=='saved'||!last.job)return;
              job=last.job;active=true;showStep(last);
            }catch{}
          });}
        else inform();
      }
    };
  }
  return {mount,update:(s,on)=>link?.update(s,on),dispose:()=>link?.dispose()};
})();
