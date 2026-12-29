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
  function response(input,rate) {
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
      delay[k]=-1000*Math.atan2(b[k]*a[k-1]-a[k]*b[k-1],a[k]*a[k-1]+b[k]*b[k-1])*n/(2*Math.PI*rate);
    }
    return {db,delay,rate,n};
  }
  const maxdb=series=>series.reduce((a,b)=>Math.max(a,b),-150);
  let link;
  function mount(el,{api,t,notice}){
    link?.dispose();
    let live=true,bank=null,stored=null,channels=[],count=6,selected='FL',busy=false,status=null;
    let companion={},dirty=false,series=[],chart=0,message='',sourceData={},channelNames={};
    const sections=['Frequency response','Impulse','Group delay','Envelope','Decay'];
    const $=s=>el.querySelector(s);
    const node=(name,text,style='')=>{
      const v=document.createElement(name);v.textContent=text;v.className=style;return v;
    };
    const button=(label,fn,style='om-action')=>{
      const b=node('button',t(label),style);b.type='button';b.onclick=fn;return b;
    };
    const header=node('div','','om-head'),buttons=node('div','','om-tools'),space=node('div','','om-room-grid');
    const layout=node('select','');
    layout.setAttribute('aria-label',t('Render layout'));
    for(const n of [6,8])layout.add(new Option(n===6?'5.1':'7.1',String(n)));
    layout.onchange=()=>load(Number(layout.value));
    const headline=node('h2',t('Room correction')),state=node('p','');
    state.setAttribute('role','status');
    header.append(headline,layout);
    const guide=node('div','','om-guide');
    guide.hidden=true;
    const intro=node('p',t('Select response.json and response.wav from an accepted Companion take, or a mono impulse response. Import the correction filters separately.'));
    const select=node('input',''); select.type='file';select.multiple=true;select.accept='.json,.wav';select.hidden=true;
    const grid=node('div','','om-room-side'),views=node('div','','om-room-main'),tabs=node('div','','om-tabs');
    const canvas=node('canvas',''),caption=node('p',''),subtitle=node('h2',''),result=node('p','');
    const measurements=node('input',''); measurements.type='file';measurements.multiple=true;measurements.accept='.json,.wav';measurements.hidden=true;
    const pickMeasure=button('Import measurement',()=>measurements.click());
    const apply=button('Apply to next playback',()=>save());
    const revert=button('Discard changes',()=>load(count));
    const remove=button('Remove filter',()=>{
      if(!bank||!bank.filters[selected])return;
      delete bank.filters[selected];delete companion[selected];delete channelNames[selected];dirty=true;message='';refresh();
    });
    const importWav=button('Import filters',()=>select.click());
    const exp=button('Export filters',()=>{
      const a=document.createElement('a');
      a.download='Omniphony-'+layout.selectedOptions[0].text+'.json';
      a.href=URL.createObjectURL(new Blob([JSON.stringify({format:'CB1-Omniphony-1',count,bank})],{type:'application/json'}));
      a.click();setTimeout(()=>URL.revokeObjectURL(a.href),2000);
    });
    const start=button('New measurement',()=>{
      guide.hidden=!guide.hidden;
      start.setAttribute('aria-expanded',!guide.hidden);
    });
    guide.append(intro,pickMeasure,measurements);
    buttons.append(start,importWav,exp,select);
    sections.forEach((s,i)=>tabs.append(button(s,()=>{chart=i;draw();},'')));
    const legend=node('div','','om-key');
    views.append(subtitle,tabs,canvas,legend,caption);
    space.append(grid,views);
    const actions=node('div','','om-tools');actions.append(apply,remove,revert);
    el.replaceChildren(header,state,buttons,guide,space,actions,result);
    function inform(){
      if(!bank)return;
      const name=layout.selectedOptions[0].text;
      const active=status?.active===1&&status?.room&&Number(status.room)===Number(stored?.revision)&&status.renderChannels===count;
      state.textContent=active?name+' · '+t('Room correction active'):
        status?.roomChannels!==count?t('Requires the matching Kodi speaker layout. Headphones bypass room correction.'):
        t('Saved filters take effect when the next speaker stream opens.');
      if(bank&&!status?.roomDevice&&bank.filters&&Object.keys(bank.filters).length)
        state.textContent=t('Open a matching multichannel PCM output in Kodi to enable correction.');
      result.textContent=message;
      controls();
    }
    function controls(){
      const loaded=!!bank&&!busy;
      layout.disabled=busy||dirty;
      for(const b of [start,importWav,pickMeasure,exp])b.disabled=!loaded;
      for(const b of grid.querySelectorAll('button'))b.disabled=!loaded;
      revert.disabled=busy||(!dirty&&loaded);apply.disabled=!loaded||!dirty||(Object.keys(bank.filters).length>0&&
        (!status?.roomDevice||status.roomChannels!==count||bank.device!==status.roomDevice));
      remove.disabled=!loaded||!bank.filters[selected];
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
      if(!dirty||busy||!bank)return;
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
          delete companion[selected];sourceData[selected]=readWav(await file.arrayBuffer(),manifest);
          message='';guide.hidden=true;return;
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
        if(!manifest&&Object.keys(bank.filters).length&&bank.device!==status.roomDevice)throw Error('route');
        next.device=status.roomDevice;
        bank=next;dirty=true;channelNames=names;selected=[...used][0]||selected;
        companion=companionData;message=skipped.length?t('No filter')+' · '+skipped.join(', '):'';guide.hidden=true;
      }catch(e){message=t(e.message==='route'?'Open a matching multichannel PCM output in Kodi to enable correction.':'Check channel names, sample rates and mono WAV files.');}
      finally{busy=false;select.value='';measurements.value='';if(live)refresh();}
    }
    select.onchange=()=>importFiles(Array.from(select.files),false);
    measurements.onchange=()=>importFiles(Array.from(measurements.files),true);
    function refresh(){
      controls();inform();
      if(!bank){result.textContent=message;return;}
      grid.replaceChildren();
      for(const ch of channels){
        const b=button(ch,()=>{selected=ch;refresh();},'om-room-channel');
        b.setAttribute('aria-pressed',selected===ch);
        b.append(node('span',bank.filters[ch]?t('Filter'):t('Unfiltered')));
        if(sourceData[ch])b.append(node('i','●'));
        grid.append(b);
      }
      const raw=bank.filters[selected]?unpack(bank.filters[selected]):null, ir=sourceData[selected];
      subtitle.textContent=selected+'   ·   '+(raw?bank.rate+' Hz  ·  '+raw.length+' '+t('taps'):t('Unfiltered'));
      series=[];
      function add(input,rate,name,colour){
        series.push({input,rate,name:t(name),colour,...response(input,rate)});
      }
      if(ir)add(ir.data,ir.rate,'Measured','#7ecbff');
      if(raw)add(raw,bank.rate,'Filter','#ffcc7b');
      const aux=companion[selected],points=aux?.points;
      if(points){
        const extra=[['measured_db','Measured','#7ecbff'],['target_db','Target','#c2adff'],['predicted_db','Predicted','var(--green)']];
        for(const [key,name,colour] of extra)
          series.push({db:points[key],freq:points.frequency_hz,rate:bank.rate,name:t(name),colour});
      }else if(ir&&raw){
        const a=series[0],h=series[1];
        const step=a.rate*h.n/(a.n*h.rate);
        const prediction=a.db.map((v,i)=>{
          const k=Math.min(i*step,h.db.length-1),lo=Math.floor(k);
          return v+h.db[lo]+(k-lo)*(h.db[Math.ceil(k)]-h.db[lo]);
        });
        series.push({db:prediction,rate:a.rate,n:a.n,name:t('Predicted'),colour:'var(--green)'});
      }
      caption.textContent=raw?(channelNames[selected]||selected)+'   ·   '+t('Maximum gain')+' '+maxdb(series.find(s=>s.input===raw).db).toFixed(1)+' dB':'';
      if(aux)caption.textContent+='   ·   Companion '+t('Required headroom')+' '+Math.max(0,aux.headroom).toFixed(1)+' dB';
      draw();
    }
    function draw(){
      if(!canvas.clientWidth||!live)return;
      const w=canvas.clientWidth,h=canvas.clientHeight,r=Math.min(2,window.devicePixelRatio||1);
      const ctx=canvas.getContext('2d');
      canvas.width=Math.round(w*r);canvas.height=Math.round(h*r);ctx.scale(r,r);
      const css=getComputedStyle(el),muted=css.getPropertyValue('--muted'),grid=css.getPropertyValue('--line');
      const colour=s=>s.colour.startsWith('var(')?css.getPropertyValue('--green'):s.colour;
      Array.from(tabs.children).forEach((b,i)=>b.setAttribute('aria-pressed',i===chart));
      const shown=series.filter(s=>chart===0||s.input);
      legend.replaceChildren(...shown.map(s=>{
        const item=node('span',s.name);item.style.color=colour(s);return item;
      }));
      ctx.font='13px system-ui';ctx.textBaseline='middle';ctx.fillStyle=muted;
      const left=49,right=w-20,top=20,foot=h-32,ww=right-left,hh=foot-top;
      ctx.textAlign='center';
      if(!shown.length){
        ctx.fillText(t('No measurement or filter'),w/2,h/2,w-20);
        return;
      }
      const hz=chart===0||chart===2,ms=Math.max(...shown.map(s=>s.input?.length*1000/s.rate||0));
      const xmax=Math.min(20000,...shown.map(s=>s.rate/2-1));
      let lo=-36,hi=12,unit='dB';
      if(chart===2){lo=-10;hi=Math.max(30,ms*.6);unit='ms';}
      if(chart===1){hi=Math.max(.01,...shown.map(s=>s.input.reduce((v,k)=>Math.max(v,Math.abs(k)),0)));lo=-hi;unit='';}
      if(chart===3||chart===4){lo=-70;hi=0;}
      if(chart===0){hi=Math.max(12,...shown.map(s=>Math.ceil(maxdb(s.db)/6)*6));lo=hi-60;}
      const X=v=>left+ww*v;
      const Y=v=>Math.min(foot,Math.max(top,foot-hh*(v-lo)/(hi-lo)));
      function rule(x,y,u,v){
        ctx.beginPath();ctx.moveTo(x,y);ctx.lineTo(u,v);ctx.strokeStyle=grid;ctx.stroke();
      }
      ctx.textAlign='right';
      for(let i=0;i<5;i++){
        const val=lo+(hi-lo)*i/4,y=Y(val);rule(left,y,right,y);
        ctx.fillText(val.toFixed(chart===1?2:0),left-10,y);
      }
      ctx.fillText(unit,left-10,top-12);
      ctx.textAlign='center';
      const steps=w<450?4:7;
      const freq=t=>20*(xmax/20)**t;
      for(let i=0;i<=steps;i++){
        const x=X(i/steps),f=freq(i/steps);
        rule(x,top,x,foot);
        const label=hz?(f>=1000?(f/1000).toFixed(i===steps?0:1)+'k':f.toFixed(0)):(ms*i/steps).toFixed(ms<1?2:0);
        ctx.fillText(label,x,foot+18);
      }
      ctx.fillText(hz?'Hz':'ms',left-22,foot+18);
      for(const s of shown){
        ctx.lineWidth=1.6;ctx.strokeStyle=colour(s);ctx.beginPath();
        if(s.freq){
          let first=true;
          for(let k=0;k<s.freq.length;++k){
            const f=s.freq[k];if(f<20||f>xmax)continue;
            const x=X(Math.log(f/20)/Math.log(xmax/20));
            if(first)ctx.moveTo(x,Y(s.db[k]));else ctx.lineTo(x,Y(s.db[k]));
            first=false;
          }
          ctx.stroke();continue;
        }
        const length=s.input?.length;
        if(chart===4){
          // Schroeder energy decay of the actual impulse.
          let energy=0;s.decay=new Float64Array(length);
          for(let i=length-1;i>=0;i--)s.decay[i]=energy+=s.input[i]*s.input[i];
        }
        let start=true;
        const end=hz?ww:Math.min(ww,Math.ceil(ww*length*1000/(ms*s.rate)));
        for(let px=0;px<=end;px++){
          const x=px/ww;
          let y;
          if(hz){
            const k=Math.max(1,Math.min(s.db.length-1,Math.round(freq(x)*s.n/s.rate)));
            y=(chart===2?s.delay:s.db)[k];
          }else{
            const i=Math.min(length-1,Math.floor(px*length/end));
            const j=Math.min(length,Math.max(i+1,Math.floor((px+1)*length/end)));
            if(chart===4)y=10*Math.log10(Math.max(1e-8,s.decay[i]/s.decay[0]));
            else {
              y=0;
              for(let k=i;k<j;k++)if(Math.abs(s.input[k])>Math.abs(y))y=s.input[k];
              if(chart===3)y=20*Math.log10(Math.max(.00001,Math.abs(y)));
            }
          }
          if(!Number.isFinite(y))continue;
          if(start){ctx.moveTo(X(x),Y(y));start=false;}
          else ctx.lineTo(X(x),Y(y));
        }
        ctx.stroke();
      }
    }
    const observer=new ResizeObserver(()=>draw());
    observer.observe(canvas);
    let begun=false;
    link={
      dispose(){live=false;observer.disconnect();},
      update(s,visible){
        status=s;
        if(!begun&&visible){begun=true;count=status.roomChannels===8?8:6;layout.value=String(count);load(count);}
        else inform();
      }
    };
  }
  return {mount,update:(s,on)=>link?.update(s,on),dispose:()=>link?.dispose()};
})();
