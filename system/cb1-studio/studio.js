/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';
const copy = v => JSON.parse(JSON.stringify(v));
const equalId = (a,b) => a != null && b != null && String(a) === String(b);
const nextSequence = seq => String(BigInt(seq) + 1n);
const hdrExpansion = 'hdr-peak-expansion';
const hdrCompressor = 'hdr-compressor';
const dynamicCompression = 'dynamic-compression';
const libplaceboCompression = 'libplacebo-compression';
const adaptativeHdr = 'cb1-adaptative-hdr';
const dynamicExpansion = 'cb1-dynamic-expansion';
const isDynamicExpansion = key => key===adaptativeHdr||key===dynamicExpansion;
const isDynamicBase = key => key===dynamicCompression||key===libplaceboCompression||isDynamicExpansion(key);
const usesSceneAverage = key => key===libplaceboCompression||isDynamicExpansion(key);
const dynamicBases = [[libplaceboCompression,'Libplacebo Compression'],[dynamicCompression,'CB1 Compression']];
const conversionIdentity = 'conversion-identity';
const none = ['','None'];
const st2094 = 'st2094-10';
const fixedCompression = [st2094, 'SMPTE ST 2094-10'];
const profileBases = [
  [[hdrExpansion,'CB1 Custom Expansion'],[hdrCompressor,'CB1 Custom Compression'],fixedCompression,...dynamicBases,none],
  [['sdr-soft-expansion','CB1 Soft Expansion',600],['sdr-extended-expansion','CB1 Extended Expansion',1000],
    ['bt2408','BT.2408 Direct Mapping',203],['bt2446-a-inverse','BT.2446 A Inverse',1000],
    ['sdr-to-hdr','CB1 Custom Expansion'],[conversionIdentity,'None']],
  [['bt2446-a','BT.2446 A (Adapted)',100,2.4],['sdr-reference','CB1 SDR Reference',100,2.4],
    ['sdr-bright-room','CB1 SDR Bright Room',200,2.2],['hdr-to-sdr','CB1 Custom SDR'],
    fixedCompression,...dynamicBases,[conversionIdentity,'None']],
  [[hdrExpansion,'CB1 Custom Expansion'],[hdrCompressor,'CB1 Custom Compression'],fixedCompression,...dynamicBases,
    [adaptativeHdr,'CB1 Adaptative HDR'],[dynamicExpansion,'CB1 Expansion'],none]
];
const defaultConversionBases = {1:'sdr-soft-expansion',2:'sdr-reference'};
const dynamicFields = [
  ['thresholdNits','Threshold','nits',0,10000,1],
  ['strength','Strength','%',0,100,5]
];
const compressorFields = [
  ['thresholdNits','Threshold','nits',0,10000,1],
  ['ratio','Ratio',':1',1,16,.1],
  ['kneeStops','Knee','stops',0,8,.1]
];
const sameDestination = route => route===0||route===3;
const hasHighlightExpansion = p => sameDestination(p?.route)&&p.advanced?.baseCurve===hdrExpansion&&p.advanced.conversionPreset===true;
const usesNativeBase = p => sameDestination(p?.route)&&p.advanced?.conversionPreset===true&&
  ([hdrExpansion,hdrCompressor,st2094].includes(p.advanced.baseCurve)||isDynamicBase(p.advanced.baseCurve));
const filtersUseSource = p => p?.advanced?.baseCurve===conversionIdentity&&p.advanced.conversionPreset===true;
const sdrExpansionSourcePeak = 122.976959;
const sourceFilterDomain = (route,peak) => route===1?Math.max(sdrExpansionSourcePeak,peak):10000;
const expansionStartDefault = 250;
const simulatedSourcePeak = 1000;
function canAttachLive(start,current) {
  return current.page==='editor' && !current.hidden && equalId(start.id,current.id) && start.circuit===current.circuit;
}
function compatibleReference(editable,reference,a,b) {
  const peak=a.peak??editable?.targetNits;
  return !!editable?.advanced && !!reference?.advanced && !editable.curveEnabled && !reference.curveEnabled &&
    editable.route===reference.route && Math.abs(peak-(b.peak??reference.targetNits))<.001 &&
    [a.black,a.white,b.black,b.white].every(Number.isFinite) &&
    a.black>=0 && a.white>a.black && a.white<=peak &&
    Math.abs(a.black-b.black)<.000001 && Math.abs(a.white-b.white)<.001;
}
function graphAxis(max,pixelWidth=620,pixelHeight=0,outputMax=max,locale='en-US',compact=false) {
  const width=Math.min(pixelHeight?1600:620,Math.max(260,Math.round(pixelWidth||620)));
  const height=Math.max(compact?150:195,Math.round(pixelHeight||width*360/620));
  const top=compact?8:24,bottom=compact?26:42,right=compact?18:12;
  const ticks=limit=>{
    const precision=Math.min(2,Math.max(0,2-Math.floor(Math.log10(limit/4))));
    return Array.from({length:5},(_,i)=>(limit*i/4).toLocaleString(locale,{maximumFractionDigits:precision}));
  };
  const labels=ticks(outputMax),inputLabels=ticks(max);
  const left=compact?(width<500?40:48):56; // Keep room for the widest tick when a zoom changes.
  return {max,width,height,left,top,plotWidth:width-left-right,plotHeight:height-top-bottom,labels,inputLabels};
}
function referenceSampleKey(profile,levels) {
  return JSON.stringify([profile.route,profile.targetNits,levels.black,levels.white,levels.domain??profile.targetNits,levels.source,levels.circuit,levels.dynamicPeak,levels.sceneSource]);
}
function stepFilterValue(key,value,direction) {
  const magnitude=Math.abs(value);
  const below=limit=>magnitude<limit||(magnitude===limit&&value*direction<0);
  let step=.1;
  if(key==='offsetNits')return Number((value+direction*.5).toFixed(2));
  if(key==='anchorNits'){
    step=below(1)?.01:below(10)?.1:below(100)?1:below(1000)?5:25;
  }else if(key==='blackLiftNits')return Number((Number(value.toFixed(2))+direction*.01).toFixed(2));
  else if(key==='ratio'&&!below(4))step=.5;
  else if(key==='widthStops'&&!below(1))step=.25;
  return Number((value+direction*step).toFixed(2));
}
function currentReferenceSample(slot,levels) {
  return Boolean(slot?.ready && slot.points?.length && slot.sampledLevels===referenceSampleKey(slot.profile,levels));
}
function unavailableReference(slot) {
  return {...slot,ready:false,points:[]};
}
function intentPresented(live,version) {
  return live?.receipt?.state==='presented' && live.sentVersion===version;
}
function portable(row) {
  const profile = copy(row); delete profile.id; delete profile.revision;
  return {version:1,profile};
}
const presentedChoice=(data,player)=>equalId(data?.serial,player?.serial)?
  data.options?.find(o=>equalId(o.value,data.current)):null;
// A configured rule can differ from the profile in the presented picture.
function editingContext(state, catalogue, choices) {
  const {player,playback:p,observation=p}=state;
  if(!player?.playing||!state.enabled||state.videoInfo?.input?.readOnly)return null;
  const choice=presentedChoice(choices,player);
  if(choice?.legacy||p?.state==='pending'||p?.liveActive||choice&&choices.transaction?.state==='pending')return null;
  const presented=choice&&choices.effectiveId!=null&&
    (!observation?.generation||equalId(choices.generation,observation.generation)&&equalId(choices.revision,observation.revision));
  if(!presented&&p?.state!=='presented')return null;
  const key=presented?choice.circuit:p.circuit;
  const circuit=catalogue.circuits.find(c=>c.key===key);
  const id=presented?choices.effectiveId:p.effectiveId;
  if(!circuit?.advanced||id==null)return null;
  return {id,route:circuit.route};
}
function studioEntry(state,catalogue,choices,lastId) {
  const profiles=catalogue.profiles;
  const current=editingContext(state,catalogue,choices);
  if(current){
    if(!equalId(current.id,0)){
      const applied=profiles.find(p=>p.route===current.route&&equalId(p.id,current.id));
      return applied?{id:applied.id}:{page:'profiles'};
    }
    const matches=profiles.filter(p=>p.route===current.route&&!p.curveEnabled);
    if(!matches.length)return {page:'new',route:current.route};
    return matches.length===1?{id:matches[0].id}:{page:'choose'};
  }
  if(state.player?.playing&&state.enabled&&!state.videoInfo?.input?.readOnly&&!presentedChoice(choices,state.player)?.legacy)
    return {page:'profiles'};
  if(!profiles.length)return {page:'new'};
  const last=profiles.find(p=>equalId(p.id,lastId));
  if(last)return {id:last.id};
  return profiles.length===1?{id:profiles[0].id}:{page:'profiles'};
}
// A conservative symmetric letterbox crop of the browser image only.
function letterboxCrop(pixels,w,h) {
  const blackRow=y=>{
    for(let i=y*w*4,end=i+w*4;i<end;i+=4)
      if(Math.max(pixels[i],pixels[i+1],pixels[i+2])>24)return false;
    return true;
  };
  let top=0,bottom=0;
  while(top<h&&blackRow(top))top++;
  if(top===h)return null; // a fade provides no new evidence
  while(bottom<h-top&&blackRow(h-1-bottom))bottom++;
  const bar=Math.min(top,bottom);
  if(bar<Math.max(2,Math.ceil(h*.025))||bar>h/4||Math.abs(top-bottom)>Math.max(2,Math.floor(h*.01)))return 0;
  return bar;
}
function stableLetterbox(previous,key,detected) {
  const old=previous?.key===key?previous:{key,crop:0,pending:null};
  if(detected===null)return old;
  if(detected<=old.crop)return {key,crop:detected,pending:null};
  // Reveal newly visible content immediately; crop only after two compatible frames.
  if(old.pending!==null&&Math.abs(old.pending-detected)<=2)
    return {key,crop:Math.min(old.pending,detected),pending:null};
  return {...old,pending:detected};
}
function presentedContextMatches(f,r) {
  return r?.state==='presented' && f?.stream && String(f.stream)!=='0' &&
    equalId(f.generation,r.generation) && equalId(f.selectionRevision,r.revision) &&
    equalId(f.id,r.effectiveId??r.profileId) && equalId(f.profileRevision,r.effectiveProfileRevision??r.profileRevision) &&
    (r.stream==null||equalId(f.stream,r.stream));
}
function onscreenCaptureInterval(testFps,gpuPreview){
  if(['1','10','12','24'].includes(testFps))return 1000/Number(testFps);
  return gpuPreview ? 500 : 800;
}
function captureMatches(f,r) {
  return Boolean(f?.picture && String(f.picture)!=='0' && presentedContextMatches(f,r));
}
function sliderReadout(value,key,filterType){
  const twoDecimals=key==='blackLiftNits'||key==='blackNits'||key==='blackLevel'||key==='offsetNits'||
    (key==='anchorNits'&&filterType==='shadowLift');
  const digits=twoDecimals?2:1;
  return Number(value.toFixed(digits)).toFixed(digits);
}
function matchesPausedReceipt(frame,receipt) {
  return captureMatches(frame,receipt)&&(receipt.picture==null||equalId(frame.picture,receipt.picture));
}
function retainPausedFrameMetrics(frame,previous,receipt) {
  if(!matchesPausedReceipt(frame,receipt)||!matchesPausedReceipt(previous,receipt)||
      !equalId(frame.picture,previous.picture))return frame;
  const retained={...frame};
  for(const field of ['frameSourcePeakNits','frameInputPeakNits','frameOutputPeakNits'])
    if(!(frame[field]>=0)&&previous[field]>=0)retained[field]=previous[field];
  if((!frame.dynamicPeakNits||frame.dynamicPeakNits[0]===0&&frame.dynamicPeakNits[1]===previous.dynamicPeakNits?.[1])&&previous.dynamicPeakNits?.[0]>0)
    retained.dynamicPeakNits=previous.dynamicPeakNits;
  return retained;
}
// Changing the live draft can repaint the identical paused source picture
// before DTM has another sample. Only its source statistics survive the edit.
function pausedScene(frame,previous,receipt){
  const scene=frame.dynamicPeakNits,last=previous?.dynamicPeakNits;
  return scene?.[0]===0 && last?.[0]>0 && scene[1]===last[1] &&
    matchesPausedReceipt(frame,receipt) && ['generation','stream','picture','id'].every(k=>equalId(frame[k],previous[k]))
    ?last:scene;
}
function framePeakMarker(frame,receipt,max,field='frameInputPeakNits') {
  const peak=frame?.[field];
  if(!frame||!Number.isFinite(peak)||peak<0||!Number.isFinite(max)||max<=0||!captureMatches(frame,receipt))return null;
  return {peak,position:Math.min(peak/max,1),outside:peak>max};
}
function measuredFramePeak(frame,receipt,sourceDomain) {
  if(!frame||!captureMatches(frame,receipt))return null;
  const nits=key=>Number.isFinite(frame[key])&&frame[key]>=0?frame[key]:null;
  const input=nits(sourceDomain?'frameSourcePeakNits':'frameInputPeakNits');
  const mapped=sourceDomain&&input===null?nits('frameInputPeakNits'):null;
  const output=nits('frameOutputPeakNits');
  return input===null&&mapped===null&&output===null?null:{input,mapped,output};
}
function liveCompatibleOption(option,route) {
  return option.enabled===true && option.profileSwitch===true && !option.legacy && option.route===route;
}
function curvePointAt(points, input) {
  if (!Number.isFinite(input) || !points.length || input < points[0][0]) return null;
  const upper=points.findIndex(point=>point[0]>=input);
  if (upper<0) return null;
  const [x2,y2]=points[upper],[x1,y1]=points[Math.max(0,upper-1)];
  const output=x2===x1?y2:y1+(y2-y1)*(input-x1)/(x2-x1);
  return Number.isFinite(output)?[input,output]:null;
}
function studioFramePeakPoint(points,frame,receipt,inputMax,outputMax,sourceDomain) {
  const input=framePeakMarker(frame,receipt,inputMax,sourceDomain?'frameSourcePeakNits':'frameInputPeakNits');
  if(!input||input.outside)return null;
  const point=curvePointAt(points,input.peak);
  return point&&point[1]>=0&&point[1]<=outputMax?point:null;
}
function playbackSettingLabel(item) {
  if(item.id==='dvbridge.hybridsource')return 'Files with both Dolby Vision and HDR10+';
  if(item.id==='videoscreen.screenmode')return 'GUI refresh rate';
  if(item.id==='videoplayer.adjustrefreshrate')return 'Adjust refresh rate to video';
  if(item.id==='audiooutput.channels')return 'PCM channels';
  return String(item.label||'').trim().replace(/^-\s*/,'');
}

function studioOutputSummary(state,t,locale) {
  if(!state.player?.playing)return {video:'',audio:''};
  const rate=(value,unit)=>Number.isFinite(value)&&value>0
    ? value.toLocaleString(locale,{maximumFractionDigits:3})+' '+unit : '';
  const input=rate(state.videoInfo?.input?.fps,t('fps'));
  const signal=state.videoInfo?.output;
  const output=rate(signal?.committedHz,t('Hz'));
  const video=output?[signal.format&&t(signal.format),input?input+' → '+output:output].filter(Boolean).join(' · '):'';
  const sound=state.audioOutput;
  const audio=sound?.mode==='PCM'?['PCM',sound.channels].filter(Boolean).join(' '):
    ['Passthrough','Transcoded'].includes(sound?.mode)?[sound.codec,t(sound.mode)].filter(Boolean).join(' · '):'';
  return {video,audio};
}
function playbackDefaultLabel(item) {
  if(item.default==null)return '';
  if(item.kind==='boolean')return item.default?'On':'Off';
  if(item.kind==='choice')return item.options?.find(o=>o.value===item.default)?.label??'';
  return item.kind==='number'&&Number.isFinite(item.default)?String(item.default):'';
}
function settingHelp(item) {
  if(item.id==='dvbridge.hybridsource')return 'Choose which format to use when a file contains both.';
  return item.help?.trim()||(item.scope==='next'?'Saved in Kodi for the next playback.':item.scope==='transport'?'Sets the preferred HDMI output format.':'Changes the corresponding playback preference in Kodi.');
}
function assignedProfileLabel(catalogue,key,translate=text=>text) {
  if(!key)return translate('Not supported');
  if(!Object.hasOwn(catalogue.assignments||{},key))return translate('Unavailable');
  const id=catalogue.assignments[key];
  if(equalId(id,'0'))return translate('None');
  return catalogue.profiles.find(p=>equalId(p.id,id))?.name||translate('Unavailable');
}
const explicitRuleProfile=id=>id!=='static'&&id!=='0';
const ruleProfiles=rules=>[...rules.bands.map(b=>b.profile),rules.above,rules.unknown];
function initialRuleDraft(saved) {
  const draft={...saved,bands:saved.bands.map(band=>({...band})),mode:'peak'};
  if(saved.mode==='static'&&!draft.bands.length)draft.bands.push({maxNits:1000,profile:saved.above});
  return draft;
}
function ruleDraftChanged(draft,saved) {
  return draft.above!==saved.above || draft.unknown!==saved.unknown || draft.bands.length!==saved.bands.length ||
    draft.bands.some((band,i)=>band.profile!==saved.bands[i].profile || String(band.maxNits)!==String(saved.bands[i].maxNits));
}
function unavailableBase(circuit,profile) {
  const advanced=profile?.advanced;
  if(!advanced?.conversionPreset)return '';
  const base=advanced.baseCurve;
  if(circuit?.dynamicExpansion===false&&isDynamicExpansion(base))
    return base===adaptativeHdr?'CB1 Adaptative HDR':'CB1 Expansion';
  if(circuit?.st2094Base===false&&base===st2094)return 'SMPTE ST 2094-10';
  return '';
}
function ruleProfileIssue(circuit,id,profiles) {
  if(!explicitRuleProfile(id))return '';
  const p=profiles.find(p=>equalId(p.id,id));
  if(!p)return 'Profile '+id+' unavailable';
  if(p.route!==circuit.route)return p.name+' has an incompatible route';
  return '';
}
function profileRulesPayload(circuit,rules,mode,profiles) {
  if(rules.bands.length>16)throw Error('Use at most 16 thresholds.');
  let previous=0;
  const bands=rules.bands.map(b=>{
    const value=Number(b.maxNits);
    if(!/^\d+$/.test(String(b.maxNits))||value<1||value>10000)throw Error('Enter whole-number thresholds from 1 to 10,000 nits.');
    if(value<=previous)throw Error('Thresholds must be strictly increasing.');
    previous=value;
    return {maxNits:value,profile:b.profile};
  });
  const result={circuit:circuit.key,revision:rules.revision,mode,bands,above:rules.above,unknown:rules.unknown};
  if(mode==='peak'){
    const ids=ruleProfiles(result),issue=ids.map(id=>ruleProfileIssue(circuit,id,profiles)).find(Boolean);
    if(issue)throw Error(issue+'. Choose a compatible profile or another action.');
  }
  return result;
}
function playbackSettingValue(item,raw) {
  if(item.kind==='boolean'&&typeof raw==='boolean')return raw;
  if(item.kind==='path'&&typeof raw==='string'&&raw.length<=4096)return raw.trim();
  if(item.kind==='choice'&&typeof raw==='string'&&/^\d+$/.test(raw)){
    const selected=item.options?.[Number(raw)];
    if(selected&&selected.enabled!==false)return selected.value;
  }
  if(item.kind==='number'&&String(raw).trim()!==''){
    const value=Number(raw),step=item.step,base=item.minimum??0;
    if(Number.isFinite(value)&&value>=(item.minimum??-Infinity)&&value<=(item.maximum??Infinity)&&
       (!(step>0)||Math.abs((value-base)/step-Math.round((value-base)/step))<1e-6))return value;
  }
  throw Error('Choose a valid value.');
}
const ownerBusy=e=>e.message==='owner-busy'||e.message==='owner-timeout';
const ownerCommandRefused='Kodi is busy. The command was not applied.';
async function readStudioState(read,waiting,delay=ms=>new Promise(resolve=>setTimeout(resolve,ms))){
  for(const ms of [200,400]){
    try{return await read();}
    catch(e){
      if(!ownerBusy(e))throw e;
      waiting();
      await delay(ms);
    }
  }
  return read();
}
function createApi(fetcher) {
  return async (op,args={})=>{
    // Use the Studio cookie even when this browser remembers Kodi HTTP Basic authentication.
    const response=await fetcher('/cb1/api',{method:'POST',credentials:'same-origin',cache:'no-store',
      headers:{'Content-Type':'application/json',Authorization:''},body:JSON.stringify({version:1,op,...args})});
    if(!response.ok){
      const error=Error(response.status===401?'Sign in to CB1 Studio.':response.status===403?'Request refused.':
        response.status===404?'Enable CB1 Studio & Remote in Kodi Settings.':'HTTP '+response.status);
      error.httpStatus=response.status;throw error;
    }
    const result=await response.json();if(result.ok!==true)throw Error(result.reason||'Request refused');return result;
  };
}
const fromBase64=data=>Uint8Array.from(atob(data),c=>c.charCodeAt(0));
function mergeLog(previous,chunk,before) {
  const bytes=fromBase64(chunk.data),start=Number(chunk.start),end=Number(chunk.end);
  const fresh={bytes,start,end,cursor:chunk.cursor,beforeCursor:chunk.beforeCursor,more:chunk.more,earlier:chunk.earlier,name:chunk.name,length:chunk.length};
  if(!previous||chunk.reset||previous.cursor?.file!==chunk.cursor?.file)return fresh;
  if(before?end!==previous.start:start!==previous.end)return fresh;
  const combined=new Uint8Array(bytes.length+previous.bytes.length);
  combined.set(before?bytes:previous.bytes);combined.set(before?previous.bytes:bytes,before?bytes.length:previous.bytes.length);
  return before?{...previous,bytes:combined,start,beforeCursor:chunk.beforeCursor,more:chunk.more,earlier:chunk.earlier}:{...previous,bytes:combined,end,cursor:chunk.cursor,length:chunk.length};
}
function playbackRoute(source, output, playerLed = false){
  const hdr = value=>['HDR10','HDR10+','HLG'].includes(value) || /^Dolby Vision(?:$| )/.test(value ?? '');
  const input = source==='SDR' ? 'SDR' : hdr(source) ? 'HDR' : '';
  const tv = output==='SDR' ? 'SDR' : output && (playerLed || hdr(output)) ? 'HDR' : '';
  return input && tv ? input+' → '+tv : '';
}
function studioFormatSummary(format){
  if(format==='Dolby Vision TV-Led')return 'Dolby Vision';
  return ['SDR','Dolby Vision','HDR10','HDR10+','HLG','Dolby Vision LLDV'].includes(format)?format:'';
}
function studioSignalOnly(input,receipt){
  return input?.profile===20&&Boolean(input.packedViews||(input.readOnly&&receipt?.state!=='presented'));
}
function studioViewLabel(input,text=value=>value){
  if(input?.profile!==20)return '';
  if(!input.multiview)return '2D';
  if(input.packedViews)return '3D';
  const eye=input.eye==='R'?text('Right eye'):input.eye==='L'?text('Left eye'):'';
  return eye?'3D → 2D · '+eye:'3D → 2D';
}
function studioSignalLabels(video,locale,text=value=>value){
  const {input,output}=video;
  const unit=(number,label)=>number>0?new Intl.NumberFormat(locale,{maximumFractionDigits:3}).format(number)+' '+label:'';
  const join=(...items)=>items.filter(Boolean).join(' \u00b7 ');
  const resolution=s=>s.width>0&&s.height>0?`${s.width} \u00d7 ${s.height}`:'';
  const bitDepth=bits=>bits>0?`${bits}-bit`:'';
  const codec=input.codec?.toLowerCase();
  const view=studioViewLabel(input,text);
  const codecName=input.multiview?'MV-HEVC':({h264:'H.264',mpeg2video:'MPEG-2'})[codec]||(codec??'').toUpperCase();
  return [
    [ [input.format,input.profile?'P'+(input.profileDetail||input.profile):'',input.enhancement].filter(Boolean).join(' '),
      join(resolution(input),unit(input.fps,'fps'),view),
      join(codecName,bitDepth(input.bits),[input.gamut,input.transfer].filter(Boolean).join(' ')) ],
    [ output.format?text(output.format):'',
      join(resolution(output),unit(output.hz,'Hz')),
      join(output.connector==='HDMI'?'':output.connector,output.tunnel,
        output.linkSource?output.linkFormat:text('Unavailable'),
        output.linkSource?bitDepth(output.linkBits):'',output.gamut||(output.linkSource&&output.linkGamut),
        output.linkSource==='programmed'?text('Programmed'):'') ]
  ];
}
const esc=v=>String(v??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
function releaseNotesHtml(notes, buildId) {
  const tag=String(buildId??'').replace(/^CB1-/,'');
  const ref=/^[A-Za-z0-9._-]+$/.test(tag) ? tag : 'main';
  const base='https://raw.githubusercontent.com/CroqueMr/libreelec-CB1/'+ref+'/docs/cb1/';
  const url=(value,image)=>{
    try {
      const target=new URL(value,base);
      if(target.protocol!=='https:'||target.username||target.password)return '';
      if(!image)return target.href;
      if(target.hostname==='github.com'){
        if(target.pathname.startsWith('/user-attachments/assets/')||
           /^\/CroqueMr\/libreelec-CB1\/releases\/download\//i.test(target.pathname))return target.href;
        if(/^\/CroqueMr\/libreelec-CB1\/blob\//i.test(target.pathname))
          return 'https://raw.githubusercontent.com'+target.pathname.replace('/blob/','/');
        return '';
      }
      if(['raw.githubusercontent.com','user-images.githubusercontent.com',
          'private-user-images.githubusercontent.com','release-assets.githubusercontent.com',
          'opengraph.githubassets.com'].includes(target.hostname))return target.href;
    } catch { /* Invalid URLs are rendered as ordinary text. */ }
    return '';
  };
  const image=(src,alt)=>{
    const safe=url(src,true);
    return safe?'<img loading="lazy" decoding="async" referrerpolicy="no-referrer" src="'+
      esc(safe)+'" alt="'+esc(alt)+'">':esc(alt);
  };
  const attribute=(tag,name)=>tag.match(new RegExp('(?:^|\\s)'+name+'\\s*=\\s*(?:"([^"]*)"|\'([^\']*)\')','i'))?.slice(1).find(x=>x!==undefined)??'';
  const inline=text=>{
    const pattern=/\[(!\[[^\]\n]*\]\([^\s)]+\))\]\([^\s)]+\)|<[^>]*>|!?\[([^\]\n]*)\]\(([^\s)]+)(?:\s+"[^"]*")?\)|\*\*([^*\n]+)\*\*|`([^`\n]+)`/g;
    let html='', end=0;
    for(const match of text.matchAll(pattern)){
      const [token,linkedImage,label,target,strong,code]=match;
      html+=esc(text.slice(end,match.index));
      if(linkedImage)html+=inline(linkedImage);
      else if(/^<img\b/i.test(token))html+=image(attribute(token,'src'),attribute(token,'alt'));
      else if(token.startsWith('<')){/* Drop markup other than images. */}
      else if(token.startsWith('!'))html+=image(target,label);
      else if(strong!==undefined)html+='<strong>'+esc(strong)+'</strong>';
      else if(code!==undefined)html+='<code>'+esc(code)+'</code>';
      else {
        const href=url(target,false);
        html+=href?'<a target="_blank" rel="noopener noreferrer" href="'+esc(href)+'">'+esc(label)+'</a>':esc(label);
      }
      end=match.index+token.length;
    }
    return html+esc(text.slice(end));
  };
  let html='', list='';
  const closeList=()=>{if(list){html+='</'+list+'>';list='';}};
  for(const raw of String(notes??'').split('\n')){
    const line=raw.trim();
    const bullet=line.match(/^([-*+]|\d+\.)\s+(.+)/);
    if(bullet){
      const type=/\d/.test(bullet[1])?'ol':'ul';
      if(list!==type){closeList();list=type;html+='<'+type+'>';}
      html+='<li>'+inline(bullet[2])+'</li>';
      continue;
    }
    closeList();
    const heading=line.match(/^#{1,6}\s+(.+)/);
    if(heading){html+='<h3>'+inline(heading[1])+'</h3>';continue;}
    const content=inline(line.replace(/^>\s*/,''));
    if(content) html+=(line.startsWith('>')?'<blockquote>'+content+'</blockquote>':'<p>'+content+'</p>');
  }
  closeList();
  return html;
}

if(typeof module==='object')module.exports={studioEntry,sliderReadout,retainPausedFrameMetrics,pausedScene,releaseNotesHtml,studioFormatSummary,studioSignalLabels,studioSignalOnly,playbackRoute,portable,onscreenCaptureInterval,captureMatches,framePeakMarker,measuredFramePeak,liveCompatibleOption,mergeLog,createApi,readStudioState,nextSequence,canAttachLive,compatibleReference,intentPresented,unavailableReference,referenceSampleKey,currentReferenceSample,graphAxis,curvePointAt,studioFramePeakPoint,stepFilterValue,letterboxCrop,stableLetterbox,playbackSettingValue,playbackDefaultLabel,playbackSettingLabel,studioOutputSummary,assignedProfileLabel,settingHelp,profileRulesPayload,ruleProfileIssue,ruleDraftChanged};
if(typeof document!=='undefined')startStudio();

function startStudio() {
  const $=id=>document.getElementById(id), all=s=>[...document.querySelectorAll(s)];
  const bundled=typeof studioTranslations==='object'?studioTranslations:{en_gb:{}};
  const supportedLocales=typeof studioLocales==='object'?studioLocales:Object.keys(bundled);
  const normalizeLocale=value=>/^[a-z]{2,3}(?:_[a-z]{2})?$/.test(value??'')||value==='sr_rs@latin'?value:'en_gb';
  const kodiLocale=normalizeLocale(document.documentElement.dataset.kodiLanguage);
  const languageSelect=$('studio-language');
  const updaterIds=new Map(Object.entries(bundled.en_gb).filter(([id])=>/^325[0-9]{2}$/.test(id)).map(([id,label])=>[label,id]));
  const languageKey='cb1-studio-language';
  const bcp=code=>code==='sr_rs@latin'?'sr-Latn-RS':code.replace('_','-');
  let chosenLanguage='';
  try{chosenLanguage=localStorage.getItem(languageKey)||'';}catch{}
  if(!supportedLocales.includes(chosenLanguage))chosenLanguage='';
  let languageTag=bcp(kodiLocale),languageStrings=bundled.en_gb,localStrings=new Map(),nativeStrings=new Map(),languageEpoch=0;
  const t=text=>(Object.hasOwn(languageStrings,text)?languageStrings[text]:languageStrings[updaterIds.get(text)])||localStrings.get(text)||
    (Object.hasOwn(bundled.en_gb,text)?bundled.en_gb[text]:text);
  const nativeText=(id,text)=>nativeStrings.get(id)||(chosenLanguage&&typeof studioNativeEnglish==='object'&&studioNativeEnglish[id])||t(text);
  const staticLabels=[];
  const staticText=document.createTreeWalker(document.body,NodeFilter.SHOW_TEXT);
  for(let n=staticText.nextNode();n;n=staticText.nextNode()){
    const text=n.textContent.trim();
    const node=n,original=node.textContent;
    if(text&&node.parentElement&&!node.parentElement.closest('script,style,[role=status],#enabled-text,#log-text'))
      staticLabels.push(()=>{node.textContent=original.replace(text,t(text));});
  }
  for(const node of all('[title],[aria-label],[placeholder]')){
    for(const attr of ['title','aria-label','placeholder']){
      const value=node.getAttribute(attr);
      if(value)staticLabels.push(()=>node.setAttribute(attr,t(value)));
    }
  }
  function loadNativeLocale(text){
    const rows=/^msgctxt "#(\d+)"\s*\nmsgid (.+(?:\n".*")*)\nmsgstr (.+(?:\n".*")*)$/gm;
    const decode=value=>value.split('\n').map(line=>JSON.parse(line)).join('');
    for(const [,id,original,translated] of text.matchAll(rows)){
      try{
        const label=decode(translated);
        if(label){nativeStrings.set(Number(id),label);localStrings.set(decode(original),label);}
      }catch{}
    }
  }
  async function applyLanguage(){
    const epoch=++languageEpoch,locale=chosenLanguage||kodiLocale;
    const family=Object.keys(bundled).find(code=>code.split('_')[0]===locale.split('_')[0]);
    let native='';
    if(!locale.startsWith('en_')){
      try{
        const response=await fetch('/cb1/locales/'+locale+'.po',{cache:'no-store',signal:AbortSignal.timeout(3000)});
        if(response.ok)native=await response.text();
      }catch{}
    }
    if(epoch!==languageEpoch)return;
    languageTag=bcp(locale);
    languageStrings={...bundled[family],...bundled[locale]};
    sheetTitles();
    nativeStrings=new Map();localStrings=new Map();loadNativeLocale(native);
    document.documentElement.lang=languageTag;
    staticLabels.forEach(refresh=>refresh());
    if(languageSelect){
      const name=code=>new Intl.DisplayNames([bcp(code)],{type:'language'}).of(bcp(code));
      const locales=supportedLocales.includes(kodiLocale)?supportedLocales:[kodiLocale,...supportedLocales];
      languageSelect.replaceChildren(...locales.map(code=>new Option(name(code),code)));
      languageSelect.value=locale;
    }
  }
  const title=k=>String(k).replace(/([a-z])([A-Z])/g,'$1 $2').replace(/^./,m=>m.toUpperCase());
  const num=v=>typeof v==='number'&&Number.isFinite(v)?v.toLocaleString(languageTag,{maximumFractionDigits:2}):t('Unavailable');
  const nits=v=>typeof v==='number'&&Number.isFinite(v)?num(v)+' nits':t('Unavailable');
  const blackNits=v=>v>0&&v<.01?'<' + num(.01) + ' nits':nits(v);
  const decimalValue=v=>Number(v.toFixed(2));
  const graphNits=(value,places=0)=>Number.isFinite(value)?value.toLocaleString(languageTag,{
    minimumFractionDigits:places,maximumFractionDigits:places})+' nits':t('Unavailable');
  const routes=['SDR → SDR','SDR → HDR','HDR → SDR','HDR → HDR'],families=['SDR','Dolby Vision','HDR10','HDR10+','HLG'];
  const call=createApi((url,opts)=>fetch(url,{...opts,signal:AbortSignal.timeout(30000)}));
  const ownerOps=new Set(['omniMeasure','omniSet','omniRecenter','omniStatus','studioState','catalogue','state','playback','bypass','capabilities','resolve','validate','assign','saveProfileRules',
    'apply','receipt','cancel','update','delete','settingsRead','settingsApply','liveStart','liveUpdate','liveCompare','liveRestore','liveReceipt','liveSave','circuitChoices','circuitSwitch']);
  let ownerTail=Promise.resolve(),signedIn=false,ownerRecovering=false,checkingSession=false;
  function api(op,args={}){
    if(!ownerOps.has(op))return call(op,args);
    const next=ownerTail.then(async()=>{
      // A concurrent status timeout must not strand an active sweep or block Stop.
      const measurementLease=op==='omniMeasure'&&args.job&&['poll','cancel'].includes(args.action);
      if(ownerRecovering&&op!=='studioState'&&!measurementLease)throw Error('owner-busy');
      try{return await call(op,args);}
      catch(e){
        // A live room measurement has a short, cancellable retry of its own.
        if(ownerBusy(e)&&!(op==='omniMeasure'&&args.action==='poll'))waitForStudioOwner();
        throw e;
      }
    });
    ownerTail=next.catch(()=>{});
    return next;
  }
  const option=(v,l,s=false,d=false)=>'<option value="'+esc(v)+'"'+(s?' selected':'')+(d?' disabled':'')+'>'+esc(l)+'</option>';
  const byId=id=>catalogue.profiles.find(p=>equalId(p.id,id)), circuit=k=>catalogue.circuits.find(c=>c.key===k);
  const circuitLabel=c=>t(c?.label??'No active circuit');
  let noticeTimer=0,lastNotice='',noticeAt=0;
  function notice(message,bad=false){
    const signature=String(bad)+message,now=performance.now();
    if(message&&signature===lastNotice&&now-noticeAt<8000){noticeAt=now;return;}
    clearTimeout(noticeTimer);
    $('notice-text').textContent=message;$('notice').hidden=!message;
    $('notice').classList.toggle('bad',bad);
    if(message){
      lastNotice=signature;noticeAt=now;
      noticeTimer=setTimeout(()=>{$('notice').hidden=true;},4000);
    }
  }
  const status=(id,message,good=false)=>{$(id).textContent=t(message);$(id).classList.toggle('good',good);};
  const handle=fn=>async e=>{try{await fn(e);}catch(err){const busy=ownerBusy(err);notice(t(busy?ownerCommandRefused:err.message),!busy);}};
  const bind=(id,fn,event='click')=>$(id).addEventListener(event,handle(fn));
  bind('dismiss-notice',()=>notice(''));
  function download(name,content,type){
    const a=document.createElement('a'),url=URL.createObjectURL(new Blob([content],{type}));
    a.href=url;a.download=name;document.body.append(a);a.click();a.remove();setTimeout(()=>URL.revokeObjectURL(url),60000);
  }
  async function clipboard(text){
    if(navigator.clipboard&&window.isSecureContext){await navigator.clipboard.writeText(text);return;}
    const input=document.createElement('textarea');input.value=text;($('dialog').open?$('dialog'):document.body).append(input);
    input.focus();input.select();const ok=document.execCommand('copy');input.remove();
    if(!ok)throw Error('Copy unavailable. Select the text manually or download the log.');
  }
  const initialState={};let catalogue={profiles:[],assignments:{},circuits:[],descriptors:{}},state=initialState,page='profiles',tab='tone';
  let onscreenSignal=null;
  const analyzer=typeof connectVideoAnalyzer==='function' ?
    connectVideoAnalyzer(api,()=>signedIn && (page==='editor' ||
      $('video-analyzer').classList.contains('detached')),t,()=>({
        frame:captureFrame, picture:videoFrame, bars:frameCrop?.crop || 0, signals:presentedSignal(),
        show:captureFresh && !videoFrame.hidden && videoFrame.src===captureFrame?.image
      }),analyzerSelection):null;
  let row=null,draft=null,baseline=null,dirty=false,draftVersion=0,intentVersion=0,previewVersion=0,editCircuit='',dynamic=null;
  const pendingPresets={};
  let selectedSlot=0,references=[null,null],referenceEpoch=[0,0],referenceErrors=['',''];
  let toneBusy=false,toneFeedback='',expansionFeedback='',baseOptions=[];
  let manualInputPeak=simulatedSourcePeak,inputPeakManual=false;
  let previewRetryAt=0,previewRetried=false,previewContext=null;
  let live=null,liveBusy=false,receiptWait=null,liveTimer=0,previewTimer=0,previewBusy=false,previewAgain=false,previewPoints=[],previewMarkers={};
  let circuitChoices=null,circuitReading=false,circuitSwitching=false,circuitReconciling=false,circuitFeedback='';
  let stateBusy=false,capturePending=0,captureFrame=null,seekDragging=false,playerBusy=false,saveBusy=false,openingEditor=false;
  let playbackSettings=null,settingsReading=false,settingsWriting=false;
  const ruleDrafts=new Map(),ruleBusy=new Set();
  let log=null,logSource='current',logPaused=false,logBusy=false,logEpoch=0,onConfirm=null;
  function dialog(name,body,action,fn){
    $('dialog-title').textContent=t(name);$('dialog-body').innerHTML=body;$('dialog-confirm').textContent=t(action);
    $('dialog-cancel').textContent=t('Cancel');onConfirm=fn;
    if(!$('dialog').open)$('dialog').showModal();
  }
  async function confirmAction(){
    const fn=onConfirm;$('dialog-confirm').disabled=$('dialog-cancel').disabled=$('dialog-close').disabled=true;
    try{if(!fn||!await fn())$('dialog').close();}
    catch(e){let err=$('dialog-error');if(!err){err=document.createElement('p');err.id='dialog-error';err.className='bad';err.setAttribute('role','alert');$('dialog-body').append(err);}err.textContent=e.message;}
    finally{$('dialog-confirm').disabled=$('dialog-cancel').disabled=$('dialog-close').disabled=false;}
  }
  bind('dialog-confirm',confirmAction);bind('dialog-cancel',()=> $('dialog').close());bind('dialog-close',()=> $('dialog').close());
  $('dialog').addEventListener('cancel',e=>{if($('dialog-confirm').disabled)e.preventDefault();});
  const field=(label,id,content)=>'<label class="field" for="'+id+'">'+label+content+'</label>';
  const nameInput=name=>field('Profile name','name-input','<input id="name-input" required maxlength="256" value="'+esc(name)+'">');
  function nameValue(){const v=$('name-input').value.trim();if(!v)throw Error('Choose a profile name.');return v;}
  function canRefreshCatalogue(){
    if(document.hidden)return false;
    if(page==='assignments')
      return !ruleDrafts.size&&!ruleBusy.size&&!$('assignment-list').contains(document.activeElement)&&!settingPopover.matches(':popover-open');
    return settingsPage()&&!settingsWriting&&!settingsReading&&
      !settingsRoot().contains(document.activeElement)&&!settingPopover.matches(':popover-open');
  }
  // Only retry the reads needed to open the editor. A write may already have reached Kodi.
  async function entryRead(op,args){
    try{return await api(op,args);}
    catch(e){
      if(!(e.httpStatus>=500||e.name==='TimeoutError'||e instanceof TypeError))throw e;
      await pauseCircuitPoll();
      if(!signedIn)throw e;
      return api(op,args);
    }
  }
  async function refreshCatalogue(onlyChanged=false){
    const next=await (firstEntry?entryRead('catalogue'):api('catalogue'));
    if(!signedIn)return;
    if(onlyChanged&&(!canRefreshCatalogue()||JSON.stringify(next)===JSON.stringify(catalogue)))return;
    catalogue=next;renderLibrary();renderAssignments();
    if(picker.matches(':popover-open'))renderProfileChoices();
    if(page==='editor'){renderComparisonOptions();renderLive();}
    else renderCircuits();
    if(settingsPage()&&!settingsWriting&&!settingsRoot().contains(document.activeElement)&&!settingPopover.matches(':popover-open'))renderPlaybackSettings();
  }
  function profileOptions(key){
    const c=circuit(key),id=catalogue.assignments[key]??'0';
    return option('0',t('None'),equalId(id,'0'))+catalogue.profiles.filter(p=>p.route===c?.route)
      .map(p=>assignmentOption(p,id)).join('');
  }
  function assignmentOption(p,id){
    return option(p.id,p.name+' · '+num(p.targetNits)+' nits',equalId(p.id,id));
  }
  function renderLibrary(){
    const query=$('profile-search').value.trim().toLowerCase(),visible=catalogue.profiles.filter(p=>p.name.toLowerCase().includes(query));
    $('profile-list').innerHTML=visible.length?visible.map(p=>{
      const sources=[...new Set(catalogue.circuits.filter(c=>equalId(catalogue.assignments[c.key],p.id)).map(c=>c.source||c.label))];
      return '<article class="profile-row"><div><h3>'+esc(p.name)+'</h3><p>'+esc(routes[p.route])+' · '+nits(p.targetNits)+'</p></div><p>'+esc(sources.join(' · ')||'Not assigned')+'</p><button data-edit="'+esc(p.id)+'">Edit</button></article>';
    }).join(''):'<p class="muted">'+(query?'No matching profiles.':'No profiles yet. Create one to begin.')+'</p>';
  }
  function ruleOptions(c,id){
    const choices=catalogue.profiles.filter(p=>p.route===c.route);
    const issue=ruleProfileIssue(c,id,catalogue.profiles);
    return option('static',t('Use fixed profile'),id==='static')+option('0','No profile',id==='0')+
      choices.map(p=>assignmentOption(p,id)).join('')+
      (issue&&!choices.some(p=>equalId(id,p.id))?option(id,issue,true,true):'');
  }
  function thresholdText(value){
    const n=Number(value);
    return /^\d+$/.test(String(value))&&n>=1&&n<=10000?num(n):'…';
  }
  function ruleAbove(rules){
    return rules.bands.length?t('Above {n} nits').replace('{n}',thresholdText(rules.bands.at(-1).maxNits)):t('All known mastering peaks');
  }
  function renderRuleEditor(c,rules,busy){
    const disabled=busy?' disabled':'',select=(key,label,id)=>'<select data-rule-field="'+key+'" aria-label="'+esc(label)+'"'+disabled+'>'+ruleOptions(c,id)+'</select>';
    return '<div class="rule-editor"><div class="rule-explain"><h3>'+esc(t('Mastering peak rules'))+'</h3><p class="muted">'+esc(t('Uses the peak declared by the source. The profile is selected when playback starts.'))+'</p><p class="muted rule-static-label">'+esc(t('Fixed profile'))+'</p><strong>'+esc(assignedProfileLabel(catalogue,c.key,t))+'</strong></div>'+
      '<div class="rule-content"><div class="rule-table"><span class="column-title">'+esc(t('Mastering peak'))+'</span><span class="column-title">'+esc(t('Processing profile'))+'</span><span></span>'+
      rules.bands.map((b,i)=>'<label class="rule-range">'+(i?'<span class="muted" data-rule-from="'+(i-1)+'">'+esc(t('Over {n} · up to').replace('{n}',thresholdText(rules.bands[i-1].maxNits)))+'</span>':esc(t('Up to')))+
        ' <input type="number" inputmode="numeric" min="1" max="10000" step="1" aria-label="Threshold '+(i+1)+' maximum nits" data-rule-max="'+i+'" value="'+esc(b.maxNits)+'"'+disabled+'> nits</label>'+
        select('band-'+i,'Profile for range '+(i+1),b.profile)+'<button class="rule-remove" data-rule-action="remove" data-index="'+i+'" aria-label="Remove threshold '+(i+1)+'"'+disabled+'>×</button>').join('')+
      '<strong class="rule-range" data-rule-above>'+esc(ruleAbove(rules))+'</strong>'+select('above','Profile above last threshold',rules.above)+'<span></span><div class="rule-separator"></div>'+
      '<span class="rule-range">'+esc(t('Unknown mastering peak'))+'</span>'+select('unknown','Profile for unknown mastering peak',rules.unknown)+'<span></span></div>'+
      (rules.error?'<p class="bad rule-error" role="alert">'+esc(t(rules.error))+'</p>':'')+
      '<div class="rule-actions"><button data-rule-action="add"'+(busy||rules.bands.length>=16?' disabled':'')+'>＋ '+esc(t('Add threshold'))+'</button><div class="actions"><button data-rule-action="cancel"'+disabled+'>'+esc(t('Cancel'))+'</button><button class="primary" data-rule-action="save"'+disabled+'>'+esc(t('Save rules'))+'</button></div></div></div></div>';
  }
  const assignmentDvTitle='Dolby Vision TV-Led metadata';
  const assignmentDvHelp='With a compatible profile, CB1 automatically adjusts the peak declared to the display. Adaptive HDR also recalculates the scene statistics (L1) and resets any L3 offsets.';
  function assignmentDvInfo(c){
    if(!c.dvMetadata)return '';
    return '<button type="button" class="setting-info-trigger" data-assignment-dv-info'+
      ' aria-label="'+esc(t(assignmentDvTitle))+'" aria-haspopup="dialog" aria-controls="setting-info-popover" aria-expanded="false">'+
      '<span aria-hidden="true">i</span></button>';
  }
  function assignmentRow(c){
    const key=c.key,label=circuitLabel(c),saved=catalogue.profileRules?.[key],editing=ruleDrafts.get(key),busy=ruleBusy.has(key),mode=editing?'peak':saved?.mode;
    const note=key==='dv-hdr10-calibrated'?' · '+nativeText(40864,'Turn off TV tone mapping'):'';
    const caption='<div><div class="setting-title"><strong>'+esc(label)+'</strong>'+assignmentDvInfo(c)+'</div>'+
      '<p class="muted">'+esc(routes[c.route]+note)+'</p></div>';
    const staticSelect='<select class="assign-select" aria-label="Profile for '+esc(label)+'" data-circuit="'+esc(key)+'"'+(busy?' disabled':'')+'>'+profileOptions(key)+'</select>';
    if(!saved||catalogue.profileRulesError)return '<div class="assignment-row">'+caption+staticSelect+'</div>';
    const disabled=busy?' disabled':'';
    const modeButtons='<div class="rule-modes" role="group" aria-label="'+esc(label)+' profile selection">'+
      ['static','peak'].map(m=>'<button data-rule-action="'+m+'" aria-pressed="'+(mode===m)+'"'+disabled+'>'+esc(t(m==='static'?'Fixed':'By mastering peak'))+'</button>').join('')+'</div>';
    const rules=editing||saved,issue=ruleProfiles(rules).map(id=>ruleProfileIssue(c,id,catalogue.profiles)).find(Boolean);
    const summary='<div class="rule-summary"><span>'+(rules.bands.length+1)+' '+esc(t('ranges · unknown'))+(issue&&!editing?'<small class="bad">'+esc(issue)+'</small>':'')+'</span>'+
      (editing?'<span class="good">'+esc(t('Editing'))+'</span>':'<button data-rule-action="edit" aria-expanded="false"'+disabled+'>'+esc(t('Edit rules'))+'</button>')+'</div>';
    const profileControl=mode==='peak'?summary:staticSelect;
    return '<div class="rule-circuit" data-rule-circuit="'+esc(key)+'"><div class="rule-row">'+caption+modeButtons+profileControl+'</div>'+
      (editing?renderRuleEditor(c,editing,busy):'')+'</div>';
  }
  function renderAssignments(){
    const root=$('assignment-list'),open=new Set([...root.querySelectorAll('details[open]')].map(d=>d.dataset.source)),first=!root.children.length||!root.querySelector('details');
    if(root.contains(infoTrigger))closeSettingInfo();
    const circuits=catalogue.circuits.filter(c=>c.selectable!==false);
    const sources=[...new Set(['Dolby Vision','HDR10','HDR10+','HLG','SDR',...circuits.map(c=>c.source||'Other')])].filter(source=>circuits.some(c=>(c.source||'Other')===source));
    const groups=sources.map((source,i)=>'<details class="panel settings-group" data-source="'+esc(source)+'"'+((first?i===0:open.has(source))?' open':'')+'><summary>'+esc(source)+'</summary>'+
      circuits.filter(c=>(c.source||'Other')===source).map(assignmentRow).join('')+'</details>').join('');
    root.innerHTML=(catalogue.profileRulesError?'<p class="bad" role="status">'+esc(t('Mastering peak rules unavailable. You can still change fixed profiles.'))+'</p>':'')+
      (groups||'<p class="muted">No playback circuits reported by Kodi.</p>');
  }
  async function saveRules(c,rules,mode){
    const key=c.key,args=profileRulesPayload(c,rules,mode,catalogue.profiles);
    ruleBusy.add(key);renderAssignments();let saved=false;
    try{
      await api('saveProfileRules',args);saved=true;ruleDrafts.delete(key);
      await refreshCatalogue();notice(mode==='peak'?'Mastering peak rules saved.':t('Fixed profile saved.'));
    }catch(e){
      if(!saved)await refreshCatalogue().catch(()=>{});
      const messages={
        conflict:'Rules changed elsewhere. Cancel and reopen the editor to reload them.',
        'unsupported-profile':'A selected profile is unavailable or incompatible with this circuit.',
        'target-mismatch':'A selected profile is incompatible with the current circuit target.',
        'target-changed':'The display target changed. Check the target and try again.',
        'target-unavailable':'The circuit target is unavailable. Use the fixed profile or no profile until the target is available.',
        'storage-error':'Kodi could not read or save the rules.'
      };
      throw Error(saved?'Rules saved, but the catalogue could not be reloaded.':messages[e.message]||e.message);
    }finally{ruleBusy.delete(key);renderAssignments();}
  }
  $('assignment-list').addEventListener('click',handle(async e=>{
    const help=e.target.closest('[data-assignment-dv-info]');
    if(help){showSettingInfo(help,t(assignmentDvTitle),[t(assignmentDvHelp)]);return;}
    const button=e.target.closest('button[data-rule-action]');
    if(!button)return;
    const key=button.closest('[data-rule-circuit]').dataset.ruleCircuit,c=circuit(key),saved=catalogue.profileRules?.[key];
    if(!saved||catalogue.profileRulesError||ruleBusy.has(key))return;
    const action=button.dataset.ruleAction,editing=ruleDrafts.get(key);
    if(action==='static'){
      if(editing&&ruleDraftChanged(editing,initialRuleDraft(saved)))
        throw Error(t('Save or cancel your changes before switching to Fixed.'));
      ruleDrafts.delete(key);
      if(saved.mode==='peak')await saveRules(c,saved,'static');
      else if(editing)renderAssignments();
      return;
    }
    if(action==='peak'||action==='edit'){
      if(!editing){
        ruleDrafts.set(key,initialRuleDraft(saved));
        renderAssignments();
      }
      return;
    }
    if(!editing)return;
    if(action==='save'){
      try{await saveRules(c,editing,'peak');}
      catch(e){if(ruleDrafts.has(key)){editing.error=e.message;renderAssignments();}throw e;}
      return;
    }
    if(action==='cancel')ruleDrafts.delete(key);
    if(action==='add'&&editing.bands.length<16){
      const last=Number(editing.bands.at(-1)?.maxNits??0);
      editing.bands.push({maxNits:last>=0&&last<10000?Math.min(last+1000,10000):'',profile:editing.above});
    }
    if(action==='remove')editing.bands.splice(Number(button.dataset.index),1);
    renderAssignments();
  }));
  function rememberRuleInput(e){
    const field=e.target,container=field.closest('[data-rule-circuit]'),editing=container&&ruleDrafts.get(container.dataset.ruleCircuit);
    if(!editing)return;
    if(field.hasAttribute('data-rule-max')){
      editing.bands[Number(field.dataset.ruleMax)].maxNits=field.value;
      container.querySelectorAll('[data-rule-from]').forEach(label=>label.textContent=t('Over {n} · up to').replace('{n}',thresholdText(editing.bands[Number(label.dataset.ruleFrom)].maxNits)));
      container.querySelector('[data-rule-above]').textContent=ruleAbove(editing);
    }else if(field.hasAttribute('data-rule-field')){
      const key=field.dataset.ruleField;
      if(key.startsWith('band-'))editing.bands[Number(key.slice(5))].profile=field.value;
      else editing[key]=field.value;
    }
  }
  $('assignment-list').addEventListener('input',rememberRuleInput);
  $('assignment-list').addEventListener('change',rememberRuleInput);
  async function assign(select){
    const key=select.dataset.circuit,id=select.value,p=byId(id),args={circuit:key,id,profileRevision:p?.revision??'0',expectedId:catalogue.assignments[key]??'0'};
    try{
      select.disabled=true;await api('assign',args);notice('Circuit profile saved.');
    }finally{select.disabled=false;await refreshCatalogue();if(page==='playback-settings')renderPlaybackSettings();}
  }
  bind('profile-search',renderLibrary,'input');
  function guardEditorTransition(){
    if(liveBusy||saveBusy||openingEditor||settingsWriting||circuitSwitching||toneBusy||ruleBusy.size)throw Error('Wait for the current operation.');
  }
  const lastProfileKey='cb1-studio-last-profile';
  const picker=$('editor-profiles'),studioMenu=$('studio-sidebar');
  const remoteKey='cb1-studio-remote-return';
  let firstEntry=true,editorScroll=0,goingToRemote=false;
  function rememberProfile(){
    try{localStorage.setItem(lastProfileKey,String(row.id));}catch{}
  }
  function closeMenus(){
    if(picker.matches(':popover-open'))picker.hidePopover();
    if(studioMenu.matches(':popover-open'))studioMenu.hidePopover();
    if($('space-menu').matches(':popover-open'))$('space-menu').hidePopover();
  }
  let choiceMarkup='';
  function renderProfileChoices(){
    const active=editingContext(state,catalogue,circuitChoices);
    const groups=[[],[],[]];
    for(const p of catalogue.profiles){
      const group=equalId(p.id,active?.id)?0:p.route===active?.route&&!p.curveEnabled?1:2;
      groups[group].push('<button type="button" data-edit="'+esc(p.id)+'" aria-pressed="'+equalId(row?.id,p.id)+'">'+
        '<span>'+esc(p.name)+'</span><small>'+esc(routes[p.route])+'</small></button>');
    }
    const sections=['Now playing','Compatible profiles',active?'Other profiles':'Your profiles'];
    const html=groups.map((items,i)=>items.length?'<h3>'+esc(t(sections[i]))+'</h3>'+items.join(''):'').join('');
    const list=$('editor-choices');
    if(choiceMarkup===html)return;
    const focused=list.contains(document.activeElement)?document.activeElement.dataset.edit:null;
    choiceMarkup=html;
    list.innerHTML=html;
    if(focused)Array.from(list.querySelectorAll('button')).find(b=>b.dataset.edit===focused)?.focus({preventScroll:true});
  }
  picker.addEventListener('beforetoggle',e=>{
    if(e.newState!=='open')return;
    renderProfileChoices();
    if(page==='editor')refreshCatalogue().catch(e=>notice(e.message,true));
  });
  function remoteEdit(){
    try{
      const saved=sessionStorage.getItem(remoteKey);
      if(!saved)return;
      // Going back from Remote restores the original referrer, not Remote's URL.
      if(['back_forward','reload'].includes(performance.getEntriesByType('navigation')[0]?.type))return JSON.parse(saved);
      const previous=new URL(document.referrer);
      if(previous.origin===location.origin&&/^\/cb1\/remote\/?$/.test(previous.pathname))return JSON.parse(saved);
    }catch{}
  }
  function pendingRules(){
    return [...ruleDrafts].filter(([key,edit])=>{
      const saved=catalogue.profileRules?.[key];
      return saved&&ruleDraftChanged(edit,initialRuleDraft(saved));
    });
  }
  const editScrollPane=()=>tab==='tone'?$('tone-controls'):$('tweak-panel');
  function rememberRemoteEdit(){
    const rules=pendingRules();
    if(!draft&&!rules.length)return;
    const scroll=editScrollPane().scrollTop;
    const edit=draft?{id:row.id,revision:row.revision,draft:dirty?draft:null,tab,scroll,y:editorScroll,image:$('editor').classList.contains('show-image'),
      nearBlack,graphView,graphToggles,inputPeakManual,manualInputPeak,fullFrame,refs:references.map(r=>r?.id)}:{};
    sessionStorage.setItem(remoteKey,JSON.stringify({...edit,rules}));
    goingToRemote=true;
  }
  window.addEventListener('pageshow',event=>{
    goingToRemote=false;
    if(event.persisted)try{sessionStorage.removeItem(remoteKey);}catch{}
  });
  async function enterEditor(){
    const resume=remoteEdit();
    for(const [key,rules] of resume?.rules??[]){
      if(catalogue.profileRules?.[key]&&!ruleDrafts.has(key))ruleDrafts.set(key,rules);
    }
    if(resume&&!resume.id&&ruleDrafts.size){
      showPage('assignments');
      try{sessionStorage.removeItem(remoteKey);}catch{}
      return;
    }
    if(resume&&(resume.draft||byId(resume.id))){
      await openEditor(resume.id,resume);
      return;
    }
    let lastId;
    try{lastId=localStorage.getItem(lastProfileKey);}catch{}
    const entry=studioEntry(state,catalogue,circuitChoices,lastId);
    if(entry.id!=null)return openEditor(entry.id);
    if(page!=='profiles')showPage('profiles');
    if(entry.page==='new')formProfile(entry.route);
    if(entry.page==='choose')picker.showPopover();
  }
  async function navigate(to){
    closeMenus();
    firstEntry=false;
    if(page===to)return;
    guardEditorTransition();
    if(presetPending())throw Error('Wait for the current preset.');
    if(to==='editor'){
      if(!draft)return enterEditor();
      const active=state.player?.playing?circuit(state.playback?.circuit):null;
      editCircuit=active?.route===draft.route?active.key:'';
      showPage('editor');
      renderEditor();updatePlayer();queuePreview();updateCaps();
      window.scrollTo(0,editorScroll);
      return;
    }
    if(page==='editor'&&live){
      dialog(t('Leave profile?'),'<p>'+esc(t('Stop Live Edit and keep your draft?'))+'</p>',t('Leave'),async()=>{
        guardEditorTransition();await restoreForCircuitSwitch();showPage(to);
      });return;
    }
    showPage(to);
  }
  function matchingAudioSink(a){
    const sink=state.audioOutput;
    return a?.output&&String(state.player?.serial)===String(a.serial)&&a.output===sink?.codec?sink:null;
  }
  const audioPage=window.CB1Audio?.($('omniphony'),api,t,notice,{
    localise:item=>localizedSetting(item),label:playbackSettingLabel,control,parse:playbackSettingValue,
    output:a=>matchingAudioSink(a)?studioOutputSummary(state,t,languageTag).audio||a.output:a.output,
    passthrough:a=>{
      const sink=matchingAudioSink(a);
      if(sink?.mode!=='Passthrough')return;
      return sink.codec;
    }
  });
  function showPage(to){
    if(page==='editor'&&to!=='editor'){
      guardEditorTransition();if(live)throw Error('Restore Live Edit before leaving the profile.');
      editorScroll=window.scrollY;
    }
    if(to==='remote'){
      rememberRemoteEdit();
      window.location.assign('/cb1/remote/');
      return;
    }
    closeSettingInfo();page=to;all('.page').forEach(s=>s.hidden=s.id!==to);document.body.classList.toggle('editing',to==='editor');
    all('nav button').forEach(b=>{if(b.dataset.page===to)b.setAttribute('aria-current','page');else b.removeAttribute('aria-current');});
    if(to!=='editor'){clearTimeout(previewTimer);previewTimer=0;clearTimeout(liveTimer);clearCapture('Unavailable','No capture on this page');}
    audioPage?.show(to==='omniphony');
    if(to==='logs')loadLog();
    if(to==='profiles'||to==='assignments')refreshCatalogue().catch(e=>notice(e.message,true));
    if(to==='playback-settings'){loadPlaybackSettings(true);refreshCatalogue().catch(e=>notice(e.message,true));}
    if(to==='display'){renderDisplay();renderOutputSettings();renderActiveSignal();loadPlaybackSettings(true);}
    if(to==='system'){loadBuildInfo();openSystem();}
    notice('');window.scrollTo(0,0);
  }
  document.querySelector('nav').addEventListener('click',handle(e=>{if(e.target.dataset.page)return navigate(e.target.dataset.page);}));
  $('open-remote').addEventListener('click',handle(e=>{
    e.preventDefault();$('space-menu').hidePopover();return navigate('remote');
  }));
  $('profile-options').addEventListener('click',e=>{
    if(e.target.closest('button')&&$('profile-options').matches(':popover-open'))$('profile-options').hidePopover();
  });
  bind('mobile-player',()=>{
    const open=$('editor').classList.toggle('show-player');
    $('mobile-player').setAttribute('aria-expanded',String(open));
  });
  const scopeTabs=all('.scope-tabs button');
  scopeTabs.forEach(button=>button.addEventListener('click',()=>{
    scopeTabs.forEach(b=>b.setAttribute('aria-pressed',String(b===button)));
    requestAnimationFrame(()=>analyzer?.draw());
  }));
  for(const shortcut of all('.scope-shortcuts button')){
    shortcut.addEventListener('click',()=>{
      const scope=shortcut.getAttribute('aria-controls');
      $('analyzer-toggle').click();
      $(scope).closest('.analyzer-chart').querySelector('select').focus();
    });
  }
  function sheetHeading(id,label){
    return '<div class="sheet-heading"><h2>'+esc(t(label))+'</h2><button type="button" aria-label="'+
      esc(t('Close'))+'" popovertarget="'+id+'" popovertargetaction="hide">×</button></div>';
  }
  function sheetTitles(){
    for(const [id,title] of [['studio-sidebar','CB1 Studio'],['profile-options','Profile actions'],['graph-tools','Input peak'],
      ['playback-menu','Playback'],['editor-profiles','Profiles']]){
      const root=$(id);
      root.querySelector('.sheet-heading')?.remove();
      root.insertAdjacentHTML('afterbegin',sheetHeading(id,title));
    }
  }
  function mobileView(image){
    $('editor').classList.remove('show-player');
    $('mobile-player').setAttribute('aria-expanded','false');
    $('editor').classList.toggle('show-image',image);
    $('mobile-image').setAttribute('aria-pressed',String(image));
    $('mobile-curve').setAttribute('aria-pressed',String(!image));
    $('mobile-graph-settings').hidden=image||tab!=='tone';
    if(!image&&draft&&tab==='tone')requestAnimationFrame(()=>{renderGraph();queueSliderLayout();});
  }
  bind('mobile-image',()=>mobileView(true));
  bind('mobile-curve',()=>mobileView(false));
  bind('back-profiles',()=>navigate('profiles'));
  document.addEventListener('change',handle(e=>{if(e.target.matches('.assign-select'))return assign(e.target);}));
  function changeProfile(action){
    closeMenus();
    firstEntry=false;
    guardEditorTransition();
    if(presetPending())throw Error('Wait for the current preset.');
    if(!dirty&&!live)return action();
    dialog(t('Leave profile?'),'<p>'+esc(t('Unsaved changes will be discarded. If Live Edit is active, Studio will request Restore.'))+'</p>',t('Leave'),async()=>{
      guardEditorTransition();
      if(live)await restoreForCircuitSwitch();
      return action();
    });
  }
  function editProfile(id){
    if(equalId(row?.id,id)&&!profileChanged())return navigate('editor');
    return changeProfile(()=>openEditor(id));
  }
  for(const list of ['profile-list','editor-choices'])bind(list,e=>{
    const button=e.target.closest('button[data-edit]');
    if(button)return editProfile(button.dataset.edit);
  });
  bind('edit-playing',()=>{
    const active=editingContext(state,catalogue,circuitChoices);
    if(active&&byId(active.id))return editProfile(active.id);
  });
  function formProfile(route){
    const active=state.player?.playing?circuit(state.playback?.circuit):null;
    const initialRoute=route??(active?.advanced?active.route:2);
    const suggestedTarget=route=>{
      const target=state.target;
      return active?.route===route&&target?.circuit===active.key&&target.available&&Number.isFinite(target.peak)&&
        (route!==3||target.peak<10000) ? target.peak : route===1||route===3?1000:100;
    };
    dialog('New profile',nameInput('')+
      field('Route','route-input','<select id="route-input">'+routes.map((r,i)=>option(i,r,i===initialRoute)).join('')+'</select>')+
      '<p class="muted">HDR includes Dolby Vision, HDR10, HDR10+ and HLG on compatible circuits.</p>',
      'Create profile',async()=>{
        const route=Number($('route-input').value),name=nameValue();
        const fixed=profileBases[route].find(([key])=>key===defaultConversionBases[route]),targetNits=fixed?.[2]??suggestedTarget(route);
        if(!Number.isFinite(targetNits))throw Error('Enter a valid target peak.');
        const {advanced}=await api('advancedPreset',{shadowPreset:'default',highlightPreset:'default'});
        const settings={...advanced,autoPeak:!fixed,tonalRanges:[]};
        if(fixed){
          settings.baseCurve=fixed[0];
          settings.conversionPreset=true;
        }
        const profile={name,route,targetNits,curveEnabled:false,points:[],tweaks:{},advanced:settings};
        const result=await api('create',{profile});await refreshCatalogue();await openEditor(result.profile.id);
      });
  }
  for(const id of ['new-profile','picker-new'])bind(id,()=>changeProfile(()=>{formProfile();return true;}));
  for(const id of ['import-json','picker-import'])bind(id,()=>changeProfile(()=>{
    dialog('Import portable profile','<p>Import a version 1 JSON profile as a new independent profile.</p><input id="json-file" type="file" accept=".json,application/json">'+nameInput(''),'Import profile',async()=>{
      const file=$('json-file').files[0];if(!file||file.size>1500000)throw Error('Choose a JSON file smaller than 1.5 MB.');
      const doc=JSON.parse(await file.text());
      if(doc.version!==1||!doc.profile||doc.profile.id!==undefined||doc.profile.revision!==undefined)throw Error('Invalid portable profile.');
      const profile=copy(doc.profile);if($('name-input').value.trim())profile.name=nameValue();
      const result=await api('create',{profile});await refreshCatalogue();await openEditor(result.profile.id);
    });
    return true;
  }));
  function profileChanged(){
    return row&&!equalId(row.revision,byId(row.id)?.revision);
  }
  async function openEditor(id,resume){
    guardEditorTransition();if(live)throw Error('Restore Live Edit before opening another profile.');
    openingEditor=true;
    try{
    const version=draftVersion;
    const result=resume?.draft&&!byId(id)?{profile:{...resume.draft,id,revision:resume.revision}}:await entryRead('profile',{id});
    if(!signedIn||!equalId(result.profile?.id,id))throw Error('Profile unavailable.');
    if(version!==draftVersion)throw Error('The draft changed. Please try again.');
    if(liveBusy||live||saveBusy)throw Error('Wait for the current profile operation.');
    row=result.profile;draft=portable(row).profile;baseline=copy(draft);dirty=false;draftVersion++;intentVersion++;live=null;
    rememberProfile();
    if(resume?.draft){
      draft=resume.draft;dirty=true;
      row.revision=resume.revision;
    }
    try{sessionStorage.removeItem(remoteKey);}catch{}
    selectedSlot=0;references=[null,null];referenceErrors=['',''];referenceEpoch=referenceEpoch.map(v=>v+1);
    const active=state.player?.playing?circuit(state.playback?.circuit):null;
    editCircuit=active?.route===draft.route?active.key:'';
    $('tonal-filters')?.replaceChildren();
    $('fold-base').setAttribute('aria-expanded','true');
    setSimulation(false);
    dynamic=null;tab=resume?.tab??'tone';mobileView(!!resume?.image);setFrameFit(resume?.fullFrame??true);previewPoints=[];previewMarkers={};previewContext=null;
    baseOptions=[];toneFeedback='';expansionFeedback='';
    graphToggles.fill(true);nearBlack=resume?.nearBlack??false;graphView=resume?.graphView??'source';
    if(resume){inputPeakManual=resume.inputPeakManual;manualInputPeak=resume.manualInputPeak;}
    transitionUnits.shadow=draft.advanced?.shadowRelative?'percent':'nits';
    transitionUnits.highlight=draft.advanced?.highlightRelative?'percent':'nits';showPage('editor');
    renderComparisonOptions();renderEditor();await updateCaps();queuePreview();updatePlayer();refreshCircuits();
    }finally{openingEditor=false;if(page==='editor')renderLive();}
    if(resume){
      if(profileChanged())notice(t('Profile changed in Kodi. Save your draft as a new profile.'),true);
      for(const [index,ref] of resume.refs.entries())if(ref&&byId(ref))loadReference(index,ref);
      Object.assign(graphToggles,resume.graphToggles);
      renderGraph();
      editScrollPane().scrollTop=resume.scroll;
      window.scrollTo(0,resume.y);
    }
  }
  async function updateCaps(){
    const chosen=editCircuit;if(!chosen)return;
    try{const caps=await api('capabilities',{circuit:chosen});if(editCircuit===chosen)dynamic=caps;}catch(e){dynamic=null;notice(e.message,true);}
    if(page==='editor'&&editCircuit===chosen){renderOutput();renderQuick();renderTweaks();renderLive();}
  }
  function markDirty(sample){
    if(live)holdEditedPicture();
    draftVersion++;intentVersion++;dirty=JSON.stringify(draft)!==JSON.stringify(baseline);$('profile-name').textContent=draft.name;
    if(live){waitCapture('Pending','Waiting for the revised picture');queueUpdate();}
    queuePreview(false,sample);renderLive();
  }
  function renderEditor(){
    $('profile-name').textContent=draft.name;
    $('mobile-image').textContent=t('Preview');
    $('mobile-curve').textContent=t(tab==='tone'?'Curve':({color:'Color',calibration:'Calibration',luminance:'Luminance'}[tab]||'Profile settings'));
    all('.tabs button').forEach(b=>b.setAttribute('aria-selected',String(b.dataset.tab===tab)));
    $('mobile-graph-settings').hidden=tab!=='tone'||$('editor').classList.contains('show-image');
    $('graph-panel').hidden=tab!=='tone';$('tone-controls').hidden=tab!=='tone';$('tweak-panel').hidden=tab==='tone';
    renderInputPeak();renderOutput();renderQuick();renderTweaks();renderLive();renderGraph();
  }
  document.querySelector('.tabs').addEventListener('click',e=>{
    const next=e.target.closest('[data-tab]')?.dataset.tab;
    if(!next||next===tab)return;
    tab=next;
    mobileView(false);
    setFrameFit(true);
    renderEditor();
    if(tab==='tone')queuePreview();
  });
  function presetFitsCircuit(profile,key){
    if(!profile.advanced?.conversionPreset)return true;
    if(unavailableBase(circuit(key),profile))return false;
    if(profile.advanced.baseCurve===st2094)
      return circuit(key)?.st2094Base===true && circuit(key)?.route===profile.route;
    if(usesNativeBase(profile)||filtersUseSource(profile))return circuit(key)?.route===profile.route;
    return profile.route===1?['sdr-hdr10','sdr-expanded-dv','sdr-lldv-rendering'].includes(key):
      ['hdr10-sdr','hdr10plus-sdr','hlg-sdr','dv-sdr'].includes(key);
  }
  function inputPeakFor(profile){
    const hdr=profile.route>=2,playing=Boolean(state.player?.playing||live);
    const locked=state.player?.playing!==false||playing||!hdr;
    if(!hdr)return {locked,peak:100,kind:'SDR reference'};
    if(!playing)return {locked,peak:!locked&&inputPeakManual?manualInputPeak:simulatedSourcePeak,kind:'Simulation'};
    const active=state.playback?.circuit,target=state.target;
    const detached=Boolean(!circuitSwitching&&active&&(active!==editCircuit||!presetFitsCircuit(profile,editCircuit)));
    const route=target?.route??circuit(active)?.route;
    if(detached&&Number.isInteger(route)&&route<2)
      return {locked,peak:simulatedSourcePeak,kind:'Simulation',detached};
    const peak=target?.fixedSourcePeak;
    if(circuitSwitching||!active||target?.circuit!==active||!target.available||!Number.isFinite(peak)||peak<=0||peak>10000){
      if(detached)return {locked,peak:simulatedSourcePeak,kind:'Simulation',detached};
      return {locked,kind:'Waiting for playback metadata'};
    }
    const kind=({mastering:'Mastering peak','content-light':'MaxCLL',fallback:'Fallback',hlg:'HLG reference'})[target.fixedSourcePeakKind];
    return {locked,peak,kind:kind??'Video metadata',detached};
  }
  function currentRef(profile=draft,editing=false){
    const target=state.target;
    const native=!circuitSwitching&&state.player?.playing&&target?.circuit===editCircuit&&target.available&&
      presetFitsCircuit(profile,editCircuit)&&(profile.advanced?.conversionPreset||profile.advanced?.autoPeak||target.peak>=profile.targetNits)&&
      [target.peak,target.black,target.white].every(Number.isFinite)?target:null;
    const a=profile.advanced;
    const inheritedPeak=a?.autoPeak&&native&&(native.peak<10000||a.conversionPreset&&!usesNativeBase(profile))?native.peak:null;
    const base=usesNativeBase(profile);
    const fixedST=a?.baseCurve===st2094;
    const displayTarget=base&&(native?.circuit==='dv-lldv'&&!isDynamicExpansion(a?.baseCurve)||
      fixedST&&native?.circuit==='dv-hdr10-calibrated')?native.peak:null;
    const managesPeak=base&&['dv-hdr10'].includes(native?.circuit);
    const lldvSdr=native?.circuit==='sdr-lldv-rendering';
    const peak=displayTarget??(lldvSdr?inheritedPeak??Math.min(profile.targetNits,native.peak):
      base&&native&&!managesPeak?Math.min(profile.targetNits,native.peak):inheritedPeak??profile.targetNits);
    const baseDomain=profile.route===0?profile.targetNits:10000;
    const openExpansion=isDynamicExpansion(a?.baseCurve)&&!a.dynamicExpansion?.limitHighlights;
    const domain=lldvSdr?native.peak:
      base?(managesPeak?(openExpansion?Math.max(peak,native.peak):peak):native?.peak??baseDomain):
      a?.conversionPreset?peak:native?.peak??profile.targetNits;
    const black=profile.blackNits>=0?profile.blackNits:native?.black??0;
    const white=profile.advanced?.referenceWhiteNits||
      Math.min(native?.white??([1,3].includes(profile.route)?203:100),peak);
    const dynamicPeak=(profile===draft||editing)&&isDynamicBase(a?.baseCurve)&&native&&captureFresh&&
      captureMatches(captureFrame,displayedReceipt())&&Array.isArray(captureFrame.dynamicPeakNits)?
        captureFrame.dynamicPeakNits:undefined;
    const input=inputPeakFor(profile);
    const sceneSource=dynamicPeak?[captureSerial,captureFrame.generation,captureFrame.stream].join(':'):null;
    return {black,white,peak,domain,source:input.peak,input,circuit:native?.circuit,native,inheritedPeak,displayTarget,dynamicPeak,sceneSource};
  }
  const compressionThresholdLimit=peak=>Math.max(0,Math.floor(nextNits(peak,-1)*100)/100);
  function nextNits(value,direction){
    const data=new Float32Array([value]),bits=new Uint32Array(data.buffer);
    bits[0]+=direction;
    return data[0];
  }
  function transitionLimits(group,ref){
    const peak=Math.fround(ref.peak),black=Math.fround(ref.black),white=Math.fround(ref.white);
    const shadow=group==='shadow',lo=shadow?black:white,hi=shadow?white:peak;
    if(!(hi>lo))return null;
    return {lo,hi,min:shadow?nextNits(lo,1):lo,max:shadow?hi:nextNits(hi,-1)};
  }
  const transitionUnits={shadow:'nits',highlight:'nits'};
  function transitionValue(group,levels){
    const a=draft.advanced,n=a[group+'Transition'];
    const fraction=group==='shadow'?.1:a.highlightPreset==='detail'?.5:.65;
    return n&&!a[group+'Relative']?n:levels.lo+(n||fraction)*(levels.hi-levels.lo);
  }
  function clampTransition(value,levels){
    return Math.max(levels.min,Math.min(levels.max,Math.fround(value)));
  }
  function transitionInputValue(value,levels,percent){
    const display=percent?(value-levels.lo)/(levels.hi-levels.lo)*100:value;
    return Number(display.toPrecision(6));
  }
  function selectedProfile(){
    return selectedSlot ? references[selectedSlot-1]?.profile : draft;
  }
  function referenceReady(i){
    const r=references[i];
    if(!r?.profile)return false;
    const ref=currentRef(),levels=currentRef(r.profile);
    return (!live||Boolean(ref.native&&levels.native))&&compatibleReference(draft,r.profile,ref,levels)&&currentReferenceSample(r,levels);
  }
  function renderComparisonOptions(){
    if(!draft||!row)return;
    for(let i=0;i<2;i++){
      const current=references[i]?.id,other=references[1-i]?.id;
      const list=catalogue.profiles.filter(p=>!equalId(p.id,row.id)&&!equalId(p.id,other)&&p.route===draft.route&&
        Math.abs(currentRef(p).peak-currentRef().peak)<.001&&!p.curveEnabled);
      $('compare-ref-'+(i+1)).innerHTML=option('',t('None'),!current)+list.map(p=>option(p.id,p.name,equalId(p.id,current))).join('');
      if(current&&!list.some(p=>equalId(p.id,current)))$('compare-ref-'+(i+1)).insertAdjacentHTML('beforeend',option(current,references[i].profile?.name||'Saved snapshot',true));
    }
    renderComparisons();
  }
  const compareReferenceTrigger=$('compare-reference-trigger'),compareReferenceMenu=$('compare-reference-menu');
  function renderComparisons(){
    if(!draft)return;
    const locked=saveBusy||openingEditor||live?.receipt.restoring||presetPending()||toneBusy||circuitSwitching;
    $('compare-view-editable').setAttribute('aria-pressed',String(selectedSlot===0));
    $('compare-view-editable').disabled=Boolean(locked);
    const referenceLocked=Boolean(locked||!draft.advanced||draft.curveEnabled);
    compareReferenceTrigger.disabled=referenceLocked;
    for(let i=0;i<2;i++){
      const r=references[i],slot=i+1,button=$('compare-view-'+slot);
      $('compare-ref-'+slot).disabled=referenceLocked;
      button.disabled=Boolean(locked||!referenceReady(i));
      button.setAttribute('aria-pressed',String(selectedSlot===slot));
      button.title=r?.profile?.name||'No saved reference';
      const graphReady=Boolean(r?.ready&&graphSample(r)?.length);
      const legend=$('legend-ref-'+slot);
      legend.hidden=!r?.id;
      legend.disabled=!graphReady;
      $('compare-ref-status-'+slot).textContent=referenceErrors[i]||(r?.loading?'Loading…':
        r?.ready?(graphReady?'':'Graph requires matching input axes.'):r?'Sampling…':'');
      $('compare-ref-status-'+slot).classList.toggle('bad',Boolean(referenceErrors[i]));
    }
  }
  function chooseView(slot){
    if(slot===selectedSlot)return;
    if(saveBusy||openingEditor||live?.receipt.restoring||presetPending()||toneBusy||circuitSwitching)throw Error('Wait for the current profile operation.');
    if(slot&&!referenceReady(slot-1))throw Error('Reference preview unavailable.');
    selectedSlot=slot;intentVersion++;
    if(live){live.waitForTarget=false;waitCapture('Pending','Waiting for selected comparison picture');queueUpdate();}
    renderOutput();renderQuick();renderTweaks();renderLive();renderGraph();
  }
  function fallbackToEditable(i){
    if(selectedSlot!==i+1)return;
    selectedSlot=0;intentVersion++;
    if(live){live.waitForTarget=!currentRef().native;waitCapture('Pending','Waiting for editable profile');queueUpdate();}
    renderOutput();renderQuick();renderTweaks();
  }
  function clearReference(i,message=''){
    fallbackToEditable(i);references[i]=null;referenceErrors[i]=message;
    renderComparisonOptions();renderLive();renderGraph();
  }
  function invalidateReference(i,message){
    if(!references[i]?.profile)return;
    fallbackToEditable(i);
    references[i]=unavailableReference(references[i]);referenceErrors[i]=message;
    renderLive();renderGraph();
  }
  async function loadReference(i,id){
    if(saveBusy||openingEditor||live?.receipt.restoring||toneBusy||circuitSwitching){renderComparisonOptions();throw Error('Wait for the current profile operation.');}
    const epoch=++referenceEpoch[i],editorId=row.id;
    clearReference(i);graphToggles[i+1]=true;
    if(!id){queuePreview();return;}
    if(equalId(id,row.id)||equalId(id,references[1-i]?.id)){referenceErrors[i]='Choose a different saved profile.';renderComparisonOptions();return;}
    references[i]={id,loading:true,ready:false,points:[]};renderComparisonOptions();
    try{
      const result=await api('profile',{id});
      if(page!=='editor'||referenceEpoch[i]!==epoch||!equalId(row.id,editorId))return;
      const reference=portable(result.profile).profile;
      references[i]={id,revision:result.profile.revision,profile:reference,ready:false,points:[]};queuePreview();renderComparisons();
    }catch(e){
      if(page==='editor'&&referenceEpoch[i]===epoch&&equalId(row.id,editorId)){
        clearReference(i,e.message);queuePreview();
      }
    }
  }
  bind('compare-reference-trigger',()=>{
    if(compareReferenceMenu.matches(':popover-open')){compareReferenceMenu.hidePopover();return;}
    compareReferenceMenu.showPopover({source:compareReferenceTrigger});
  });
  compareReferenceMenu.addEventListener('toggle',()=>
    compareReferenceTrigger.setAttribute('aria-expanded',String(compareReferenceMenu.matches(':popover-open'))));
  window.addEventListener('resize',()=>{
    if(compareReferenceMenu.matches(':popover-open'))compareReferenceMenu.hidePopover();
  });
  bind('compare-ref-1',e=>loadReference(0,e.target.value),'change');
  bind('compare-ref-2',e=>loadReference(1,e.target.value),'change');
  bind('compare-view-editable',()=>chooseView(0));
  bind('compare-view-1',()=>chooseView(1));
  bind('compare-view-2',()=>chooseView(2));
  const isLegacy=()=>draft?.curveEnabled===true;
  const filters={
    compressor:['Highlight Compressor','M2 20C8 14 9 8 15 6Q18 5 22 5','Compress bright highlights above a soft knee'],
    shadowLift:['Shadow Lift','M2 19Q4 14 8 13T22 4','Lift shadows below a threshold with optional black lift'],
    expansion:['Highlight Expansion','M2 20Q16 18 21 3','Increase highlight separation progressively'],
    lowShelf:['Low Shelf','M2 7h5C12 7 12 17 17 17h5','Raise or lower shadows with a smooth transition'],
    highShelf:['High Shelf','M2 17h5C12 17 12 7 17 7h5','Raise or lower the bright range by a fixed gain'],
    around:['Midtone Band','M2 17C9 17 7 6 12 6S15 17 22 17','Adjust a local range around a center'],
    offset:['Luminance Offset','M2 17L16 3M8 21L22 7','Shift the entire output curve by a fixed number of nits']
  };
  const legacyFilters={
    below:['Legacy Shadows',filters.lowShelf[1]],
    above:['Legacy Highlights',filters.highShelf[1]]
  };
  const shadowCompressor=['Shadow Compressor',filters.shadowLift[1],'Lift low luminance below a soft knee while preserving black'];
  const filterIcon=path=>'<svg class="filter-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="'+path+'"/></svg>';
  const filterChevron='<svg class="filter-chevron" viewBox="0 0 12 12" aria-hidden="true"><path d="m3 4.5 3 3 3-3"/></svg>';
  const basePicker=$('base-curve'),baseOptionsMenu=$('base-curve-options');
  basePicker.insertAdjacentHTML('beforeend',filterChevron);
  let sliderLayoutFrame=0;
  function queueSliderLayout(){
    if(sliderLayoutFrame)return;
    sliderLayoutFrame=requestAnimationFrame(()=>{
      sliderLayoutFrame=0;
      for(const row of document.querySelectorAll('.tonal-row,#compressor-controls')){
        if(!row.getClientRects().length)continue;
        const fields=[...row.querySelectorAll('.tonal-cell:has(.tonal-slider),.compressor-field:has(input[type=range])')];
        const compact=fields.some(field=>{
          const number=field.querySelector('.tonal-value,.recipe-adjust');
          const label=field.closest('.tonal-cell')?.querySelector('.tonal-field-label')??field.querySelector('label');
          const lineHeight=parseFloat(getComputedStyle(label).lineHeight);
          return field.clientWidth-number.offsetWidth<46||label.scrollWidth>label.clientWidth+1||
            label.offsetHeight>lineHeight+1;
        });
        row.classList.toggle('compact-sliders',compact);
      }
    });
  }
  const adjustmentResize=new ResizeObserver(()=>{
    queueSliderLayout();
  });
  adjustmentResize.observe($('output-controls'));
  adjustmentResize.observe($('quick-controls'));
  const gammaChoices=Array.from({length:11},(_,i)=>(i+18)/10);
  function renderGamma(select,value){
    const choices=gammaChoices.includes(value)||!value?gammaChoices:[...gammaChoices,value].sort((a,b)=>a-b);
    const options=option(0,t('Default'))+choices.map(n=>option(n,num(n))).join('');
    if(select.dataset.options!==options){select.innerHTML=options;select.dataset.options=options;}
    select.value=value;
  }
  const rangeShapes=[['standard','Standard'],['progressive','Progressive'],['late','Late']];
  const maxTonalFilters=4;
  const hasTonal=()=>Array.isArray(draft?.advanced?.tonalRanges);
  const resolvedTonePeak=ref=>previewContext?.version===previewVersion&&Number.isFinite(previewContext.resolvedPeak)
    ?previewContext.resolvedPeak:ref.peak;
  const resolvedFilterPeak=ref=>filtersUseSource(draft)?sourceFilterDomain(draft.route,resolvedTonePeak(ref)):resolvedTonePeak(ref);
  const filterBlack=ref=>filtersUseSource(draft)||draft.route===2&&profileBases[2].some(([key,,peak])=>
    peak&&draft.advanced?.baseCurve===key)?0:ref.black;
  const toneLocked=()=>Boolean(selectedSlot||isLegacy()||toneBusy||circuitSwitching||pendingPreset('shadow')||pendingPreset('highlight'));
  bind('fold-base',()=>{
    const fold=$('fold-base');
    fold.setAttribute('aria-expanded',String(fold.getAttribute('aria-expanded')!=='true'));
    queueSliderLayout();
  });
  function renderOutput(){
    if(!draft)return;
    const a=draft.advanced,number=$('output-peak-nits'),inherited=Boolean(a?.autoPeak);
    const choices=profileBases[draft.route],key=a?.baseCurve??'',base=choices.find(([id])=>id===key);
    const fixed=Boolean(a?.conversionPreset&&base?.[2]),clf=Boolean(draft.clf||draft.lut);
    const expansion=hasHighlightExpansion(draft);
    const ref=currentRef(),peak=resolvedTonePeak(ref),hdr=draft.route===1||draft.route===3;
    if(number!==document.activeElement)number.value=ref.displayTarget??(inherited||fixed&&ref.circuit==='sdr-lldv-rendering'?peak:draft.targetNits);
    number.min=hdr?50:20;number.max=hdr?10000:500;
    number.disabled=Boolean(!a||toneLocked()||clf||fixed&&draft.route===1||ref.displayTarget!==null);
    syncBaseSteps(number);
    const gamma=$('sdr-output-gamma'),showGamma=draft.route===2&&hasTonal()&&Boolean(a?.conversionPreset);
    $('sdr-output-gamma-control').hidden=!showGamma;
    if(showGamma)renderGamma(gamma,base?.[3]??draft.gamma??0);
    gamma.disabled=!showGamma||toneLocked()||fixed;
    syncBaseSteps(gamma);
    const sourceLabel=$('output-peak-source');
    const manualTarget=ref.native?.manualLldvTarget||ref.native?.circuit==='dv-hdr10-calibrated';
    sourceLabel.textContent=ref.displayTarget!==null?nativeText(manualTarget?43877:43923,manualTarget?'TV profile':'Display EDID'):ref.inheritedPeak!==null?t('Circuit target'):'';
    number.labels[0]?.setAttribute('title',sourceLabel.textContent);
    status('output-peak-status',clf?t('Peak locked by CLF.'):'');
    const expansionInput=$('expansion-start-nits'),expansionStart=a?.expansionStartNits??expansionStartDefault;
    $('expansion-start-control').hidden=!expansion;
    if(expansionInput!==document.activeElement)expansionInput.value=decimalValue(expansionStart);
    expansionInput.max=Math.floor(nextNits(peak,-1)*100)/100;
    expansionInput.disabled=!expansion||toneLocked()||fixed;
    syncBaseSteps(expansionInput);
    const source=draft.route===0?Math.min(100,peak*.8):
      previewContext?.version===previewVersion?previewContext.sourcePeak:ref.source;
    const expansionStatus=expansionStart>=peak||Number.isFinite(source)&&expansionStart>=source
      ? t('Start must be below both peaks.')
      : Number.isFinite(source)&&peak<=source?t('Expansion needs a higher target peak.'):'';
    status('expansion-status',expansion?(expansionFeedback?t(expansionFeedback):expansionStatus):'');
    const compressor=hasTonal()&&a?.baseCurve===hdrCompressor;
    const dynamic=hasTonal()&&a?.baseCurve===dynamicCompression;
    const controls=$('compressor-controls');
    $('dynamic-compression-controls').hidden=!dynamic;
    for(const [key,label] of dynamicFields){
      const percent=key==='strength';
      const input=$('dynamic-compression-'+key);
      input.max=percent?100:compressionThresholdLimit(draft.targetNits);
      input.labels[0].textContent=t(label);
      renderDynamicField(input,a?.dynamicCompression?.[key],percent,!dynamic);
    }
    controls.hidden=!compressor;
    const expansionSettings=a?.dynamicExpansion;
    $('dynamic-expansion-controls').hidden=key!==dynamicExpansion||!expansionSettings;
    for(const [suffix,property,label] of expansionFields){
      const input=$('dynamic-expansion-'+suffix);
      input.setAttribute('aria-label',t(label));
      input.labels[0].title=t(label);
      renderDynamicField(input,expansionSettings?.[property],true,!expansionSettings);
    }
    const limiter=$('dynamic-expansion-limiter');
    limiter.setAttribute('aria-label',t('Limit highlights'));
    limiter.labels[0].title=t('Limit highlights');
    limiter.checked=Boolean(expansionSettings?.limitHighlights);
    limiter.disabled=toneLocked()||!expansionSettings;
    const speedAvailable=hasTonal()&&isDynamicBase(key)&&key!==adaptativeHdr;
    $('adaptation-speed-control').hidden=!speedAvailable;
    renderSpeed(a?.adaptationSpeed??1,!speedAvailable||toneLocked());
    queueSliderLayout();
    const fold=$('fold-base');
    if(fold.dataset.curve!==key){
      fold.dataset.curve=key??'';
      fold.setAttribute('aria-expanded','true');
    }
    fold.hidden=!hasTonal()||!$('base-fields').querySelector(':scope > :not(.output-peak-fields,[hidden])');
    const icon=$('base-compressor-icon');
    const baseGlyph=id=>!id||id===conversionIdentity?'M3 20 21 4':
      id===libplaceboCompression?'M2 21L8 12C12 6 14 4 22 4':
      id===dynamicCompression?filters.compressor[1]:
      id===adaptativeHdr?'M2 21Q8 5 22 3M2 21Q17 19 22 3':
      id===st2094?'M2 21L13 10Q16 7 22 7':
      id==='bt2408'?'M3 20 14 5H21':
      id==='sdr-reference'?'M3 20L11 10Q14 5 21 5':
      id==='sdr-bright-room'?'M3 20Q7 6 21 5':
      id==='bt2446-a'?'M3 20L8 13 14 8 21 6':
      id==='bt2446-a-inverse'?'M3 20L10 18 15 13 21 4':
      id==='sdr-extended-expansion'?'M3 20C15 18 18 16 21 3':
      id==='sdr-soft-expansion'?'M3 20Q16 15 21 4':
      isDynamicExpansion(id)?filters.expansion[1]:
      isDynamicBase(id)||id===hdrCompressor||id===st2094||draft.route===2&&id&&id!==conversionIdentity
      ?filters.compressor[1]:id===hdrExpansion||draft.route===1&&id&&id!==conversionIdentity
      ?filters.expansion[1]:'M3 19 21 5';
    const glyph=baseGlyph(key);
    if(icon.dataset.glyph!==glyph){icon.innerHTML=filterIcon(glyph);icon.dataset.glyph=glyph;}
    icon.hidden=!hasTonal();
    $('output-controls').classList.toggle('dynamic-base',isDynamicBase(key));
    $('dynamic-base-label').hidden=!isDynamicBase(key);
    for(const [field,label,unit,min,limit] of compressorFields){
      const input=$('compressor-'+field),slider=$('compressor-range-'+field);
      input.labels[0].textContent=t(label);
      input.nextElementSibling.textContent=unit==='stops'?t(unit):unit;
      slider.setAttribute('aria-label',t(label));
      const max=sameDestination(draft.route)&&field==='thresholdNits'?Math.floor(nextNits(peak,-1)*100)/100:limit;
      input.max=max;
      const value=a?.compressor?.[field];
      if(input!==document.activeElement)input.value=Number.isFinite(value)?sliderReadout(value,field):'';
      if(Number.isFinite(value)){
        if(slider!==document.activeElement)
          slider.value=tonalSliderPosition(field==='thresholdNits'?'anchorNits':field,min,max,value);
        slider.setAttribute('aria-valuetext',sliderReadout(value,field));
      }
      input.disabled=slider.disabled=toneLocked()||!compressor||fixed;
      syncBaseSteps(input,value);
    }
    const tonal=hasTonal(),addFilter=$('add-tonal');
    $('tonal-actions').hidden=!tonal;
    addFilter.hidden=tonal&&a.tonalRanges.length>=maxTonalFilters;
    addFilter.disabled=!tonal||toneLocked();
    const blockedOnLive=Boolean(live&&draft.route===1&&editCircuit==='sdr-hdr10');
    const legacy=!a?.conversionPreset&&(key||!sameDestination(draft.route));
    const selected=legacy?'preview':key;
    const nativeClf=sameDestination(draft.route)&&clf;
    $('base-curve-control').hidden=!hasTonal();
    const selectedLabel=t(base?.[1]??'Saved curve');
    const baseOption=([id,label,target])=>{
      const supported=baseOptions.find(b=>b?.key===id);
      const blocked=toneLocked()||id&&(!supported||supported.enabled===false||blockedOnLive||nativeClf||isDynamicBase(id)&&clf||
        clf&&target!==undefined&&target!==draft.targetNits);
      const heading=id===libplaceboCompression?'<div class="dynamic-base-group" role="presentation">'+esc(t('Dynamic'))+'</div>':'';
      const dynamicClass=isDynamicBase(id)?' class="dynamic-base-option"':'';
      return heading+'<button type="button" role="option" tabindex="-1"'+dynamicClass+' data-base="'+esc(id)+'" aria-selected="'+
        (selected===id)+'"'+(blocked?' disabled title="'+esc(supported?.reason||t('Unavailable'))+'"':'')+'>'+
        filterIcon(baseGlyph(id))+'<span>'+esc(t(label))+'</span>'+
        (id===libplaceboCompression&&draft.route!==3?'<small>'+esc(t('Default'))+'</small>':'')+'</button>';
    };
    const savedOption=!legacy&&base?'':'<button type="button" role="option" tabindex="-1"'+
      (isDynamicBase(key)?' class="dynamic-base-option"':'')+' aria-selected="true" disabled>'+
      filterIcon(baseGlyph(key))+'<span>'+esc(selectedLabel)+'</span></button>';
    const staticOptions=choices.slice(0,-1).filter(([id])=>!isDynamicBase(id)).map(baseOption).join('');
    const dynamicOptions=choices.filter(([id])=>isDynamicBase(id)).map(baseOption).join('');
    const options='<div class="base-group"><div class="dynamic-base-group" role="presentation">'+esc(t('Fixed'))+'</div>'+
      staticOptions+savedOption+baseOption(choices.at(-1))+'</div>'+
      (dynamicOptions?'<div class="base-group">'+dynamicOptions+'</div>':'');
    if(baseOptionsMenu.dataset.options!==options){
      baseOptionsMenu.innerHTML=sheetHeading('base-curve-options','Base mapping')+options;baseOptionsMenu.dataset.options=options;
    }
    const label=basePicker.querySelector('span');
    if(label.textContent!==selectedLabel)label.textContent=selectedLabel;
    basePicker.dataset.value=selected;
    basePicker.title=legacy?selectedLabel+' · '+t('Preview only'):selectedLabel;
    basePicker.setAttribute('aria-label',t('Base mapping')+' · '+selectedLabel);
    basePicker.disabled=toneLocked()||!hasTonal();
    status('base-curve-status',hasTonal()?(nativeClf?t('Base locked by CLF.'):
      baseOptions.find(b=>b?.key===key&&b.reason)?.reason||
      (isDynamicBase(key)&&ref.dynamicPeak?.[0]<0?t('Fixed compression active.'):'')):'');
  }
  async function changeTone(edit){
    if(toneLocked()||!draft?.advanced)return;
    const origin=draft,version=draftVersion,candidate=copy(draft);
    edit(candidate);
    if(JSON.stringify(candidate)===JSON.stringify(draft)){renderOutput();return;}
    toneFeedback='';toneBusy=true;
    $('editor').classList.add('editing-picture');
    const controls=$('tonal-filters');
    if(controls)controls.inert=true;
    renderOutput();renderLive();
    try{
      const levels=currentRef(candidate,true);
      const result=await sampleProfile(candidate,levels);
      if(page!=='editor'||draft!==origin)return;
      if(version!==draftVersion){toneFeedback='The draft changed before this edit was confirmed.';return;}
      const previousPeak=draft.targetNits,baseChanged=draft.advanced.baseCurve!==candidate.advanced.baseCurve||
          draft.advanced.conversionPreset!==candidate.advanced.conversionPreset||
          draft.advanced.autoPeak!==candidate.advanced.autoPeak;
      draft=candidate;
      if(baseChanged||previousPeak!==draft.targetNits)renderComparisonOptions();
      markDirty({result,levels});
    }catch(e){if(draft===origin&&version===draftVersion)toneFeedback='Change refused · '+e.message;}
    finally{
      toneBusy=false;
      if(controls)controls.inert=false;
      if(draft){renderOutput();renderQuick();renderLive();}
    }
  }
  function paintRange(slider){
    const span=Number(slider.max)-Number(slider.min);
    const position=span>0?(slider.valueAsNumber-Number(slider.min))/span*100:0;
    slider.style.setProperty('--progress',position+'%');
  }
  $('editor').addEventListener('input',e=>{if(e.target.type==='range')paintRange(e.target);});
  function syncBaseSteps(input,value=input.valueAsNumber){
    const slider=input.closest('.compressor-field')?.querySelector('input[type=range]');
    if(slider)paintRange(slider);
    const list=input instanceof HTMLSelectElement;
    if(list)value=input.selectedIndex;
    const min=list?0:Number(input.min),max=list?input.options.length-1:Number(input.max);
    for(const button of input.closest('.recipe-adjust').querySelectorAll('[data-base-step]'))
      button.disabled=input.disabled||!Number.isFinite(value)||
        (button.dataset.baseStep==='1'?value>=max:value<=min);
  }
  function bindBaseSteps(id,key,label,readValue,step){
    const input=$(id),value=input.closest('.recipe-value');
    for(const [direction,text,action] of [[-1,'−','Decrease'],[1,'+','Increase']]){
      const button=document.createElement('button');
      button.type='button';button.className='tonal-step';
      button.dataset.baseStep=direction;button.dataset.baseControl=id;
      button.setAttribute('aria-label',action+' '+label);button.textContent=text;
      if(direction<0)value.before(button);else value.after(button);
      button.addEventListener('click',()=>{
        if(input.disabled||button.disabled)return;
        if(input instanceof HTMLSelectElement){
          input.selectedIndex+=direction;
        }else{
          const current=readValue?readValue():input.valueAsNumber;
          if(!Number.isFinite(current))return;
          const stepped=step===undefined?stepFilterValue(key,current,direction):current+step*direction;
          input.value=Math.max(Number(input.min),Math.min(Number(input.max),stepped));
        }
        input.dispatchEvent(new Event('change',{bubbles:true}));
      });
    }
  }
  bindBaseSteps('output-peak-nits','anchorNits','output peak');
  bindBaseSteps('sdr-output-gamma',null,t('SDR Output Gamma'));
  bindBaseSteps('expansion-start-nits','anchorNits','expansion start');
  const speedInput=$('adaptation-speed'),speedInfo=$('adaptation-speed-info'),
    speedHelp=$('adaptation-speed-help'),speedRange=$('adaptation-speed-help-range'),
    lookAhead=$('dtm-look-ahead');
  const formatSpeed=value=>value.toFixed(1)+'×';

  function speedPath(speed){
    const points=Array.from({length:65},(_,i)=>{
      const frame=i/8;
      // The detector smooths log luminance. This example doubles the peak within a shot.
      const peak=400*2**(1-.5**(frame*speed));
      return [67+frame*237/8,98-(peak-400)*84/400].map(v=>v.toFixed(2)).join(' ');
    });
    return 'M37 98 L'+points.join(' L');
  }
  function renderSpeedExample(value){
    const active=$('adaptation-speed-active');
    $('adaptation-speed-readout').value=formatSpeed(value);
    $('adaptation-speed-legend').textContent=t('Response at {speed}').replace('{speed}',formatSpeed(value));
    active.setAttribute('d',speedPath(value));
  }

  function renderSpeed(value,disabled){
    speedInput.disabled=disabled;
    speedInfo.disabled=$('adaptation-speed-control').hidden;
    speedRange.disabled=disabled;
    lookAhead.disabled=disabled;
    lookAhead.checked=draft?.lookAhead!==false;
    speedRange.setAttribute('aria-label',t('Adaptation speed'));
    const label=speedInput.labels[0];
    const long=t('Adaptation speed');
    label.title=long;
    speedInput.setAttribute('aria-label',long);
    speedInfo.setAttribute('aria-label',t('How adaptation speed works'));
    $('adaptation-speed-title').textContent=t('DTM response');
    for(const entry of speedHelp.querySelectorAll('[data-i18n]'))
      entry.textContent=t(entry.dataset.i18n);
    lookAhead.title=t('Available on eligible AMD HDR10 Native playback.');
    $('adaptation-speed-smoother').textContent=t('Smoother');
    $('adaptation-speed-faster').textContent=t('Faster');
    $('adaptation-speed-example').textContent=t('Example · Highlights rise within a shot');
    $('adaptation-speed-frames').textContent=t('Successive measurements');
    $('adaptation-speed-measured').textContent=t('Measured highlight peak');
    $('adaptation-speed-plot').setAttribute('aria-label',
      t('Response to a brighter peak over successive measurements.'));
    if($('adaptation-speed-control').hidden&&speedHelp.matches(':popover-open'))
      speedHelp.hidePopover();
    if(document.activeElement===speedRange&&!disabled)return;
    if(document.activeElement!==speedInput)speedInput.value=value.toFixed(1);
    speedRange.value=value;
    syncBaseSteps(speedInput,value);
    renderSpeedExample(value);
  }

  bindBaseSteps('adaptation-speed','strength','adaptation speed',
    ()=>draft?.advanced?.adaptationSpeed??1,.1);
  function setAdaptationSpeed(value){
    if(speedInput.disabled||!isDynamicBase(draft?.advanced?.baseCurve))return;
    if(!Number.isFinite(value))value=draft.advanced.adaptationSpeed??1;
    value=Math.round(Math.max(.5,Math.min(2,value))*10)/10;
    speedInput.value=value.toFixed(1);
    speedRange.value=value;
    syncBaseSteps(speedInput,value);
    renderSpeedExample(value);
    if(value===(draft.advanced.adaptationSpeed??1))return;
    // The bounded speed changes temporal adaptation, so it needs no curve
    // validation before becoming the current draft value.
    draft.advanced.adaptationSpeed=value;
    markDirty();
  }
  bind('adaptation-speed',e=>setAdaptationSpeed(e.target.valueAsNumber),'change');
  speedRange.addEventListener('input',()=>{
    const value=speedRange.valueAsNumber;
    speedInput.value=value.toFixed(1);
    syncBaseSteps(speedInput,value);
    renderSpeedExample(value);
  });
  speedRange.addEventListener('change',()=>setAdaptationSpeed(speedRange.valueAsNumber));
  bind('adaptation-speed-info',()=>{
    if(speedHelp.matches(':popover-open'))speedHelp.hidePopover();
    else openCurvePopover(speedInfo,speedHelp);
  });
  bind('dtm-look-ahead',e=>{
    if(lookAhead.disabled||!isDynamicBase(draft?.advanced?.baseCurve))return;
    const enabled=e.target.checked;
    return changeTone(candidate=>{
      if(enabled)delete candidate.lookAhead;
      else candidate.lookAhead=false;
    });
  },'change');
  speedHelp.addEventListener('toggle',()=>
    speedInfo.setAttribute('aria-expanded',String(speedHelp.matches(':popover-open'))));

  bind('output-peak-nits',async e=>{
    const t=e.target,restore=()=>{
      const ref=currentRef();
      t.value=ref.displayTarget??(draft.advanced?.autoPeak?resolvedTonePeak(ref):draft.targetNits);
      syncBaseSteps(t);
    };
    if(t.disabled||!t.validity.valid||!Number.isFinite(t.valueAsNumber)){restore();return;}
    if(draft.advanced.referenceWhiteNits>t.valueAsNumber){
      status('output-peak-status','Set reference white below the requested output peak.');
      restore();return;
    }
    if(hasHighlightExpansion(draft)&&t.valueAsNumber<=(draft.advanced.expansionStartNits??expansionStartDefault)){
      status('output-peak-status','Set the target peak above the expansion start.');
      restore();return;
    }
    if(usesNativeBase(draft)&&draft.advanced.baseCurve===hdrCompressor&&
        Math.fround(t.valueAsNumber)<=draft.advanced.compressor.thresholdNits){
      status('output-peak-status','Set the target peak above the compressor threshold.');
      restore();return;
    }
    const value=t.valueAsNumber;
    expansionFeedback='';
    await changeTone(candidate=>{
      candidate.targetNits=value;
      candidate.advanced.autoPeak=false;
      const dynamic=candidate.advanced.dynamicCompression;
      if(dynamic)dynamic.thresholdNits=Math.min(dynamic.thresholdNits,
        compressionThresholdLimit(value));
    });
    if(page==='editor')restore();
  },'change');
  bind('sdr-output-gamma',async e=>{
    if(e.target.disabled)return;
    const value=Number(e.target.value);
    await changeTone(candidate=>{
      if(value)candidate.gamma=value;
      else delete candidate.gamma;
    });
  },'change');
  bind('expansion-start-nits',async e=>{
    if(e.target.disabled||!hasHighlightExpansion(draft)||toneLocked())return;
    const input=e.target,peak=resolvedTonePeak(currentRef()),value=input.valueAsNumber;
    const restore=()=>{input.value=decimalValue(draft.advanced?.expansionStartNits??expansionStartDefault);syncBaseSteps(input);};
    if(!Number.isFinite(value)||Math.fround(value)<0||Math.fround(value)>=Math.fround(peak)){
      expansionFeedback='Enter a start of 0 nits or higher, below the target peak.';
      restore();renderOutput();return;
    }
    expansionFeedback='';
    await changeTone(candidate=>{candidate.advanced.expansionStartNits=value;});
    if(page==='editor')restore();
  },'change');
  $('compressor-controls').innerHTML=compressorFields.map(([key,label,unit,min,max])=>
    '<div class="compressor-field"><label for="compressor-'+key+'">'+label+'</label>'+
    '<input type="range" id="compressor-range-'+key+'" min="0" max="1000" aria-label="'+label+' slider">'+
    '<div class="recipe-adjust"><span class="recipe-value"><input type="number" id="compressor-'+key+'" min="'+min+
    '" max="'+max+'" step="any"><span>'+unit+'</span></span></div></div>').join('');
  for(const [key,label,,min,,step] of compressorFields){
    const number=$('compressor-'+key),slider=$('compressor-range-'+key);
    const scale=key==='thresholdNits'?'anchorNits':key;
    bindBaseSteps('compressor-'+key,key==='kneeStops'?'widthStops':scale,label.toLowerCase(),
      ()=>draft?.advanced?.compressor?.[key]);
    const update=(input,slide)=>{
      if(input.disabled||draft?.advanced?.baseCurve!==hdrCompressor||toneLocked())return;
      const compressor=draft.advanced.compressor,max=Number(number.max);
      const raw=slide?tonalSliderPosition(scale,min,max,input.valueAsNumber,true):input.valueAsNumber;
      const entered=slide?Math.round(raw/step)*step:raw;
      const value=Number.isFinite(entered)?Math.max(min,Math.min(max,Number(entered.toFixed(2)))):compressor[key];
      number.value=sliderReadout(value,key);
      slider.setAttribute('aria-valuetext',number.value);
      syncBaseSteps(number,value);
      if(!slide)slider.value=tonalSliderPosition(scale,min,max,value);
      if(value===compressor[key])return;
      compressor[key]=value;
      markDirty();
    };
    number.addEventListener('change',()=>update(number,false));
    slider.addEventListener('input',()=>update(slider,true));
  }
  $('dynamic-compression-controls').innerHTML=dynamicFields.map(([key,label,unit,min,max,step])=>
    '<div class="compressor-field"><label for="dynamic-compression-'+key+'">'+label+'</label>'+
    '<input type="range" id="dynamic-compression-range-'+key+'" min="'+min+'" max="'+max+'" step="'+step+'" aria-label="'+label+'">'+
    '<div class="recipe-adjust"><span class="recipe-value"><input type="number" id="dynamic-compression-'+key+
    '" min="'+min+'" max="'+max+'" step="any"><span>'+unit+'</span></span></div></div>').join('');
  function renderDynamicField(input,value,percent,disabled){
    const slider=input.closest('.compressor-field').querySelector('input[type=range]');
    slider.max=input.max;
    if(input!==document.activeElement&&slider!==document.activeElement){
      input.value=Number.isFinite(value)?decimalValue(percent?value*100:value):'';
      slider.value=input.value||0;
    }
    input.disabled=slider.disabled=toneLocked()||disabled;
    slider.setAttribute('aria-label',input.getAttribute('aria-label')||input.labels[0].textContent);
    slider.setAttribute('aria-valuetext',input.value);
    syncBaseSteps(input);
  }
  function bindDynamicField(id,curve,group,property,label,step){
    const input=$(id),slider=input.closest('.compressor-field').querySelector('input[type=range]');
    const scale=property==='thresholdNits'?1:100;
    bindBaseSteps(id,scale===1?'anchorNits':'strength',label,undefined,step);
    slider.addEventListener('input',()=>{
      if(slider.disabled)return;
      input.value=decimalValue(slider.valueAsNumber);
      slider.setAttribute('aria-valuetext',input.value);
      syncBaseSteps(input);
    });
    slider.addEventListener('change',()=>{
      if(!slider.disabled)input.dispatchEvent(new Event('change'));
    });
    bind(id,e=>{
      if(input.disabled||toneLocked()||draft?.advanced?.baseCurve!==curve)return;
      const raw=e.target.valueAsNumber,current=draft.advanced[group][property];
      const value=Number.isFinite(raw)?Math.max(Number(input.min),Math.min(Number(input.max),raw))/scale:current;
      input.value=decimalValue(value*scale);
      slider.value=input.value;
      slider.setAttribute('aria-valuetext',input.value);
      return changeTone(candidate=>{candidate.advanced[group][property]=value;});
    },'change');
  }
  for(const [key,label,,,,step] of dynamicFields)
    bindDynamicField('dynamic-compression-'+key,dynamicCompression,'dynamicCompression',key,label.toLowerCase(),step);
  const expansionFields=[['start','startRatio','Start (% of mastering peak)',1],
    ['strength','strength','Strength',5]];
  for(const [suffix,property,label,step] of expansionFields)
    bindDynamicField('dynamic-expansion-'+suffix,dynamicExpansion,'dynamicExpansion',property,label,step);
  bind('dynamic-expansion-limiter',e=>{
    if(e.target.disabled||toneLocked()||draft?.advanced?.baseCurve!==dynamicExpansion)return;
    const enabled=e.target.checked;
    return changeTone(candidate=>{candidate.advanced.dynamicExpansion.limitHighlights=enabled;});
  },'change');
  function changeBaseCurve(value){
    const choice=profileBases[draft.route]?.find(([id])=>id===value);
    if(!choice)return;
    const peak=resolvedTonePeak(currentRef());
    expansionFeedback='';
    return changeTone(candidate=>{
      const a=candidate.advanced;
      if(value!==hdrCompressor)delete a.compressor;
      if(value!==dynamicCompression)delete a.dynamicCompression;
      if(value!==dynamicExpansion)delete a.dynamicExpansion;
      if(!isDynamicBase(value)||value===adaptativeHdr)delete a.adaptationSpeed;
      if(value!==hdrExpansion)delete a.expansionStartNits;
      if(value){
        a.baseCurve=value;
        a.conversionPreset=true;
        if(isDynamicBase(value)){
          if(a.autoPeak)candidate.targetNits=peak<10000?peak:candidate.targetNits<10000?candidate.targetNits:1000;
          a.autoPeak=false;
          delete a.peakRollOffNits;
          if(value===dynamicCompression)
            a.dynamicCompression={thresholdNits:Math.min(25,compressionThresholdLimit(candidate.targetNits)),strength:.8};
          if(value===dynamicExpansion)
            a.dynamicExpansion={startRatio:.05,strength:.5,limitHighlights:true};
        }else if(value===st2094){
          if(a.autoPeak)candidate.targetNits=peak;
          a.autoPeak=false;
          delete a.peakRollOffNits;
        }else if(sameDestination(candidate.route)){
          if(a.autoPeak)candidate.targetNits=peak<10000?peak:candidate.targetNits<10000?candidate.targetNits:1000;
          a.autoPeak=false;
          delete a.peakRollOffNits;
          if(value===hdrExpansion)
            a.expansionStartNits=Math.min(candidate.route===0?candidate.targetNits*.55:expansionStartDefault,candidate.targetNits-1);
          else if(value===hdrCompressor)
            a.compressor={thresholdNits:Math.round(candidate.targetNits*.55),ratio:4,kneeStops:.5};
        }else if(choice[2]!==undefined){
          candidate.targetNits=choice[2];
          a.autoPeak=false;
        }else if(value===conversionIdentity){
          if(a.autoPeak)candidate.targetNits=peak;
          a.autoPeak=false;
        }else{
          a.autoPeak=true;
        }
      }else{
        delete a.baseCurve;
        delete a.conversionPreset;
      }
    });
  }
  function tonalSliderPosition(key,min,max,value,reverse=false){
    const scale=key==='anchorNits'?Math.log1p:n=>n;
    const unscale=key==='anchorNits'?Math.expm1:n=>n;
    const low=scale(min),span=scale(max)-low;
    if(!reverse)return span>0?Math.round(Math.max(0,Math.min(1,(scale(value)-low)/span))*1000):0;
    return Number(unscale(low+span*value/1000).toFixed(key==='blackLiftNits'?4:2));
  }
  const shadowLiftMin=black=>Math.max(.01,nextNits(black,1));
  const blackLiftMax=(anchor,black)=>Math.min(.5,.08*Math.max(0,anchor-black));
  function tonalRows(disabled){
    const ranges=draft.advanced.tonalRanges,attrs=disabled?' disabled':'';
    const ref=currentRef(),resolvedPeak=resolvedFilterPeak(ref),black=filterBlack(ref);
    const liftExists=ranges.some(range=>range.type==='shadowLift');
    const rows=ranges.map((range,index)=>{
      const prefix='Filter '+(index+1),legacy=legacyFilters[range.type];
      const savedCompressor=range.type==='shadowCompressor';
      const [name,icon]=filters[range.type]||legacy||shadowCompressor;
      const label=esc(t(name));
      const compressor=range.type==='compressor'||savedCompressor,
        expansion=range.type==='expansion',offset=range.type==='offset',lift=range.type==='shadowLift';
      const opts=(entries,value)=>entries.map(([key,label])=>option(key,label,key===value)).join('');
      const control=(key,label,html)=>'<label class="tonal-cell"><span class="tonal-mobile-label">'+label+'</span>'+
        html+' aria-label="'+prefix+' '+label+'" data-tonal="'+key+'"'+attrs+'></label>';
      const number=(key,label,min,max,unit)=>{
        label=esc(t(label));
        if(unit==='stops')unit=esc(t(unit));
        const step=(direction,symbol,verb)=>'<button type="button" class="tonal-step" data-step="'+direction+
          '" aria-label="'+verb+' '+prefix.toLowerCase()+' '+label+'"'+attrs+'>'+symbol+'</button>';
        const value=range[key]??0,display=sliderReadout(value,key,range.type);
        const ariaLabel=label+(unit&&unit!==':1'?' ('+unit+')':'');
        const sliderMax=key==='anchorNits'?Math.min(max,Math.max(min,resolvedPeak,value)):max;
        const position=tonalSliderPosition(key,min,sliderMax,value);
        const sliderDisabled=sliderMax<=min?' disabled':attrs;
        return '<div class="tonal-cell"><span class="tonal-field-label">'+label+'</span>'+
          '<div class="tonal-slider">'+
            '<input type="range" min="0" max="1000" value="'+position+'" data-tonal="'+key+'" data-max="'+sliderMax+
            '" aria-label="'+prefix+' '+ariaLabel+' slider" aria-valuetext="'+esc(display+' '+unit)+'"'+sliderDisabled+'>'+
            '<div class="tonal-number" title="'+label+'">'+step(-1,'−','Decrease')+
              '<span class="tonal-value"><input type="number" step="any" required min="'+min+'" max="'+max+
              '" value="'+esc(display)+'" aria-label="'+prefix+' '+ariaLabel+'" data-tonal="'+key+'"'+attrs+
              '><span aria-hidden="true">'+unit+'</span></span>'+step(1,'+','Increase')+
            '</div>'+
          '</div></div>';
      };
      const select=(key,label,values)=>'<label class="tonal-cell"><span class="tonal-field-label">'+label+'</span><select data-tonal="'+key+
        '" aria-label="'+prefix+' '+label+'"'+attrs+'>'+opts(values,range[key])+'</select></label>';
      const choices=Object.entries(filters).filter(([key])=>key!=='shadowLift'||!liftExists||lift);
      if(legacy||savedCompressor)choices.unshift([range.type,legacy||shadowCompressor]);
      const picker='<button type="button" class="filter-toggle" data-filter-toggle aria-haspopup="listbox" aria-expanded="false" aria-controls="filter-options-'+index+
        '" aria-label="'+prefix+' type: '+label+'"'+attrs+'><span>'+label+'</span>'+
        filterChevron+'</button>'+
        '<div popover="auto" class="filter-options" role="listbox" id="filter-options-'+index+'" aria-label="'+prefix+' type">'+
        choices.map(([key,[name,path,help]])=>'<button type="button" role="option" tabindex="-1" data-filter="'+key+
          '" aria-selected="'+(range.type===key)+'" title="'+esc(help||name)+'">'+filterIcon(path)+'<span>'+esc(t(name))+'</span></button>').join('')+
        '</div>';
      const zeroStart=range.type==='expansion'||range.type==='compressor';
      const dormant=!legacy&&!offset&&range.enabled&&(range.anchorNits>=resolvedPeak||
        (range.anchorNits<=black&&!(zeroStart&&range.anchorNits===0)));
      return '<div class="tonal-row" data-range="'+index+'">'+
        '<div class="tonal-identity">'+filterIcon(icon)+'<button type="button" class="fold-band" aria-expanded="true" aria-label="'+label+'"></button><div>'+control('name','Name','<input type="text" placeholder="'+label+'" value="'+esc(range.name??'')+'"')+picker+'</div></div>'+
        (offset?number('offsetNits','Offset',-10,10,'nits')+'<span class="tonal-empty"></span>':
          lift?number('anchorNits','Shadows up to',shadowLiftMin(black),nextNits(resolvedPeak,-1),'nits'):
          number('anchorNits',range.type==='around'?'Center':expansion?'Start at':'Threshold',zeroStart?0:.01,legacy?nextNits(draft.targetNits,-1):10000,'nits'))+
        (offset?'':lift?number('strength','Strength',0,2,''):
          compressor?number('ratio','Ratio',1,16,':1'):number('gainStops',expansion?'Amount':'Gain',expansion?0:-4,4,'stops'))+
        (offset?'<span class="tonal-empty"></span>':legacy?select('shape','Roll-off',rangeShapes):
          lift?number('blackLiftNits','Black Lift',0,blackLiftMax(range.anchorNits,black),'nits'):
          expansion?number('curvature','Curvature',.25,4,''):
          number('widthStops',compressor?'Knee':range.type==='around'?'Width':'Softness',
            range.type==='around'?.25:.1,8,'stops'))+
        control('enabled','On','<input type="checkbox" class="switch"'+(range.enabled?' checked':''))+
        '<button type="button" class="tonal-remove" data-remove-range="'+index+'" aria-label="Remove '+prefix.toLowerCase()+'"'+attrs+'>×</button>'+
        (dormant?'<small class="filter-dormant">'+(filtersUseSource(draft)?'Inactive at this threshold. Set it within the source luminance range.':
          'Inactive at this target. Threshold must be between display black and output peak.')+'</small>':'')+'</div>';
    }).join('');
    return rows+(toneFeedback?'<p class="muted" role="status">'+esc(toneFeedback)+'</p>':'');
  }
  function makeFilter(type,name,enabled,peak,black){
    if(type==='offset')return {name,type,enabled,anchorNits:0,gainStops:0,widthStops:0,shape:'standard',offsetNits:0};
    const preferred={around:18,lowShelf:5,highShelf:peak*.4,expansion:peak*.3,compressor:peak*.5,shadowLift:5}[type];
    const filter={name,type,enabled,anchorNits:Number(Math.max(.01,Math.min((black+peak)/2,
      Math.max(black+.02,preferred))).toFixed(2)),
      gainStops:type==='expansion'?1:0,widthStops:type==='expansion'?0:2,shape:'standard'};
    if(type==='expansion')filter.curvature=2;
    if(type==='compressor'){filter.ratio=2;filter.widthStops=1;}
    if(type==='shadowLift'){filter.widthStops=0;filter.strength=1;filter.blackLiftNits=0;}
    return filter;
  }
  const studioZoom=()=>Number(getComputedStyle(document.documentElement).zoom)||1;
  function openCurvePopover(toggle,menu){
    const rect=toggle.getBoundingClientRect(),zoom=studioZoom();
    menu.style.maxHeight='';
    menu.showPopover({source:toggle});
    if(menu===baseOptionsMenu&&matchMedia('(max-width:900px)').matches){
      menu.style.left=menu.style.top='';
      return;
    }
    const left=rect.left/zoom;
    menu.style.left=Math.max(8,Math.min(left,document.documentElement.clientWidth/zoom-menu.offsetWidth-8))+'px';
    const above=rect.top/zoom-8,below=(window.innerHeight-rect.bottom)/zoom-8;
    const up=below<menu.offsetHeight&&above>below;
    menu.style.maxHeight=Math.max(up?above:below,32)+'px';
    menu.style.top=(up?rect.top/zoom-menu.offsetHeight-4:rect.bottom/zoom+4)+'px';
  }
  function openFilter(toggle,edge){
    const menu=$(toggle.getAttribute('aria-controls'));
    if(menu.matches(':popover-open')){menu.hidePopover();return;}
    openCurvePopover(toggle,menu);
    const options=menu.querySelectorAll('[role=option]:not(:disabled)');
    (edge==='first'?options[0]:edge==='last'?options[options.length-1]:
      menu.querySelector('[aria-selected=true]:not(:disabled)')||options[0])?.focus({preventScroll:true});
  }
  function quickField(label,key,value,min,max,step,disabled=false){
    const display=sliderReadout(value,key);
    const attrs=' min="'+min+'" max="'+max+'" step="'+step+'" data-quick="'+key+'"'+(disabled?' disabled':'');
    return '<div class="quick-field"><label for="quick-'+key+'">'+label+'</label><input type="range" id="quick-'+key+'" aria-label="'+label+'"'+attrs+
      ' value="'+value+'" aria-valuetext="'+display+'"><input type="number" id="number-'+key+'" aria-label="'+label+'"'+attrs+' value="'+display+'"></div>';
  }
  function renderQuick(){
    const el=$('quick-controls'),a=draft.advanced,output=$('output-controls');
    const tonal=hasTonal();
    el.classList.toggle('has-tonal',tonal);
    if(tonal){
      if(toneBusy)return;
      if(!$('tonal-filters')){
        el.innerHTML='<div class="tonal-panel"><div id="recipe-slot"></div><div id="tonal-filters"></div></div>';
        $('recipe-slot').append(output);
      }
      const locked=toneLocked();
      const fields=$('tonal-filters');
      fields.setAttribute('role','group');
      fields.setAttribute('aria-label',t('Curve adjustments'));
      // A level edit can change the bounds of neighbouring sliders. Synchronise
      // their values without replacing focused controls or resetting folded rows.
      const markup=tonalRows(locked);
      const shape=JSON.stringify([languageTag,locked,toneFeedback,draft.advanced.tonalRanges.map(
        ({type,name,enabled,shape})=>[type,name,enabled,shape])]);
      if(fields.childElementCount&&fields.tonalShape===shape&&!toneFeedback){
        const next=document.createElement('template');
        next.innerHTML=markup;
        const oldRows=fields.querySelectorAll('.tonal-row');
        const newRows=next.content.querySelectorAll('.tonal-row');
        if(oldRows.length===newRows.length&&Array.from(oldRows).every((item,i)=>
          item.querySelector('.filter-dormant')?.textContent===newRows[i].querySelector('.filter-dormant')?.textContent)){
          const updated=next.content.querySelectorAll('.tonal-slider input');
          fields.querySelectorAll('.tonal-slider input').forEach((input,i)=>{
            const fresh=updated[i];
            for(const attr of fresh.attributes)
              if(input.getAttribute(attr.name)!==attr.value)input.setAttribute(attr.name,attr.value);
            input.disabled=fresh.disabled;
            input.value=fresh.value;
            if(input.type==='range')input.style.setProperty('--progress',input.valueAsNumber/10+'%');
          });
          return;
        }
      }
      fields.tonalShape=shape;
      const folded=Array.from(fields.querySelectorAll('.fold-band'),b=>b.getAttribute('aria-expanded')==='false');
      fields.innerHTML=markup;
      fields.querySelectorAll('.fold-band').forEach((b,i)=>{
        if(folded[i]??true)b.setAttribute('aria-expanded','false');
      });
      for(const slider of fields.querySelectorAll('input[type=range]'))
        slider.style.setProperty('--progress',slider.valueAsNumber/10+'%');
      queueSliderLayout();
      return;
    }
    const slot=$('quick-output-slot');
    if(output.parentElement!==slot)slot.append(output);
    if(!a){
      el.innerHTML='<div class="panel"><h2>'+ (isLegacy()?'Free-point curve':'Quick tone mapping')+'</h2><p class="muted">'+(isLegacy()?'Legacy profile is read only in Studio; use the Kodi editor.':'This profile has no Quick settings.')+'</p>'+(isLegacy()?'':'<button id="add-quick"'+(quickPending()?' disabled':'')+'>Add Quick settings</button>')+'</div>';return;
    }
    const ref=currentRef(),disabled=selectedSlot!==0||isLegacy()||circuitSwitching;
    const block=(g,label,presets)=>{
      const p=a[g+'Preset'],strength=a[g+'Strength'],transition=a[g+'Transition'];
      const limits=transitionLimits(g,ref),value=limits?transitionValue(g,limits):null;
      const units=transitionUnits[g],percent=units==='percent';
      const convert=n=>transitionInputValue(n,limits,percent);
      const display=limits?convert(clampTransition(value,limits)):null;
      return '<div class="panel"><h2>'+label+'</h2><select data-preset="'+g+'" aria-label="'+label+' preset"'+(disabled?' disabled':'')+'>'+
        presets.map(([v,l])=>option(v,l,v===(pendingPreset(g)?.value??p))).join('')+'</select>'+
        quickField('Strength (%)',g+'Strength',Math.round(strength*10000)/100,g==='shadow'?-100:0,100,1,disabled||!limits)+
        (limits?'<label class="slider-line">Transition<select data-transition-mode="'+g+'" aria-label="'+label+' transition mode"'+(disabled?' disabled':'')+'>'+
          option('auto','Auto · '+nits(value),!transition)+option('nits','Manual · nits',!!transition&&!percent)+
          option('percent','Manual · %',!!transition&&percent)+'</select></label>'+
          (transition?'<label class="slider-line">'+(g==='shadow'?'Shadows end at':'Highlights start at')+
            '<input type="number" step="any" min="'+convert(limits.min)+'" max="'+convert(limits.max)+'" data-transition-value="'+g+
            '" aria-label="'+label+' transition" value="'+esc(display)+'"'+(disabled?' disabled':'')+
            '></label><small class="muted" data-transition-feedback="'+g+'" role="status"></small>':'') :
          '<p class="muted transition-help">Reference white reaches the profile peak.</p>')+'</div>';
    };
    el.innerHTML=block('shadow','Shadows',[['default','Default'],['open','Open shadows'],['deep','Deep shadows'],['custom','Custom']])+
      block('highlight','Highlights',[['default','Default'],['soft','Soft highlights'],['detail','Highlight detail'],['custom','Custom']])+
      '<div class="legacy-tonal"><button id="use-tonal"'+(toneLocked()?' disabled':'')+'>Use tonal ranges…</button></div>';
  }
  const filterMenu=$('add-filter-menu');
  const availableFilter=type=>hasTonal()&&!toneLocked()&&draft.advanced.tonalRanges.length<maxTonalFilters&&
    Object.hasOwn(filters,type)&&(type!=='shadowLift'||!draft.advanced.tonalRanges.some(r=>r.type===type));
  filterMenu.addEventListener('beforetoggle',e=>{
    if(e.newState!=='open')return;
    filterMenu.innerHTML=sheetHeading(filterMenu.id,'Add adjustment')+Object.entries(filters)
      .filter(([type])=>availableFilter(type)).map(([type,[label,icon]])=>
        '<button type="button" data-add-filter="'+type+'">'+filterIcon(icon)+esc(t(label))+'</button>').join('');
  });
  bind('add-filter-menu',async e=>{
    const type=e.target.closest('[data-add-filter]')?.dataset.addFilter;
    if(!type||!availableFilter(type))return;
    filterMenu.hidePopover();
    const ref=currentRef(),count=draft.advanced.tonalRanges.length;
    await changeTone(candidate=>candidate.advanced.tonalRanges.push(makeFilter(type,'',true,resolvedFilterPeak(ref),filterBlack(ref))));
    if(draft?.advanced?.tonalRanges?.length===count+1)
      $('tonal-filters').querySelector('[data-range="'+count+'"] .fold-band')?.setAttribute('aria-expanded','true');
    queueSliderLayout();
  });
  $('quick-controls').addEventListener('toggle',e=>{
    if(!e.target.matches('.filter-options'))return;
    e.target.previousElementSibling.setAttribute('aria-expanded',String(e.newState==='open'));
  },true);
  $('quick-controls').addEventListener('keydown',e=>{
    const toggle=e.target.closest('[data-filter-toggle]'),menu=e.target.closest('.filter-options');
    if(!toggle&&!menu)return;
    const keys=['ArrowDown','ArrowUp','Home','End'];
    if(!keys.includes(e.key))return;
    e.preventDefault();
    if(toggle){openFilter(toggle,e.key==='Home'?'first':e.key==='End'?'last':undefined);return;}
    const options=Array.from(menu.querySelectorAll('[role=option]:not(:disabled)')),index=options.indexOf(e.target);
    if(!options.length)return;
    const next=e.key==='Home'?0:e.key==='End'?options.length-1:
      (index+(e.key==='ArrowDown'?1:-1)+options.length)%options.length;
    options[next].focus();
  });
  $('quick-controls').addEventListener('click',handle(async e=>{
    const fold=e.target.closest('.fold-band');
    if(fold){
      fold.setAttribute('aria-expanded',String(fold.getAttribute('aria-expanded')!=='true'));
      queueSliderLayout();
      return;
    }
    if(e.target.id==='add-quick'&&!selectedSlot)return addQuick();
    if(toneLocked())return;
    if(e.target.id==='use-tonal'){
      dialog('Use tonal ranges?','<p>Tonal ranges replace the current Shadows and Highlights adjustments in this draft. Restore recovers the saved settings until you save the draft.</p>','Use tonal ranges',
        ()=>changeTone(candidate=>{candidate.advanced.tonalRanges=[];}));
      return;
    }
    const step=e.target.closest('[data-step]');
    if(step){
      const input=step.parentElement.querySelector('input'),key=input.dataset.tonal;
      const index=Number(input.closest('[data-range]').dataset.range);
      const direction=Number(step.dataset.step);
      const value=draft.advanced.tonalRanges[index][key]??0;
      await editTonalNumber(input,stepFilterValue(key,value,direction));
      $('quick-controls').querySelector('[data-range="'+index+'"] input[type=number][data-tonal="'+key+'"]')
        ?.closest('.tonal-number').querySelector('[data-step="'+direction+'"]').focus({preventScroll:true});
      return;
    }
    const toggle=e.target.closest('[data-filter-toggle]');
    if(toggle){openFilter(toggle);return;}
    const baseChoice=e.target.closest('[data-base]');
    if(baseChoice&&!baseChoice.disabled){
      baseOptionsMenu.hidePopover();
      await changeBaseCurve(baseChoice.dataset.base);
      basePicker.focus({preventScroll:true});
      return;
    }
    const choice=e.target.closest('[data-filter]');
    if(choice){
      const index=Number(choice.closest('[data-range]').dataset.range),type=choice.dataset.filter;
      const current=draft.advanced.tonalRanges[index],ref=currentRef();
      choice.closest('.filter-options').hidePopover();
      if(type!==current.type)
        await changeTone(candidate=>{
          const peak=resolvedFilterPeak(ref);
          candidate.advanced.tonalRanges[index]=makeFilter(type,current.name??'',current.enabled,peak,filterBlack(ref));
        });
      $('quick-controls').querySelector('[data-range="'+index+'"] [data-filter-toggle]')?.focus({preventScroll:true});
      return;
    }
    const remove=e.target.dataset.removeRange;
    if(remove!==undefined)return changeTone(candidate=>{candidate.advanced.tonalRanges.splice(Number(remove),1);});
  }));
  function pendingPreset(g){
    const intent=pendingPresets[g];
    return intent?.advanced===draft?.advanced?intent:null;
  }
  function quickPending(){return pendingPresets.quick?.draft===draft;}
  function presetPending(){return Boolean(quickPending()||pendingPreset('shadow')||pendingPreset('highlight'));}
  async function addQuick(){
    if(draft.advanced||quickPending())return;
    if(draft.tweaks.mapping)throw Error('Reset mapping before enabling Quick settings.');
    const origin=draft,intent={draft:origin};
    pendingPresets.quick=intent;renderQuick();renderLive();
    const current=()=>page==='editor'&&draft===origin&&pendingPresets.quick===intent;
    try{
      const r=await api('advancedPreset',{shadowPreset:'default',highlightPreset:'default'});
      if(!current()||draft.advanced)return;
      if(draft.tweaks.mapping)throw Error('Reset mapping before enabling Quick settings.');
      draft.advanced=r.advanced;markDirty();
    }catch(e){if(current())throw e;}
    finally{
      if(pendingPresets.quick===intent){
        const active=current();delete pendingPresets.quick;
        if(active){renderQuick();renderTweaks();renderLive();}
      }
    }
  }
  function cancelPreset(g){
    if(!pendingPreset(g))return;
    delete pendingPresets[g];
    const select=$('quick-controls').querySelector('[data-preset="'+g+'"]');
    if(select)select.value=draft.advanced[g+'Preset'];
  }
  async function preset(g,v){
    const a=draft.advanced,intent={advanced:a,value:v};
    pendingPresets[g]=intent;renderLive();
    const current=()=>page==='editor'&&draft?.advanced===a&&pendingPresets[g]===intent;
    try{
      const r=await api('advancedPreset',{shadowPreset:g==='shadow'?v:a.shadowPreset,highlightPreset:g==='highlight'?v:a.highlightPreset});
      if(!current()||selectedSlot)return;
      for(const k of Object.keys(r.advanced).filter(k=>k.startsWith(g)))a[k]=r.advanced[k];
      markDirty();
    }catch(e){if(current()&&!selectedSlot)throw e;}
    finally{
      if(pendingPresets[g]===intent){
        const active=current();delete pendingPresets[g];
        if(active){renderQuick();renderLive();}
      }
    }
  }
  function editTonalNumber(input,value){
    if(!Number.isFinite(value)){renderQuick();return;}
    const key=input.dataset.tonal,index=Number(input.closest('[data-range]').dataset.range);
    const range=draft.advanced.tonalRanges[index],ref=currentRef();
    let min=Number(input.min),max=Number(input.max);
    const black=filterBlack(ref);
    if(range.type==='shadowLift'){
      if(key==='anchorNits'){min=shadowLiftMin(black);max=nextNits(resolvedFilterPeak(ref),-1);}
      if(key==='blackLiftNits')max=blackLiftMax(range.anchorNits,black);
    }
    if(max<min){renderQuick();return;}
    const bounded=Math.min(max,Math.max(min,value));
    input.value=sliderReadout(bounded,key,range.type);
    return changeTone(candidate=>{
      const edited=candidate.advanced.tonalRanges[index];
      edited[key]=bounded;
      if(edited.type==='shadowLift'&&key==='anchorNits')
        edited.blackLiftNits=Math.min(edited.blackLiftNits,blackLiftMax(bounded,black));
    });
  }
  $('quick-controls').addEventListener('change',handle(async e=>{
    if(selectedSlot||circuitSwitching)return;
    const t=e.target,a=draft.advanced,keyTonal=t.dataset.tonal;
    if(keyTonal){
      if(toneLocked())return;
      if(t.type==='number')return editTonalNumber(t,t.valueAsNumber);
      const index=Number(t.closest('[data-range]').dataset.range);
      if(t.type==='range'){
        const input=t.parentElement.querySelector('input[type=number]');
        const value=tonalSliderPosition(keyTonal,Number(input.min),Number(t.dataset.max),t.valueAsNumber,true);
        const refocus=document.activeElement===t;
        await editTonalNumber(input,value);
        if(refocus&&document.activeElement===document.body)
          $('tonal-filters')?.querySelector('[data-range="'+index+'"] input[type=range][data-tonal="'+keyTonal+'"]')?.focus({preventScroll:true});
        return;
      }
      const value=t.type==='checkbox'?t.checked:t.value.trim();
      if(keyTonal==='name'&&Array.from(value).length>25){
        toneFeedback='Filter names can use up to 25 characters.';renderQuick();return;
      }
      return changeTone(candidate=>{
        const range=candidate.advanced.tonalRanges[index];
        if(keyTonal==='name'&&!value)delete range.name;
        else range[keyTonal]=value;
      });
    }
    if(t.dataset.preset)return preset(t.dataset.preset,t.value);
    if(t.dataset.transitionMode||t.dataset.transitionValue){
      const g=t.dataset.transitionMode||t.dataset.transitionValue,levels=transitionLimits(g,currentRef());
      if(!levels)return;
      cancelPreset(g);
      const value=clampTransition(transitionValue(g,levels),levels);
      const name=g+'Transition',relative=g+'Relative';
      if(t.dataset.transitionMode){
        if(t.value==='auto'){
          a[name]=0;a[relative]=true;
        }else{
          transitionUnits[g]=t.value;
          if(a[name]){
            // Changing display units preserves both the position and the stored mode.
            renderQuick();return;
          }
          a[name]=value;a[relative]=false;
        }
        renderQuick();markDirty();return;
      }
      if(!Number.isFinite(t.valueAsNumber)){renderQuick();return;}
      const requested=t.valueAsNumber,percent=transitionUnits[g]==='percent';
      const span=Math.fround(levels.hi-levels.lo);
      const fraction=Math.fround(requested/100);
      const raw=percent?Math.fround(levels.lo+Math.fround(fraction*span)):Math.fround(requested);
      const bounded=clampTransition(raw,levels);
      // Zero is the persisted Auto sentinel. An explicit highlight threshold
      // at reference white is represented as an absolute value.
      a[relative]=percent&&fraction>0&&fraction<=1&&raw===bounded;
      a[name]=a[relative]?fraction:bounded;
      t.value=String(transitionInputValue(bounded,levels,percent));
      const feedback=$('quick-controls').querySelector('[data-transition-feedback="'+g+'"]');
      if(feedback)feedback.textContent=raw===bounded?'':'Limited to '+nits(bounded)+'.';
      markDirty();return;
    }
    if(t.type==='number')quickChange(t);
  }));
  $('quick-controls').addEventListener('input',handle(e=>{
    const t=e.target;
    if(t.type!=='range')return;
    if(!t.dataset.tonal){quickChange(t);return;}
    const input=t.parentElement.querySelector('input[type=number]');
    const key=t.dataset.tonal;
    const range=draft.advanced.tonalRanges[Number(t.closest('[data-range]').dataset.range)];
    const value=tonalSliderPosition(key,Number(input.min),Number(t.dataset.max),t.valueAsNumber,true);
    input.value=sliderReadout(value,key,range.type);
    t.style.setProperty('--progress',t.valueAsNumber/10+'%');
    t.setAttribute('aria-valuetext',input.value+' '+input.nextElementSibling.textContent);
  }));
  function quickChange(t){
    if(selectedSlot||circuitSwitching||!t.validity.valid||!Number.isFinite(t.valueAsNumber))return;
    const a=draft.advanced,k=t.dataset.quick;
    if(t.hasAttribute('data-black'))draft.blackNits=t.valueAsNumber;
    else if(k){
      let v=t.valueAsNumber;if(k.endsWith('Strength')||(k.endsWith('Transition')&&a[k.replace('Transition','Relative')]))v/=100;
      a[k]=v;
      if(k==='shadowStrength'&&(a.shadowPreset==='default'&&v!==0||a.shadowPreset==='open'&&v<0||a.shadowPreset==='deep'&&v>0)){
        a.shadowPreset='custom';$('quick-controls').querySelector('[data-preset="shadow"]').value='custom';
      }
      if(k==='highlightStrength'&&a.highlightPreset==='default'&&v>0){
        a.highlightPreset='custom';$('quick-controls').querySelector('[data-preset="highlight"]').value='custom';
      }
      if(k.startsWith('shadow'))cancelPreset('shadow');
      else if(k.startsWith('highlight'))cancelPreset('highlight');
      const slider=$('quick-'+k),number=$('number-'+k),display=sliderReadout(t.valueAsNumber,k);
      if(t===number)slider.value=t.value;
      number.value=display;
      slider.setAttribute('aria-valuetext',display);
    }else return;markDirty();
  }
  function acceptEditablePreview(r,ref,version){
    baseOptions=Array.isArray(r.bases)?r.bases:[];
    previewPoints=r.points;
    previewContext={version,inputStage:r.scope==='source-to-output-luminance'?'source':'post',basePoints:r.basePoints,resolvedPeak:r.resolvedPeakNits,
      sourcePeak:r.sourcePeakNits,baseKey:draft.advanced?.baseCurve,scene:ref.dynamicPeak,sceneSource:ref.sceneSource,
      sourcePoints:r.sourcePoints,outputPoints:r.outputPoints,points:r.points};
    previewMarkers=hasTonal()?{}:{shadow:r.shadowEndNits,highlight:r.highlightStartNits};
  }
  function queuePreview(retry=false,sample){
    previewVersion++;previewRetryAt=0;previewRetried=retry;
    const editableLevels=currentRef();
    if(sample&&referenceSampleKey(draft,sample.levels)===referenceSampleKey(draft,editableLevels))
      acceptEditablePreview(sample.result,editableLevels,previewVersion);
    for(let i=0;i<2;i++){
      const r=references[i];if(!r?.profile)continue;
      const levels=currentRef(r.profile);
      if(live&&(!editableLevels.native||!levels.native))invalidateReference(i,'Waiting for playback target.');
      else if(!compatibleReference(draft,r.profile,editableLevels,levels))invalidateReference(i,'Requires matching route, target and reference levels.');
      else if(r.ready&&!currentReferenceSample(r,levels))invalidateReference(i,'');
    }
    renderGraph();renderComparisons();
    if(!previewTimer)previewTimer=setTimeout(()=>{previewTimer=0;requestPreview();},120);
  }
  function sampleProfile(profile,levels){
    const args={profile:copy(profile),blackNits:levels.black,inheritedWhiteNits:levels.white,domainNits:levels.domain,samples:256};
    if(levels.circuit)args.circuit=levels.circuit;
    if(isDynamicBase(profile.advanced?.baseCurve)&&levels.dynamicPeak)
      args.dynamicPeakNits=levels.dynamicPeak;
    if(profile.route>=2&&Number.isFinite(levels.source))
      args.sourcePeakNits=levels.source;
    return api('previewQuick',args);
  }
  async function requestPreview(){
    if(page!=='editor'||!draft?.advanced||document.hidden)return;if(previewBusy){previewAgain=true;return;}
    const version=previewVersion,ref=currentRef(),origin=draft,context=editCircuit;
    const current=()=>page==='editor'&&draft===origin&&editCircuit===context&&
      referenceSampleKey(draft,currentRef())===referenceSampleKey(origin,ref)&&!document.hidden;
    if(!Number.isFinite(ref.black)||!Number.isFinite(ref.white)){
      for(let i=0;i<2;i++)if(references[i]?.profile)invalidateReference(i,'Reference levels unavailable.');
      return;
    }
    previewBusy=true;
    try{
      if(previewContext?.version!==version){
        const r=await sampleProfile(draft,ref);
        if(!current()||version!==previewVersion)return;
        acceptEditablePreview(r,ref,version);
        if(!$('output-controls').contains(document.activeElement))renderOutput();
        if(draft.advanced?.tonalRanges?.some(r=>r.type==='shadowLift')&&!$('quick-controls').contains(document.activeElement))renderQuick();
        renderGraph();renderComparisons();
      }
      // The reference curves depend on the profile and mastering peak, not the live scene.
      if(!current()||version!==previewVersion)return;
      for(let i=0;i<2;i++){
        const comparison=references[i];
        if(!comparison?.profile)continue;
        const levels=currentRef(comparison.profile);
        if(live&&(!ref.native||!levels.native)){invalidateReference(i,'Waiting for playback target.');continue;}
        if(!compatibleReference(draft,comparison.profile,ref,levels)){invalidateReference(i,'Requires matching route, target and reference levels.');continue;}
        if(currentReferenceSample(comparison,levels))continue;
        try{
          const result=await sampleProfile(comparison.profile,levels);
          if(!current()||version!==previewVersion)return;
          if(references[i]!==comparison)continue;
          comparison.inputStage=result.scope==='source-to-output-luminance'?'source':'post';
          comparison.points=result.points;comparison.sourcePoints=result.sourcePoints;comparison.outputPoints=result.outputPoints;
          comparison.sampledLevels=referenceSampleKey(comparison.profile,levels);comparison.ready=true;referenceErrors[i]='';
          renderGraph();renderComparisons();
        }catch(e){if(current()&&references[i]===comparison){invalidateReference(i,'Preview unavailable: '+e.message);if(!previewRetried)previewRetryAt=Date.now()+2000;}}
      }
    }catch(e){if(current()){
      if(version!==previewVersion)return;
      if(!previewRetried)notice('Curve unavailable: '+e.message,true);
      if(!['invalid-request','invalid-profile','invalid-target'].includes(e.message)){
        for(let i=0;i<2;i++)if(references[i]?.profile)invalidateReference(i,'Editable preview unavailable.');
        if(!previewRetried)previewRetryAt=Date.now()+2000;
      }
    }}
    finally{previewBusy=false;if(previewAgain){previewAgain=false;requestPreview();}}
  }
  const graphScales=[1,5,10,20,50,80,100,120,150,200,300,400,600,800,1000,1500,2000,3000,4000,6000,10000];
  const graphInput=$('graph-input-zoom'),inputAuto=$('input-peak-auto'),inputManual=$('input-peak-manual');
  const graphButtons=['graph-neutral','legend-ref-1','legend-ref-2'];
  for(const info of [$('scene-stats'),document.querySelector('.dtm-legend-references')])
    $('graph-tools').append(info);
  const compactLegend=matchMedia('(max-width:620px)');
  function placeNeutral(){
    const neutral=$('graph-neutral');
    if(compactLegend.matches)$('graph-tools').append(neutral);
    else $('legend-ref-1').before(neutral);
  }
  compactLegend.addEventListener('change',placeNeutral);
  placeNeutral();
  const graphToggles=[true,true,true];
  let nearBlack=false,graphView='source';
  function renderInputPeak(input=inputPeakFor(draft)){
    const {locked,peak,kind,detached}=input,manual=!locked&&inputPeakManual;
    inputAuto.disabled=inputManual.disabled=locked;
    inputAuto.setAttribute('aria-pressed',String(!manual));
    inputManual.setAttribute('aria-pressed',String(manual));
    graphInput.disabled=!manual;
    const choices=!Number.isFinite(peak)?['']:manual?graphScales:[peak];
    const options=choices.map(n=>option(n,n===''?'—':nits(n))).join('');
    if(graphInput.dataset.options!==options){
      graphInput.innerHTML=options;graphInput.dataset.options=options;
    }
    graphInput.value=peak??'';
    $('mobile-graph-settings').textContent=$('desktop-graph-settings').textContent=Number.isFinite(peak)?nits(peak):t('Input peak');
    const metadata=$('input-peak-metadata');
    metadata.textContent=detached||kind==='Mastering peak'?'':t(kind);
    metadata.hidden=!metadata.textContent;
  }
  for(const [button,manual] of [[inputAuto,false],[inputManual,true]])button.addEventListener('click',()=>{
    if(!draft||inputPeakFor(draft).locked||inputPeakManual===manual)return;
    inputPeakManual=manual;
    renderInputPeak();queuePreview();
  });
  bind('graph-input-zoom',()=>{
    if(!draft||inputPeakFor(draft).locked||!inputPeakManual||!graphScales.includes(Number(graphInput.value)))return;
    manualInputPeak=Number(graphInput.value);
    renderInputPeak();queuePreview();
  },'change');
  function graphMode(){
    const ctx=previewContext;
    if(graphView==='source'&&(ctx?.sourcePoints?.length||ctx?.inputStage==='source'))return 'source';
    return ctx?.outputPoints?.length||ctx?.inputStage!=='source'?'post':'source';
  }
  function graphSample(sample){
    const mode=graphMode();
    if(mode==='post'&&sample?.profile&&filtersUseSource(sample.profile)!==filtersUseSource(draft))return null;
    return sample?.[mode==='source'?'sourcePoints':'outputPoints']??
      (sample?.inputStage===mode?sample.points:null);
  }
  function graphLimits(ctx,sourceAxis){
    if(nearBlack)return [10,10];
    const ref=currentRef(),peak=resolvedTonePeak(ref);
    const output=!sourceAxis&&filtersUseSource(draft)?sourceFilterDomain(draft.route,peak):peak;
    if(!sourceAxis)return [output,output];
    if(draft.route===0)return [isDynamicBase(draft.advanced?.baseCurve)?sdrExpansionSourcePeak:100,output];
    if(draft.route===1)return [Math.max(sdrExpansionSourcePeak,ctx?.sourcePeak??0),output];
    return [ref.source??ctx?.sourcePeak??simulatedSourcePeak,output];
  }
  for(const [id,mode] of [['graph-source','source'],['graph-output','post']])bind(id,()=>{
    if(!draft||$(id).disabled||graphMode()===mode)return;
    graphView=mode;nearBlack=false;
    if(mode==='source'&&isDynamicBase(draft.advanced?.baseCurve))queuePreview();
    else {renderGraph();renderComparisons();}
  });
  for(const [index,id] of graphButtons.entries())bind(id,()=>{
    graphToggles[index]=!graphToggles[index];
    renderGraph();
  });
  bind('graph-near-black',()=>{
    nearBlack=!nearBlack;renderGraph();
  });
  const simulateButton=$('simulate-peak'), simulationPanel=$('peak-simulation');
  const mobileGraph=matchMedia('(max-width:900px)');
  function placeSimulation(){
    $(mobileGraph.matches?'mobile-graph-settings':'desktop-graph-settings').before(simulateButton);
  }
  mobileGraph.addEventListener('change',placeSimulation);
  placeSimulation();
  const simulatedPeak=$('simulated-peak'), simulatedValue=$('simulated-peak-value');
  let simulatedProfile, simulatedResult, simulationTimer=0, simulationPending, simulationBusy=false;
  const simulatedAverage=$('simulated-average'), simulatedAverageValue=$('simulated-average-value');
  function simulationContext(ref){
    return JSON.stringify([draftVersion,ref.black,ref.white,ref.peak,ref.domain,ref.circuit,ref.source,
      ref.dynamicPeak?.[1]]);
  }
  function setSimulation(open){
    simulationPanel.hidden=!open;
    simulateButton.setAttribute('aria-expanded',String(open));
  }
  bind('simulate-peak',()=>{
    setSimulation(simulationPanel.hidden);
    renderGraph();
  });
  simulationPanel.addEventListener('keydown',event=>{
    if(event.key!=='Escape')return;
    setSimulation(false);
    simulateButton.focus({preventScroll:true});
    renderGraph();
  });
  simulatedPeak.addEventListener('input',renderGraph);
  simulatedAverage.addEventListener('input',renderGraph);

  function simulationPoints(dynamic,max,ref){
    const limit=Math.min(10000,Math.floor(max));
    simulateButton.hidden=tab!=='tone'||!dynamic||nearBlack||limit<2;
    if(simulateButton.hidden&&!simulationPanel.hidden)setSimulation(false);
    if(simulationPanel.hidden)return null;
    const usesAverage=usesSceneAverage(draft.advanced?.baseCurve);
    $('simulation-average-field').hidden=!usesAverage;
    simulatedPeak.max=limit;
    if(simulatedProfile!==draft){
      simulatedProfile=draft;
      simulatedPeak.value=Math.round(limit*.8);
      simulatedAverage.max=simulatedPeak.value;
      simulatedAverage.value=Math.round(ref.dynamicPeak?.[2]??Number(simulatedPeak.value)*.1);
    }
    const peak=Number(simulatedPeak.value);
    simulatedAverage.max=peak;
    const average=usesAverage?Number(simulatedAverage.value):0;
    for(const [slider,value] of [[simulatedPeak,simulatedValue],[simulatedAverage,simulatedAverageValue]]){
      const label=num(Number(slider.value))+' '+t('nits');
      value.textContent=label;
      slider.setAttribute('aria-valuetext',label);
      slider.style.setProperty('--progress',100*(Number(slider.value)-Number(slider.min))/
        (Number(slider.max)-Number(slider.min))+'%');
    }
    const context=simulationContext(ref);
    const key=context+':'+peak+':'+average;
    const previous=simulatedResult?.profile===draft&&simulatedResult.context===context?simulatedResult:null;
    if(previous?.key===key)return previous;
    if(!simulationBusy){
      simulationPending={profile:draft,ref,context,key,peak,average};
      if(!simulationTimer)simulationTimer=setTimeout(()=>{
        const request=simulationPending;
        simulationTimer=0;
        simulationPending=null;
        sampleSimulation(request);
      },45);
    }
    return previous;
  }

  async function sampleSimulation({profile,ref,context,key,peak,average}){
    if(page!=='editor'||tab!=='tone'||draft!==profile||simulationPanel.hidden)return;
    const selectedAverage=usesSceneAverage(draft.advanced?.baseCurve)?simulatedAverage.value:0;
    if(simulationContext(currentRef())+':'+simulatedPeak.value+':'+selectedAverage!==key)return;
    simulationBusy=true;
    try{
      const result=await sampleProfile(profile,{...ref,dynamicPeak:[peak,ref.dynamicPeak?.[1]??ref.source??Number(simulatedPeak.max),average]});
      simulatedResult={profile,context,key,peak,points:result.sourcePoints};
    }catch{
      simulatedResult={profile,context,key,peak,points:null};
    }finally{
      simulationBusy=false;
      if(page==='editor'&&tab==='tone'&&draft)renderGraph();
    }
  }

  let peakReferences;
  function peakReferenceCurves(dynamic,ref){
    if(!dynamic||nearBlack)return [];
    const peaks=[resolvedTonePeak(ref),ref.source];
    const context=simulationContext(ref)+':'+peaks.join(':');
    if(peakReferences?.profile===draft&&peakReferences.context===context)
      return peakReferences.curves;
    const pending={profile:draft,context,curves:[]};
    peakReferences=pending;
    const mastering=ref.dynamicPeak?.[1]??ref.source??peaks[0];
    const settings=[
      {type:'target',peak:peaks[0]},
      {type:'master',peak:peaks[1]}
    ];
    (async()=>{
      for(const entry of settings){
        if(!Number.isFinite(entry.peak)||entry.peak<=0)continue;
        try{
          const average=entry.peak*.1;
          const result=await sampleProfile(pending.profile,{...ref,dynamicPeak:[entry.peak,mastering,average]});
          if(peakReferences!==pending||draft!==pending.profile)return;
          if(result.sourcePoints?.length)pending.curves.push({...entry,points:result.sourcePoints});
        }catch{
          if(peakReferences!==pending||draft!==pending.profile)return;
        }
      }
      if(peakReferences===pending&&page==='editor'&&tab==='tone')renderGraph();
    })();
    return pending.curves;
  }

  const curveGraph=$('curve-graph');
  let graphPointer=null,drawGraphHover=null;
  curveGraph.addEventListener('pointermove',event=>{
    graphPointer=[event.clientX,event.clientY];
    drawGraphHover?.();
  });
  const clearGraphHover=()=>{
    graphPointer=null;
    drawGraphHover?.();
  };
  curveGraph.addEventListener('pointerleave',clearGraphHover);
  curveGraph.addEventListener('pointercancel',clearGraphHover);
  function attachGraphHover(graph,points,layout,max,outputMax){
    const group=graph.querySelector('.curve-hover'),peak=graph.querySelector('.frame-peak-dot');
    if(!group)return null;
    const guide=group?.querySelector('path'),dot=group?.querySelector('circle');
    const [input,output]=group?.querySelectorAll('.curve-hover-value')??[];
    const [inputText,outputText]=group?.querySelectorAll('text')??[];
    const {left,top,plotWidth:width,plotHeight:height}=layout;
    const right=left+width,bottom=top+height,badgeWidth=124,badgeHeight=22;
    const inputAxis=graph.querySelector('.axis-input'),outputAxis=graph.querySelector('.axis-output');
    const bound=(value,min,max)=>Math.min(max,Math.max(min,value));
    return ()=>{
      group?.setAttribute('visibility','hidden');
      if(!group||!graphPointer)return;
      const [clientX,clientY]=graphPointer;
      const x=inputAxis.getBoundingClientRect(),y=outputAxis.getBoundingClientRect();
      if(!x.width||clientX<x.left||clientX>x.right||clientY<y.top||clientY>y.bottom)return;
      if(peak){
        const box=peak.getBoundingClientRect();
        if(Math.hypot(clientX-box.x-box.width/2,clientY-box.y-box.height/2)<=12)return;
      }
      const point=curvePointAt(points,(clientX-x.left)/x.width*max);
      if(!point||point[1]<0||point[1]>outputMax)return;
      const [nitsIn,nitsOut]=point;
      const px=left+nitsIn/max*width,py=bottom-nitsOut/outputMax*height;
      guide.setAttribute('d','M '+left+' '+py+' H '+px+' V '+bottom);
      dot.setAttribute('cx',px);
      dot.setAttribute('cy',py);
      const inputLeft=bound(px-badgeWidth/2,left,right-badgeWidth);
      input.setAttribute('transform','translate('+inputLeft+' '+(bottom-badgeHeight)+')');
      const outputLeft=left+5;
      const outputTop=px<=outputLeft+badgeWidth+5
        ? py+(py<top+badgeHeight+8?8:-badgeHeight-8)
        : py-badgeHeight/2;
      output.setAttribute('transform','translate('+outputLeft+' '+bound(outputTop,top,bottom-badgeHeight)+')');
      inputText.textContent=t('Nits in')+' · '+(max<=10?nits(nitsIn):graphNits(nitsIn));
      outputText.textContent=t('Nits out')+' · '+(outputMax<=10?nits(nitsOut):graphNits(nitsOut));
      group.setAttribute('visibility','visible');
    };
  }
  function renderGraph(){
    if(!draft)return;
    const sourceAxis=graphMode()==='source',ctx=previewContext;
    $('graph-source').disabled=!ctx?.sourcePoints?.length&&ctx?.inputStage!=='source';
    $('graph-output').disabled=!ctx?.outputPoints?.length&&ctx?.inputStage==='source';
    $('graph-source').setAttribute('aria-pressed',String(sourceAxis));
    $('graph-output').setAttribute('aria-pressed',String(!sourceAxis));
    const [max,outputMax]=graphLimits(ctx,sourceAxis),graph=$('curve-graph');
    graphButtons.forEach((id,index)=>$(id).setAttribute('aria-pressed',String(graphToggles[index])));
    $('graph-near-black').setAttribute('aria-pressed',String(nearBlack));
    if(!Number.isFinite(max)||max<=0||!Number.isFinite(outputMax)||outputMax<=0){graph.replaceChildren();graphMarkup='';drawGraphHover=null;return;}
    const layout=graphAxis(max,graph.clientWidth,graph.clientHeight,outputMax,languageTag,true);
    for(const id of ['desktop-graph-settings','mobile-graph-settings'])
      $(id).textContent=num(max)+' '+t('nits');
    const {left,top,plotWidth:width,plotHeight:height,labels,inputLabels}=layout;
    const bottom=top+height,right=left+width;
    const x=v=>left+v/max*width,y=v=>bottom-v/outputMax*height;
    const viewBox='0 0 '+layout.width+' '+layout.height;
    if(graph.getAttribute('viewBox')!==viewBox)graph.setAttribute('viewBox',viewBox);
    let svg='';
    for(let i=0;i<=4;i++){
      const xx=x(max*i/4),yy=y(outputMax*i/4);
      svg+='<line class="grid-line" x1="'+xx+'" y1="'+top+'" x2="'+xx+'" y2="'+bottom+'"/><line class="grid-line" x1="'+left+'" y1="'+yy+'" x2="'+right+'" y2="'+yy+'"/><text x="'+(left-10)+'" y="'+(yy+4)+'" text-anchor="end">'+labels[i]+'</text><text x="'+xx+'" y="'+(bottom+16)+'" text-anchor="'+(i===0?'start':i===4?'end':'middle')+'">'+inputLabels[i]+'</text>';
    }
    const sourceFilters=!sourceAxis&&filtersUseSource(draft);
    const inputLabel=t((sourceAxis||sourceFilters?(draft.route<2?'SDR input':'HDR input'):'Mapped image')+' (nits)');
    const outputLabel=t((sourceFilters?'Filtered source':'Display output')+' (nits)');
    const key=draft.advanced?.baseCurve;
    const dynamic=sourceAxis&&isDynamicBase(key);
    const ref=currentRef();
    const simulation=simulationPoints(dynamic,max,ref);
    const simulated=simulation?.points;
    document.querySelector('.legend-simulated').hidden=!simulated?.length;
    const scene=dynamic&&ref.dynamicPeak?.[0]>0&&ctx?.baseKey===key&&ctx.sceneSource===ref.sceneSource&&
      ctx.scene?.[0]>0?ctx.scene:null;
    const scenePeak=scene?.[0];
    $('graph-panel').classList.toggle('dynamic-graph',dynamic);
    $('scene-stats').hidden=!scene;
    const count=draft.advanced?.tonalRanges?.filter(b=>b.enabled).length||0;
    const composed=dynamic&&count>0;
    $('legend-editable').hidden=dynamic;
    $('legend-composed').hidden=!composed;
    if(composed)$('legend-composed').textContent='DTM + '+count+' '+t(count===1?'filter':'filters');
    if(dynamic)
      $('scene-live-values').textContent=Number.isFinite(scenePeak)?num(Math.round(scenePeak))+' '+t('nits'):'—';
    graph.setAttribute('aria-label',inputLabel+' → '+outputLabel);
    const outputLabelY=top+10;
    svg+='<text class="axis-caption" transform="translate('+(left+16)+' '+outputLabelY+') rotate(-90)" text-anchor="end">'+esc(t('Nits output'))+'</text><text class="axis-caption" x="'+(right-8)+'" y="'+(bottom-8)+'" text-anchor="end">'+esc(t('Nits input'))+'</text><line class="axis axis-output" x1="'+left+'" y1="'+top+'" x2="'+left+'" y2="'+bottom+'"/><line class="axis axis-input" x1="'+left+'" y1="'+bottom+'" x2="'+right+'" y2="'+bottom+'"/>';
    const coordinates=points=>points.filter(p=>Array.isArray(p)&&p.length===2&&p.every(Number.isFinite)).map(p=>x(p[0]).toFixed(2)+','+y(p[1]).toFixed(2)).join(' ');
    svg+='<defs><clipPath id="curve-clip"><rect x="'+left+'" y="'+top+'" width="'+width+'" height="'+height+'"/></clipPath></defs><g clip-path="url(#curve-clip)">';
    const base=sourceAxis&&draft.advanced?.tonalRanges?.length?ctx?.basePoints:null;
    const showBase=Boolean(base?.length);
    const dynamicBase=dynamic&&composed&&showBase;
    const points=graphSample(ctx)??previewPoints;
    $('legend-dtm-base').hidden=!dynamicBase;
    $('legend-dtm-base').textContent=t('DTM only');
    $('graph-neutral').textContent=t(showBase&&!dynamicBase?'Base mapping':sourceAxis?'Neutral':'No adjustments');
    if(points.length){
      svg+='<defs><linearGradient id="curve-wash" x2="0" y2="1"><stop stop-opacity=".19"/>'+
        '<stop offset="1" stop-opacity=".008"/></linearGradient>'+
        '<linearGradient id="curve-spectrum"><stop/><stop offset=".55"/><stop offset="1"/></linearGradient></defs>'+
        '<polygon fill="url(#curve-wash)" points="'+coordinates([[points[0][0],0],...points,[points[points.length-1][0],0]])+'"/>';
    }
    if(dynamicBase&&points.length){
      svg+='<polygon class="dtm-filter-fill" points="'+coordinates([...points,...[...base].reverse()])+'"/>';
      svg+='<polyline class="dtm-base-line" points="'+coordinates(base)+'"/>';
    }
    if(graphToggles[0]){
      if(showBase&&!dynamicBase)svg+='<polyline class="baseline" points="'+coordinates(base)+'"/>';
      else {
        const diagonal=Math.min(max,outputMax);
        svg+='<path class="baseline" d="M '+x(0)+' '+y(0)+' L '+x(diagonal)+' '+y(diagonal)+'"/>';
      }
    }
    const peakCurves=peakReferenceCurves(dynamic,ref);
    for(const type of ['target','master']){
      const legend=$('legend-'+type+'-curve'),curve=peakCurves.find(entry=>entry.type===type);
      legend.hidden=!curve;
      if(!curve)continue;
      const level=num(curve.peak)+' '+t('nits');
      legend.querySelector('strong').textContent=level;
      const end=Math.min(curve.peak,max);
      const point=curvePointAt(curve.points,end);
      if(!point)continue;
      const trace=curve.points.filter(p=>p[0]<end);
      svg+='<polyline class="dtm-reference-curve dtm-reference-'+type+'" points="'+coordinates([...trace,point])+'"/>';
    }
    for(let i=0;i<2;i++){
      const r=references[i],pts=r?.ready&&graphSample(r);
      if(graphToggles[i+1]&&pts?.length)svg+='<polyline class="reference-line ref-'+(i+1)+(selectedSlot===i+1?' selected-line':'')+'" points="'+coordinates(pts)+'"/>';
    }
    if(points.length){
      const split=scenePeak<max?curvePointAt(points,scenePeak):null;
      if(split){
        const before=points.filter(p=>p[0]<scenePeak),after=points.filter(p=>p[0]>scenePeak);
        svg+='<polyline class="curve-line" points="'+coordinates([...before,split])+'"/>'+
          '<polyline class="curve-line outside-scene" points="'+coordinates([split,...after])+'"/>';
      }else svg+='<polyline class="curve-line" points="'+coordinates(points)+'"/>';
    }
    let simulatedDot='';
    if(simulated?.length){
      const peak=simulation.peak,point=curvePointAt(simulated,peak);
      if(point){
        const trace=simulated.filter(p=>p[0]<peak);
        svg+='<polyline class="simulated-curve" points="'+coordinates([...trace,point])+'"/>';
        if(point[1]>=0&&point[1]<=outputMax)
          simulatedDot='<circle class="simulated-dot" cx="'+x(peak)+'" cy="'+y(point[1])+'" r="3.25"/>';
      }
    }
    svg+='</g>'+simulatedDot;
    for(const [name,value] of Object.entries(previewMarkers)){
      if(!Number.isFinite(value)||value<=0||value>max)continue;
      const xx=x(value),rightSide=value>max*.65;
      svg+='<line class="transition-guide" x1="'+xx+'" y1="'+top+'" x2="'+xx+'" y2="'+bottom+'"/>'+
        '<text class="transition-label" x="'+(xx+(rightSide?-4:4))+'" y="'+(top+(name==='shadow'?30:46))+'" text-anchor="'+
        (rightSide?'end':'start')+'">'+(name==='shadow'?'Shadows ':'Highlights ')+graphNits(value,name==='shadow'?2:0)+'</text>';
    }
    const frame=Boolean(currentRef().native&&!circuitPending()&&captureFresh&&videoFrame.complete&&
      videoFrame.naturalWidth>0&&videoFrame.src===captureFrame?.image)?captureFrame:null;
    const receipt=frame?displayedReceipt():null;
    const threshold=draft.advanced?.compressor?.thresholdNits;
    if(sourceAxis&&Number.isFinite(threshold)&&threshold<=max&&draft.advanced?.conversionPreset){
      const xx=x(threshold),end=threshold>max/2;
      svg+='<line class="source-guide" x1="'+xx+'" x2="'+xx+'" y1="'+top+'" y2="'+bottom+'"/>'+
        '<text class="source-guide-label" x="'+(xx+(end?-6:6))+'" y="'+(top+14)+'" text-anchor="'+
        (end?'end':'start')+'">'+(draft.route===0?'Threshold':'HDR threshold')+' · '+graphNits(threshold)+'</text>';
    }
    const sourceDomain=sourceAxis||sourceFilters;
    const peakCurve=live&&!receipt?.adjusted?[]:
      selectedSlot?(graphSample(references[selectedSlot-1])??[]):points;
    const scenePoint=scenePeak<=max?curvePointAt(points,scenePeak):null;
    const framePoint=dynamic?scenePoint:
      studioFramePeakPoint(peakCurve,frame,receipt,max,outputMax,sourceDomain);
    const readout=$('graph-peak-value');
    readout.hidden=!framePoint;
    if(framePoint){
      const [input,output]=framePoint;
      const value=num(input)+' → '+num(output)+' '+t('nits');
      readout.textContent=t('Peak')+' '+value;
      readout.title=(dynamic?t('DTM scene peak'):t('Peak brightness'))+
        (dynamic&&Number.isFinite(scene?.[2])?' · '+t('Average')+' '+num(scene[2])+' '+t('nits'):'');
      svg+='<circle class="frame-peak-dot" cx="'+x(input).toFixed(2)+'" cy="'+y(output).toFixed(2)+'" r="4.5"><title>'+esc(value)+'</title></circle>';
    }else readout.textContent='';
    if(points.length){
      const badge='<g class="curve-hover-value"><rect width="124" height="22" rx="5"/><text x="62" y="15" text-anchor="middle"/></g>';
      svg+='<g class="curve-hover" visibility="hidden" aria-hidden="true"><path/>'+badge+badge+'<circle r="5"/></g>';
    }
    if(graphMarkup!==svg){
      graph.innerHTML=svg;
      graphMarkup=svg;
      drawGraphHover=attachGraphHover(graph,points,layout,max,outputMax);
      drawGraphHover?.();
    }
  }
  let graphFrame=0,graphMarkup='';
  if(typeof ResizeObserver==='function')new ResizeObserver(()=>{
    if(!graphFrame&&page==='editor'&&tab==='tone')graphFrame=requestAnimationFrame(()=>{
      graphFrame=0;if(page==='editor'&&tab==='tone')renderGraph();
    });
  }).observe($('curve-graph'));
  function tweakValue(k,d){return draft.tweaks[k]??d.neutral;}
  const formatTweak=v=>Number(v.toPrecision(7));
  function tweakHelp(d){
    const driver=d.requiresNonNeutral,owner=catalogue.descriptors[driver];
    return owner&&Math.fround(tweakValue(driver,owner))===owner.neutral
      ? 'Applies when '+title(driver)+' differs from '+decimalValue(owner.neutral)
      : (d.units?d.units+' · ':'')+'neutral '+decimalValue(d.neutral);
  }
  function tweakSupported(k){
    if(live&&dynamic?.available&&state.playback?.circuit===editCircuit)
      return Boolean(dynamic.tweaks?.[k]?.supported);
    return catalogue.circuits.some(c=>c.route===draft.route&&c.staticTweaks?.includes(k));
  }
  function renderReferenceControls(){
    const el=$('reference-controls'),a=draft.advanced;
    el.hidden=tab!=='calibration'||!a;
    if(el.hidden)return;
    const ref=currentRef(),attrs=toneLocked()?' disabled':'';
    const reference=(key,label,value,manual,effective,max)=>'<div class="ref"><label class="slider-line">'+esc(t(label))+
      '<select data-reference-mode="'+key+'"'+attrs+' aria-label="'+label+' mode">'+
      option('auto','Auto',!manual)+option('manual',t('Manual'),manual)+'</select></label>'+
      (manual?'<input type="number" step="any" min="0" max="'+max+'" aria-label="'+label+' in nits" data-reference="'+key+
        '" value="'+esc(key==='black'?sliderReadout(value,'blackNits'):decimalValue(value))+'"'+attrs+'>':'')+
      '<span>'+esc(key==='black'?(effective>0&&effective<.01?blackNits(effective):sliderReadout(effective,'blackNits')+' nits'):nits(effective))+'</span></div>';
    el.innerHTML='<div class="references">'+
      reference('white','Reference white',a.referenceWhiteNits,a.referenceWhiteNits>0,ref.white,Math.min(ref.peak,draft.targetNits))+
      reference('black','Display black',draft.blackNits,draft.blackNits>=0,ref.black,5)+'</div>';
  }
  function clampReferenceTransitions(){
    const ref=currentRef(),a=draft.advanced;
    for(const group of ['shadow','highlight']){
      const limits=transitionLimits(group,ref);
      if(limits&&a[group+'Transition']&&!a[group+'Relative'])
        a[group+'Transition']=clampTransition(a[group+'Transition'],limits);
    }
  }
  $('reference-controls').addEventListener('change',handle(e=>{
    const t=e.target,key=t.dataset.referenceMode||t.dataset.reference;
    if(!key||toneLocked())return;
    const ref=currentRef(),manual=t.dataset.referenceMode?t.value==='manual':true;
    const value=t.dataset.referenceMode?(key==='black'?ref.black:ref.white):t.valueAsNumber;
    if(manual&&!Number.isFinite(value)){renderReferenceControls();return;}
    const black=Math.fround(ref.black),white=Math.fround(ref.white);
    if(key==='black')draft.blackNits=manual?Math.max(0,Math.min(5,nextNits(white,-1),Math.fround(value))):-1;
    else draft.advanced.referenceWhiteNits=manual
      ?Math.max(nextNits(black,1),Math.min(ref.peak,draft.targetNits,Math.fround(value))):0;
    clampReferenceTransitions();
    renderTweaks();markDirty();
  }));
  function renderTweaks(){
    const el=$('tweak-controls');if(tab==='tone'||!draft)return;
    $('tweak-title').textContent=t(title(tab))+(selectedSlot?' · Editable values (read only)':'');
    renderReferenceControls();
    const fields=Object.entries(catalogue.descriptors).filter(([,d])=>d.stage===tab);
    el.innerHTML=fields.length?fields.map(([k,d])=>{
      const unsupported=!tweakSupported(k);
      if(k==='mapping'&&(draft.advanced||quickPending()||unsupported)){
        const help=draft.advanced||quickPending()?'This profile uses Quick tone mapping.':'Unavailable on this circuit.';
        return '<div class="tweak-field"><span>'+esc(t(title(k)))+'</span><small class="tweak-help">'+esc(t(help))+'</small></div>';
      }
      const disabled=selectedSlot!==0||isLegacy()||unsupported;
      const attrs=' min="'+formatTweak(d.minimum)+'" max="'+formatTweak(d.maximum)+'" step="'+(d.discrete?1:'any')+'" data-tweak="'+esc(k)+'"'+(disabled?' disabled':'');
      const value=tweakValue(k,d),display=sliderReadout(value,k),label=t(k==='gamma'?'Gamma Correction':title(k));
      const stepButton=(direction,caption,verb)=>'<button type="button" class="tweak-step" data-tweak-step="'+direction+'" data-tweak-key="'+esc(k)+'" aria-label="'+esc(t(verb)+' '+label)+'"'+(disabled||(direction<0?value<=d.minimum:value>=d.maximum)?' disabled':'')+'>'+caption+'</button>';
      return '<div class="tweak-field"><label title="'+esc(tweakHelp(d))+'" for="tweak-number-'+k+'">'+esc(label)+'</label>'+
        '<div class="tweak-track">'+stepButton(-1,'−','Decrease')+
        '<input type="range" id="tweak-range-'+k+'" aria-label="'+esc(label)+'"'+attrs+
        ' value="'+formatTweak(value)+'" aria-valuetext="'+display+'">'+stepButton(1,'+','Increase')+'</div>'+
        '<input type="number" id="tweak-number-'+k+'" aria-label="'+esc(label)+'"'+attrs+' value="'+display+'">'+
        '<small class="tweak-help"'+(unsupported?'':' hidden')+'>'+esc(unsupported?'Unavailable on selected circuit':tweakHelp(d))+'</small></div>';
    }).join(''):'<p class="muted">No native descriptors reported.</p>';
    for(const slider of el.querySelectorAll('input[type=range]'))paintRange(slider);
    const overrides=tab==='calibration'&&draft.advanced&&(draft.advanced.referenceWhiteNits>0||draft.blackNits>=0);
    $('reset-group').disabled=selectedSlot!==0||isLegacy()||(!fields.length&&!overrides);
    $('clf-controls').hidden=tab!=='calibration';
    if(tab==='calibration')$('clf-controls').innerHTML='<h2>CLF · 1D</h2><p class="muted">'+(draft.clf||draft.lut?'LUT imported into this profile.':'No CLF LUT in this profile.')+'</p><p class="muted">Only the native compatible 1D subset. A matching linear route, target and primaries contract is required.</p>'+
      (usesNativeBase(draft)?'<p class="muted">Select None under Base mapping to import CLF.</p>':'')+
      '<div class="actions"><button id="clf-import"'+(!circuit(editCircuit)?.lut||isLegacy()||usesNativeBase(draft)?' disabled':'')+'>Import CLF</button><button id="clf-lut"'+(!row.id||dirty||!(draft.clf||draft.lut)?' disabled':'')+'>Export LUT</button><button id="clf-calibration"'+(!row.id||dirty?' disabled':'')+'>Export calibration</button><button id="clf-clear"'+(isLegacy()||!(draft.clf||draft.lut)?' disabled':'')+'>Remove LUT</button></div>';
    for(const node of all('#clf-controls p,#clf-controls button'))node.textContent=t(node.textContent);
    if(selectedSlot)all('#clf-controls button').forEach(b=>b.disabled=true);
  }
  function changeTweak(e){
    const t=e.target,k=t.dataset.tweak,d=catalogue.descriptors[k];
    if(selectedSlot||t.disabled||!d)return;
    const value=t.valueAsNumber;
    if(!Number.isFinite(value)){t.value=sliderReadout(tweakValue(k,d),k);return;}
    const v=Math.max(d.minimum,Math.min(d.maximum,Math.fround(d.discrete?Math.round(value):value)));
    if(v===d.neutral)delete draft.tweaks[k];else draft.tweaks[k]=v;
    const display=sliderReadout(v,k),slider=$('tweak-range-'+k);
    $('tweak-number-'+k).value=display;
    slider.value=formatTweak(v);
    paintRange(slider);
    slider.setAttribute('aria-valuetext',display);
    for(const button of $('tweak-number-'+k).closest('.tweak-field').querySelectorAll('[data-tweak-step]'))
      button.disabled=Number(button.dataset.tweakStep)<0?v<=d.minimum:v>=d.maximum;
    markDirty();
    if($('clf-lut'))$('clf-lut').disabled=true;if($('clf-calibration'))$('clf-calibration').disabled=true;
    for(const [key,desc] of Object.entries(catalogue.descriptors))if(desc.requiresNonNeutral===k){
      const input=$('tweak-number-'+key);
      if(input&&!input.disabled)input.closest('.tweak-field').querySelector('small').textContent=tweakHelp(desc);
    }
  }
  function stepTweak(key,direction,typed){
    const d=catalogue.descriptors[key],input=$('tweak-number-'+key);
    if(!d||input.disabled)return;
    let increment=.1;
    if(d.discrete||/hue$/i.test(key))increment=1;
    else if(key==='blackLevel')increment=.01;
    if(Number.isFinite(d.step)&&d.step>0)increment=d.step;
    const current=Number.isFinite(typed)?typed:tweakValue(key,d);
    input.value=String(Math.max(d.minimum,Math.min(d.maximum,current+direction*increment)));
    changeTweak({target:input});
  }
  $('tweak-controls').addEventListener('click',e=>{
    const button=e.target.closest('[data-tweak-step]');
    if(button&&!button.disabled)stepTweak(button.dataset.tweakKey,Number(button.dataset.tweakStep));
  });
  $('tweak-controls').addEventListener('keydown',e=>{
    if(!e.target.dataset.tweak||!['ArrowUp','ArrowDown'].includes(e.key))return;
    e.preventDefault();
    stepTweak(e.target.dataset.tweak,e.key==='ArrowUp'?1:-1,e.target.type==='number'?e.target.valueAsNumber:undefined);
  });
  $('tweak-controls').addEventListener('input',e=>{if(e.target.type==='range')changeTweak(e);});
  $('tweak-controls').addEventListener('change',e=>{if(e.target.type==='number')changeTweak(e);});
  bind('reset-group',()=>{
    if(selectedSlot)return;
    for(const [k,d] of Object.entries(catalogue.descriptors))if(d.stage===tab)delete draft.tweaks[k];
    if(tab==='calibration'&&draft.advanced){
      draft.advanced.referenceWhiteNits=0;draft.blackNits=-1;
      clampReferenceTransitions();
    }
    renderTweaks();markDirty();
  });
  function contractForm(){
    const initial=draft.clf?.contract??(draft.lut?Object.fromEntries(['version','route','primaries','transfer','targetNits','xy'].filter(k=>k in draft.lut).map(k=>[k,draft.lut[k]])):null);
    const gamut=({1:'bt709',2:'p3d65',3:'bt2020'})[draft.gamut];
    return '<p>Route: '+esc(routes[draft.route])+' · target '+nits(draft.targetNits)+' · linear transfer.</p>'+
      field('Primaries','clf-primaries','<select id="clf-primaries">'+['bt709','bt2020','p3d65','custom-d65'].map(k=>option(k,k,initial?.primaries===k||(!initial&&gamut===k))).join('')+'</select>')+
      field('Custom D65 xy array (only for custom primaries)','clf-xy','<input id="clf-xy" placeholder="JSON array of six chromaticities" value="'+esc(initial?.xy?JSON.stringify(initial.xy):'')+'">');
  }
  function contractValue(){
    const primaries=$('clf-primaries').value,custom=primaries==='custom-d65',contract={version:custom?2:1,route:draft.route,primaries,transfer:'linear',targetNits:draft.targetNits};
    if(custom)contract.xy=JSON.parse($('clf-xy').value);return contract;
  }
  $('clf-controls').addEventListener('click',handle(e=>{
    if(selectedSlot)return;const action=e.target.id;
    if(action==='clf-import'){
      if(presetPending())throw Error('Wait for the current preset.');
      if(usesNativeBase(draft))throw Error('Select None under Base mapping to import CLF.');
    }
    if(action==='clf-clear'){delete draft.clf;delete draft.lut;markDirty();renderTweaks();}
    else if(action==='clf-import')dialog('Import CLF',contractForm()+'<label class="field">CLF file<input type="file" id="clf-file" accept=".clf,.xml"></label>','Import into draft',async()=>{
      const file=$('clf-file').files[0];if(!file||file.size>1500000)throw Error('Choose a CLF file smaller than 1.5 MB.');
      if(presetPending())throw Error('Wait for the current preset.');
      draft=(await api('importClf',{profile:copy(draft),contract:contractValue(),clf:await file.text()})).profile;markDirty();renderEditor();
    });
    else if(action==='clf-lut'||action==='clf-calibration')dialog('Export CLF',contractForm(),'Download',async()=>{
      const result=await api('exportClf',{id:row.id,profileRevision:row.revision,kind:action==='clf-lut'?'lut':'calibration',contract:contractValue()});
      download(draft.name+'.clf',result.clf,'application/xml');download(draft.name+'.contract.json',JSON.stringify(result.contract,null,2),'application/json');
    });
  }));
  bind('export-json',()=>{if(presetPending())throw Error('Wait for the current preset.');download(draft.name+'.json',JSON.stringify(portable(draft),null,2),'application/json');});
  bind('remove-profile',()=>{
    const affected=catalogue.circuits.filter(c=>equalId(catalogue.assignments[c.key],row.id)).map(circuitLabel);
    dialog('Delete profile?','<p>Delete <strong>'+esc(row.name)+'</strong> permanently.</p><p class="muted">'+esc(affected.length?'Assignments returning to Default: '+affected.join(', '):'No default assignments.')+'</p>'+
      (equalId(row.id,state.playback?.effectiveId)?'<p class="bad">This profile is currently in use. Kodi owns the active selection.</p>':''),'Delete profile',async()=>{
      guardEditorTransition();if(live||presetPending())throw Error('Restore the live edit before deleting.');
      await api('delete',{id:row.id,profileRevision:row.revision});
      dirty=false;showPage('profiles');draft=row=baseline=null;
    });
  });

  const playingContext=(a,b)=>equalId(a?.serial,b?.serial)&&equalId(a?.generation,b?.generation)&&a.source===b.source;
  const circuitPending=()=>circuitSwitching||circuitReconciling||circuitChoices?.transaction?.state==='pending';
  const playbackMenu=$('playback-menu');
  let presentedPlayback=null,playbackSection='';
  const playbackOpen=()=>playbackMenu.matches(':popover-open');
  function placePlaybackMenu(){
    if(matchMedia('(max-width:900px)').matches){
      playbackMenu.style.inset='';
      playbackMenu.style.maxHeight='';
      return;
    }
    const anchor=$('playback-trigger').getBoundingClientRect(),zoom=studioZoom();
    playbackMenu.style.inset=Math.ceil(anchor.bottom/zoom+10)+'px '+Math.max(12,Math.round((document.documentElement.clientWidth-anchor.right)/zoom))+'px auto auto';
    playbackMenu.style.maxHeight=Math.max(100,(innerHeight-anchor.bottom)/zoom-22)+'px';
  }
  function showPlaybackSection(section=''){
    playbackSection=section;
    for(const key of ['circuit','profile']){
      $('playback-'+key).setAttribute('aria-expanded',String(section===key));
      $('playback-'+key+'-choices').hidden=section!==key;
    }
  }
  window.addEventListener('resize',()=>{if(playbackOpen())placePlaybackMenu();});
  playbackMenu.addEventListener('beforetoggle',e=>{
    if(e.newState==='open'){placePlaybackMenu();refreshCircuits();}
    else showPlaybackSection();
  });
  const controlBusy=()=>circuitPending()||toneBusy||saveBusy||playerBusy||
    openingEditor||settingsWriting||presetPending()||(liveBusy&&!receiptWait);
  const targetMatches=(p,c)=>p?.circuit===c?.key&&(p?.state==='presented'||livePresented());
  const playbackLabel=o=>nativeText(o.value,o.label);
  const playbackOption=(key,id,label,selected,detail='',disabled=false,route='',liveHint='')=>
    '<button type="button" data-playback-'+key+'="'+esc(id)+'" aria-pressed="'+selected+'"'+
    (disabled?' disabled':'')+(liveHint?' data-live-compatible':'')+
    '><span class="choice-route">'+(key==='circuit'?filterIcon(
      route===routes[2]?filters.compressor[1]:route===routes[1]?filters.expansion[1]:'M3 19 21 5'):'')+
      esc(route)+'</span><span class="choice-label">'+
    esc(label)+(detail?'<small>'+esc(detail)+'</small>':'')+'</span>'+
    (liveHint?'<span class="choice-live">'+esc(t(liveHint))+'</span>':'')+'</button>';
  function setPlaybackOptions(key,html){
    const choices=$('playback-'+key+'-choices');
    if(choices.dataset.markup!==html){choices.innerHTML=html;choices.dataset.markup=html;}
  }
  function presentedSignal(){
    const {player,videoInfo}=state;
    if(!player?.playing||!equalId(onscreenSignal?.serial,player.serial))onscreenSignal=null;
    // A seek can temporarily invalidate presentation telemetry for the same title.
    if(player?.playing&&videoInfo?.input?.format&&videoInfo?.output?.format)
      onscreenSignal={serial:player.serial,video:videoInfo};
    return onscreenSignal?.video;
  }
  function renderOnscreenInfo(video){
    const put=(id,value)=>{const node=$(id);if(node.textContent!==value)node.textContent=value;};
    put('onscreen-input-label',nativeText(41654,'Input'));
    put('onscreen-output-label',nativeText(40879,'Output'));
    const status=state.player?.playing?'Waiting for Kodi\u2026':'Nothing playing';
    const details=video?studioSignalLabels(video,languageTag,t):[[t(status),'',''],['\u2014','','']];
    for(const [index,side] of ['input','output'].entries()){
      ['format','mode','detail'].forEach((field,position)=>put(`onscreen-${side}-${field}`,details[index][position]));
    }
    const info=$('onscreen-info'),presented=String(Boolean(video));
    if(info.dataset.presented!==presented)info.dataset.presented=presented;
  }
  function renderCircuits(){
    const signal=presentedSignal();
    renderOnscreenInfo(signal);
    const player=state.player,p=state.playback,observed=state.observation??p;
    const data=circuitChoices,current=presentedChoice(data,player),c=circuit(p?.circuit);
    const input=signal?.input;
    const readOnly=input?.profile===20&&input.readOnly;
    const view=studioViewLabel(input,t);
    $('playback-view').hidden=!view;
    $('playback-view-value').textContent=view?'P'+input.profileDetail+' · '+view:'';
    const fresh=!readOnly&&current&&!circuitPending()&&p?.state!=='pending'&&
      (observed?.state==='presented'&&equalId(observed.generation,data.generation)&&
       equalId(observed.revision,data.revision)||data.effectiveId!=null);
    if(!player?.playing||!equalId(presentedPlayback?.serial,player.serial))presentedPlayback=null;
    if(readOnly){
      const output=signal.output.format;
      presentedPlayback={serial:player.serial,route:playbackRoute(input.format,output),
        label:input.transfer&&input.transfer!==output?input.transfer+' → '+output:output,
        profile:'',source:input.format,output,readOnly:true};
    }else if(presentedPlayback?.readOnly)presentedPlayback=null;
    if(fresh){
      const route=playbackRoute(data.source,data.output,current.lldv);
      const id=data.effectiveId??observed?.effectiveId;
      const profile=current.legacy?'':state.enabled===false?'Profiles off':
        Number(id)?byId(id)?.name??'Profile applied':'No profile';
      presentedPlayback={serial:player.serial,route,label:playbackLabel(current),profile,
        source:data.source,
        output:route?(current.lldv?'Dolby Vision LLDV':
          data.output==='Dolby Vision · TV-Led'?'Dolby Vision TV-Led':data.output):''};
    }
    const shown=presentedPlayback;
    $('playback-idle').hidden=Boolean(shown);
    const idle=t(player?.music?'Music':player?.playing?(circuitFeedback||'Waiting for Kodi…'):'Nothing playing');
    if($('playback-idle').textContent!==idle)$('playback-idle').textContent=idle;
    $('playback-trigger').hidden=!shown;
    const liveConfirmed=Boolean(shown&&!readOnly&&live?.confirmed&&p?.circuit===editCircuit&&
      equalId(live.receipt.generation,p?.generation));
    $('playback-live').hidden=!liveConfirmed;
    if(!shown){if(playbackOpen())playbackMenu.hidePopover();return;}
    $('playback-input').textContent=player?.title||shown.source||t('Unavailable');
    $('playback-trigger').dataset.hasTitle=String(Boolean(player?.title));
    $('playback-menu-input').textContent=shown.source||t('Unavailable');
    $('playback-output').textContent=studioFormatSummary(signal?.output?.format||shown.output)||t('Output pending');
    $('playback-menu-output').textContent=$('playback-output').textContent;
    $('playback-route').textContent=shown.route;
    $('playback-route').hidden=!shown.route;
    const sameFormat=shown.source&&shown.source===studioFormatSummary(signal?.output?.format||shown.output);
    $('playback-trigger').dataset.sameFormat=String(Boolean(sameFormat));
    $('playback-active').textContent=player?.title?shown.label:shown.label.replace(/^(Dolby Vision)\s+(?=\S)/i,
      (prefix,format)=>[shown.source,$('playback-output').textContent].includes(format)?'':prefix);
    $('playback-applied').textContent=t(shown.profile);
    $('playback-applied').hidden=liveConfirmed||!shown.profile;
    $('playback-trigger').title=[shown.source,shown.label,t(liveConfirmed?'Live Edit':shown.profile),shown.output].filter(Boolean).join(' · ');
    $('playback-circuit-value').textContent=shown.label;
    const busy=controlBusy()||!fresh;
    const choices=current&&!readOnly?data.options:[];
    $('playback-circuit').disabled=busy||!choices.length;
    const editorEligible=page==='editor'&&draft&&state.enabled&&!isLegacy()&&!selectedSlot;
    setPlaybackOptions('circuit',choices.map(o=>{
      const compatible=!busy&&editorEligible&&liveCompatibleOption(o,draft.route)&&
        o.circuit&&presetFitsCircuit(draft,o.circuit);
      const hint=compatible?(o!==current?'Profile matches':!admission()?'Live Edit available':''):'';
      return playbackOption('circuit',o.value,playbackLabel(o),o===current,
        o!==current&&!o.enabled&&o.reason?o.reason.replaceAll('-',' '):'',busy||!o.enabled,routes[o.route],hint);
    }).join(''));
    const reason=readOnly?'Live Edit unavailable':current?.legacy?'Profiles unavailable for Legacy circuits':
      state.enabled===false?'Profiles are off':
      current?.profileSwitch===false?'Change profiles for this circuit in Kodi.':
      data?.fallback?'Playback is using a fallback circuit. Profile switching is unavailable.':
      !targetMatches(p,c)?'Waiting for Kodi to confirm the playing circuit.':'';
    $('playback-profile').hidden=Boolean(reason);
    $('playback-profile-note').hidden=!reason;
    $('playback-profile-reason').textContent=t(reason);
    const profileBusy=busy||!equalId(p?.generation,data?.generation)||!equalId(p?.revision,data?.revision);
    $('playback-profile').disabled=profileBusy;
    $('playback-profile-value').textContent=t(liveConfirmed?'Live Edit':shown.profile);
    if(reason&&playbackSection==='profile')showPlaybackSection();
    const id=data?.effectiveId??observed?.effectiveId??0;
    setPlaybackOptions('profile',reason?'':catalogue.profiles.filter(o=>o.route===c.route)
      .map(o=>playbackOption('profile',o.id,o.name,equalId(o.id,id),'',profileBusy,routes[o.route]))
      .concat(playbackOption('profile',0,t('No profile'),equalId(id,0),'',profileBusy)).join(''));
    const feedback=readOnly?(signal.output.fallbackLabel?
      nativeText(signal.output.fallbackLabel,'Compatibility fallback'):''):t(circuitFeedback);
    $('circuit-status').hidden=!feedback;
    if($('circuit-status').textContent!==feedback)$('circuit-status').textContent=feedback;
  }
  async function refreshCircuits(){
    if(!signedIn||document.hidden||circuitReading||circuitSwitching)return;
    if(!state.player?.playing){
      circuitChoices=null;circuitFeedback='';circuitReconciling=false;renderCircuits();return;
    }
    if(state.videoInfo?.input?.readOnly){
      circuitChoices=null;circuitFeedback='';circuitReconciling=false;renderCircuits();return;
    }
    const serial=state.player.serial,observed=state.observation??state.playback;
    if(page!=='editor'&&!playbackOpen()&&!circuitReconciling&&presentedChoice(circuitChoices,state.player)&&
       equalId(circuitChoices.generation,observed?.generation)&&equalId(circuitChoices.revision,observed?.revision))return;
    circuitReading=true;
    try{
      const data=await api('circuitChoices');
      if(signedIn&&!circuitSwitching&&state.player?.playing&&equalId(serial,state.player.serial)){
        if(circuitChoices?.transaction?.state==='pending'&&['presented','refused','obsolete'].includes(data.transaction?.state)){
          circuitFeedback=data.transaction.state==='presented'?'':
            'Circuit switch '+data.transaction.state+' · '+(data.transaction.reason||'Playback changed.');
          circuitReconciling=true;
        }
        circuitChoices=data;
        const observed=state.observation??state.playback;
        if(circuitReconciling&&data.transaction?.state!=='pending'&&
           equalId(data.generation,observed?.generation)&&equalId(data.revision,observed?.revision))circuitReconciling=false;
        if(page==='editor')renderLive();
        else renderCircuits();
      }
    }catch(e){if(!ownerBusy(e)&&signedIn){circuitChoices=null;circuitFeedback='Circuit choices unavailable · '+e.message;renderCircuits();}}
    finally{circuitReading=false;}
  }
  const pauseCircuitPoll=()=>new Promise(resolve=>setTimeout(resolve,300));
  async function circuitOwner(op,params){
    for(let attempt=0;;attempt++){
      try{return await api(op,params);}
      catch(e){
        if(!ownerBusy(e)||attempt>=5)throw e;
        await pauseCircuitPoll();
        if(document.hidden||!signedIn)throw e;
      }
    }
  }
  async function restoreForCircuitSwitch(){
    if(!live)return;
    const token=live.token;
    let r=await restoreLive();
    for(let attempt=0;!(r?.finished&&r.state==='presented')&&attempt<20;attempt++){
      if(live?.token!==token)throw Error('Live Edit restore could not be confirmed.');
      await pauseCircuitPoll();
      r=await circuitOwner('liveReceipt',{token});
      if(live?.token===token)setReceipt(r);
    }
    if(!r?.finished||r.state!=='presented')throw Error('Wait for Kodi to present the original profile before switching.');
  }
  async function applyCircuitChoice(origin,value,format){
    if(controlBusy())throw Error('Wait for the current operation.');
    if(!signedIn||document.hidden||!state.player?.playing||!equalId(origin.serial,state.player.serial))throw Error('Playback changed.');
    const restoring=Boolean(live),resume=restoring&&!selectedSlot,route=draft?.route;
    let confirmed=false;
    circuitSwitching=true;circuitFeedback='Preparing circuit switch…';clearTimeout(liveTimer);renderCircuits();
    if(page==='editor'&&draft){
      waitCapture('Updating','Waiting for the playback circuit');renderOutput();renderQuick();renderLive();renderGraph();updatePlayer();
    }
    try{
      await restoreForCircuitSwitch();
      const prior=await circuitOwner('circuitChoices');
      if(!playingContext(origin,prior)||!restoring&&!equalId(origin.revision,prior.revision)||
         document.hidden||!signedIn||!equalId(prior.serial,state.player?.serial))
        throw Error('Playback changed before the switch.');
      const current=prior.options?.find(o=>equalId(o.value,value));
      if(!current?.enabled)throw Error(current?.reason||'The circuit is unavailable.');
      if(equalId(prior.current,value)&&!prior.fallback){circuitChoices=prior;circuitFeedback='';return;}
      const args={serial:prior.serial,generation:prior.generation,revision:prior.revision,value};
      if(format){
        const admitted=prior.formats?.find(o=>equalId(o.value,format.value)&&o.enabled&&JSON.stringify(o.lldvTarget)===JSON.stringify(format.lldvTarget));
        if(!admitted)throw Error('The LLDV format is unavailable.');
        args.format=admitted.value;args.lldvTarget=admitted.lldvTarget;
      }
      circuitReconciling=true;
      let observed=await circuitOwner('circuitSwitch',args);
      circuitChoices=observed;
      const transaction=observed.transaction;
      if(!equalId(observed.serial,prior.serial)||!equalId(transaction?.value,value))throw Error('Playback changed during the switch.');
      for(let attempt=0;observed.transaction?.state==='pending'&&attempt<25;attempt++){
        circuitFeedback='Waiting for the new circuit to present.';renderCircuits();
        await pauseCircuitPoll();
        try{
          const data=await api('circuitChoices');
          circuitChoices=data;
          if(!equalId(data.serial,prior.serial)||!equalId(data.transaction?.revision,transaction.revision)||
             !equalId(data.transaction?.value,value))throw Error('Playback changed during the switch.');
          observed=data;
        }catch(e){if(!ownerBusy(e))throw e;}
      }
      const result=observed.transaction;
      confirmed=result?.state==='presented'&&equalId(observed.current,value);
      circuitFeedback=confirmed?'':result?.state==='pending'?'Kodi is still confirming the circuit.':
        'Circuit switch '+(result?.state||'unconfirmed')+' · '+(result?.reason||'Check the playing circuit.');
    }catch(e){
      circuitFeedback='Circuit switch unavailable · '+e.message;
      try{circuitChoices=await api('circuitChoices');}catch{circuitChoices=null;}
      if(!circuitChoices)circuitReconciling=false;
    }finally{
      circuitSwitching=false;
      await refreshState();
      if(page==='editor'&&draft){renderOutput();renderQuick();queuePreview();renderLive();}
      await refreshCircuits();
      if(confirmed&&resume&&page==='editor'&&draft?.route===route&&!admission()){
        try{await startLive();}catch(e){notice(e.message,true);}
      }
    }
  }
  function choosePlaybackCircuit(value){
    const origin=circuitChoices,choice=origin?.options?.find(o=>equalId(o.value,value));
    if(!choice?.enabled||equalId(value,origin.current)&&!origin.fallback)return;
    value=choice.value;
    if(!choice.lldv)return applyCircuitChoice(origin,value);
    const formats=(origin.formats??[]).filter(f=>f.enabled);
    if(!formats.length)throw Error('No compatible LLDV format.');
    if(formats.length===1)return applyCircuitChoice(origin,value,formats[0]);
    dialog('LLDV output format',field('Format','circuit-lldv-format','<select id="circuit-lldv-format">'+
      formats.map(f=>option(f.value,f.label)).join('')+'</select>'),'Switch circuit',()=>{
      const format=formats.find(f=>equalId(f.value,$('circuit-lldv-format').value));
      if(format)return applyCircuitChoice(origin,value,format);
    });
  }
  async function choosePlaybackProfile(id){
    if(controlBusy())throw Error('Wait for the current operation.');
    const old=state.playback,player=state.player,data=circuitChoices;
    const active=presentedChoice(data,player),selected=byId(id);
    if(!active?.profileSwitch||data.fallback||active.legacy||state.enabled!==true||
       !targetMatches(old,circuit(old?.circuit))||!equalId(old.revision,data.revision)||
       !equalId(old.generation,data.generation)||(!equalId(id,0)&&!selected))
      throw Error('Playback changed.');
    if(equalId(id,old.effectiveId)&&!live)return;
    circuitSwitching=true;circuitFeedback='Applying profile…';clearTimeout(liveTimer);renderCircuits();
    if(page==='editor'){
      waitCapture('Updating','Waiting for the playback profile');
      renderLive();
    }
    try{
      const restore=Boolean(live);
      await restoreForCircuitSwitch();
      const observed=restore?await circuitOwner('studioState'):state;
      const p=observed.playback;
      if(!signedIn||document.hidden||!observed.player?.playing||!equalId(player.serial,observed.player.serial)||
         !equalId(old.generation,p?.generation)||p?.circuit!==old.circuit||
         !restore&&!equalId(old.revision,p?.revision)||
         p.state!=='presented'||observed.enabled!==true)throw Error('Playback changed.');
      const args={circuit:p.circuit,enabled:true,id:selected?.id??0,profileRevision:selected?.revision??0,
        generation:p.generation,revision:p.revision};
      if(active.lldv){
        if(!p.lldvTarget?.[0])throw Error('The LLDV format is unavailable.');
        args.lldvTarget=p.lldvTarget;
      }
      let result=await circuitOwner('apply',args);
      const receipt={generation:result.generation,revision:result.revision};
      for(let attempt=0;['pending','configured'].includes(result.state)&&attempt<25;attempt++){
        await pauseCircuitPoll();
        result=await circuitOwner('receipt',receipt);
      }
      if(result.state==='presented'&&equalId(result.effectiveId,id))circuitFeedback='';
      else if(['pending','configured'].includes(result.state))circuitFeedback='Kodi is still confirming the profile.';
      else throw Error(result.reason||'Profile not presented.');
    }catch(e){
      circuitFeedback='Profile unavailable · '+e.message.replaceAll('-',' ');
    }finally{
      circuitSwitching=false;
      await refreshState();
      await refreshCircuits();
    }
  }
  for(const key of ['circuit','profile']){
    bind('playback-'+key,()=>showPlaybackSection(playbackSection===key?'':key));
    $('playback-'+key+'-choices').addEventListener('click',handle(e=>{
      const choice=e.target.closest('button');
      if(!choice||choice.disabled)return;
      showPlaybackSection();
      $('playback-'+key).focus();
      return key==='circuit'?choosePlaybackCircuit(choice.dataset.playbackCircuit):
        choosePlaybackProfile(choice.dataset.playbackProfile);
    }));
  }
  function admission(){
    const p=state.playback,c=circuit(editCircuit);
    if(profileChanged())return 'Profile changed in Kodi. Save your draft as a new profile.';
    if(selectedSlot)return 'Return to Editable to start Live Edit.';
    if(!state.player?.playing)return 'Start video playback in Kodi before Live Edit.';
    if(state.videoInfo?.input?.readOnly)return 'Live Edit unavailable';
    if(circuitPending())return 'Wait for Kodi to present the playback circuit or profile.';
    if(!state.enabled)return 'Enable processing profiles in Kodi or Studio.';
    if(isLegacy())return 'Legacy free-point profiles are read only in Studio.';
    if(!p?.circuit||!p.generation||!p.revision)return 'Waiting for Kodi to confirm the playing circuit.';
    const current=presentedChoice(circuitChoices,state.player);
    const route=current&&equalId(circuitChoices.generation,p.generation)&&equalId(circuitChoices.revision,p.revision)
      ?playbackRoute(circuitChoices.source,circuitChoices.output,current.lldv):'';
    if(route&&route!==routes[draft.route])return 'Profile and playback routes differ.';
    if(p.circuit!==editCircuit||c?.route!==draft.route||c?.advanced===false)
      return 'The playing circuit does not support this profile.';
    if(!presetFitsCircuit(draft,p.circuit))
      return 'This preset requires a compatible conversion circuit.';
    if(!draft.advanced?.conversionPreset&&!draft.advanced?.autoPeak&&state.target?.available&&state.target.circuit===p.circuit&&state.target.peak<draft.targetNits)
      return 'The profile target exceeds the playing output peak.';
    if(p.state!=='presented'||!currentRef().native)return 'Wait for the confirmed playback target.';
    if(draft.advanced&&!c?.advanced)return 'Quick settings are unavailable on this circuit.';
    if(!dynamic?.available)return 'Native capabilities unavailable for the circuit.';
    return '';
  }
  function livePresented(){return !circuitPending()&&!presetPending()&&state.ok&&intentPresented(live,intentVersion)&&state.playback?.circuit===editCircuit&&equalId(live.receipt.generation,state.playback?.generation);}
  function renderLive(){
    if(!draft)return;
    renderCircuits();
    const active=editingContext(state,catalogue,circuitChoices);
    const other=active&&!equalId(active.id,row.id);
    const applied=other&&byId(active.id);
    $('editor-playback').hidden=Boolean(live||!other);
    $('edit-playing').hidden=!applied;
    if(applied)$('edit-playing').textContent=t('Edit')+' '+applied.name;
    const pending=presetPending()||toneBusy||circuitSwitching,why=admission(),present=livePresented(),adjusted=present&&live.receipt.adjusted,waiting=live&&!present;
    const held=holdingPicture(),shown=held?editingPicture.receipt:present?live.receipt:null;
    $('editor').classList.toggle('editing-picture',Boolean(toneBusy||held||receiptWait));
    $('editor').classList.toggle('editing-adjusted',Boolean(held&&shown.adjusted));
    const profileRoute=routes[draft.route];
    const activeRoute=presentedPlayback?.route;
    const mismatch=activeRoute&&profileRoute!==activeRoute&&!circuitPending();
    $('profile-route').textContent=profileRoute;
    const compatibility=$('profile-live-compatibility');
    const unavailable=!live&&Boolean(why);
    compatibility.hidden=!unavailable;
    $('profile-live-label').textContent=unavailable?t('Live Edit unavailable'):'';
    $('profile-live-detail').textContent=unavailable?(mismatch?t('Playback')+' '+activeRoute:t(why)):'';
    $('draft-badge').hidden=Boolean(live)||!isLegacy();
    $('draft-badge').textContent=t(live?'Live draft':'Read only');
    $('draft-badge').classList.toggle('good',Boolean(live));
    $('live-trigger').hidden=Boolean(live);
    $('activate-live').disabled=Boolean(live||liveBusy||saveBusy||openingEditor||selectedSlot||why||pending);
    $('activate-live').textContent=t('Live Edit');
    $('activate-live').title=t(why||'Start live edit');
    $('live-trigger').title=t(why);
    $('live-trigger').tabIndex=why?0:-1;
    $('live-trigger').setAttribute('aria-label',why?t('Live Edit unavailable')+'. '+t(why):t('Start live edit'));
    const restoreLabel=t(live?'Stop Live Edit':'Restore');
    if($('restore').lastChild.textContent!==restoreLabel)$('restore').lastChild.textContent=restoreLabel;
    $('restore').disabled=Boolean(liveBusy||saveBusy||openingEditor||(!live&&(selectedSlot||!dirty)));
    $('original').disabled=Boolean(!present||liveBusy||live.receipt.restoring||saveBusy);
    $('adjusted').disabled=$('original').disabled;
    $('original').classList.toggle('selected',Boolean(shown&&!shown.adjusted));$('adjusted').classList.toggle('selected',Boolean(shown?.adjusted));
    $('original').setAttribute('aria-pressed',String(Boolean(shown&&!shown.adjusted)));$('adjusted').setAttribute('aria-pressed',String(Boolean(shown?.adjusted)));
    $('adjusted').textContent=t('Adjusted');
    status('live-status',live?(waiting?(live.rejectedVersion===intentVersion?'Update refused · draft retained':'Pending · '+(live.receipt.reason||'Awaiting presentation')):adjusted?(selectedSlot?'Reference '+selectedSlot+' adjusted on TV':'Adjusted on TV'):'Original on TV'):'',Boolean(present));
    const canSave=!selectedSlot&&!isLegacy()&&!pending&&!saveBusy&&!liveBusy&&!openingEditor&&(!live||(adjusted&&!live.receipt.restoring));
    $('save-profile').disabled=profileChanged()||!canSave||!dirty&&!live;$('save-as').disabled=!canSave;
    $('export-json').disabled=Boolean(selectedSlot||pending);
    $('remove-profile').disabled=Boolean(profileChanged()||selectedSlot||live||liveBusy||saveBusy||openingEditor||pending);
    renderComparisons();
    analyzer?.syncSelection();
  }
  function setReceipt(r){
    if(!live)return;
    if(r.state==='refused'||r.state==='obsolete'||r.finished){
      const msg=r.finished?'Original restored. Browser draft is retained.':'Live Edit ended: '+(r.reason||r.state)+'. Browser draft retained.';
      live=null;notice(msg,!r.finished);waitCapture('Pending','Waiting for current playback picture');
    }else{
      live.receipt=r;
      live.seq=r.seq??live.seq;
      if(r.state==='presented')live.confirmed=true;
    }
    renderLive();
  }
  async function startLive(){
    if(page!=='editor'||document.hidden||selectedSlot||live||liveBusy||saveBusy||openingEditor||presetPending()||toneBusy||circuitSwitching||admission())throw Error(admission()||'Wait for the current profile operation.');
    const p=state.playback,version=intentVersion,context={id:row.id,circuit:editCircuit,serial:state.player?.serial};
    liveBusy=true;renderLive();waitCapture('Pending','Waiting for Live Edit');
    try{
      const r=await api('liveStart',{generation:p.generation,revision:p.revision,circuit:editCircuit,profile:copy(draft)});
      if(!r.token)throw Error('Native Live Edit token missing.');
      if(!equalId(context.serial,state.player?.serial))return;
      if(!canAttachLive(context,{page,id:row?.id,circuit:editCircuit,hidden:document.hidden})){
        try{await api('liveRestore',{token:r.token,seq:nextSequence(r.seq??'0')});}
        catch(e){notice('Live Edit could not be restored immediately; the native lease will expire.',true);}
        return;
      }
      live={token:r.token,seq:r.seq??'0',receipt:r,sentVersion:version,serial:context.serial};setReceipt(r);
    }finally{liveBusy=false;renderLive();if(live&&live.sentVersion!==intentVersion&&live.rejectedVersion!==intentVersion)queueUpdate();}
  }
  bind('activate-live',startLive);
  function queueUpdate(){clearTimeout(liveTimer);liveTimer=setTimeout(sendUpdate,110);}
  async function livePlaybackChanged(token,error){
    if(!['stale-token','stale-selection','no-active-circuit','native-owner-changed'].includes(error.message))return false;
    await refreshState();
    return stateBusy||live?.token!==token;
  }
  async function sendUpdate(){
    if(document.hidden||page!=='editor'||circuitPending()||!live||liveBusy||saveBusy||live.receipt.restoring||live.sentVersion===intentVersion||live.rejectedVersion===intentVersion)return;
    if(selectedSlot&&!referenceReady(selectedSlot-1)){invalidateReference(selectedSlot-1,'Reference levels unavailable.');return;}
    if(live.waitForTarget&&!currentRef().native)return;
    live.waitForTarget=false;
    const token=live.token,version=intentVersion,seq=nextSequence(live.seq),profile=copy(selectedProfile());
    liveBusy=true;renderLive();
    try{
      const r=await api('liveUpdate',{token,seq,profile});
      if(live?.token===token){live.sentVersion=version;setReceipt(r);}
    }catch(e){
      if(live?.token!==token||await livePlaybackChanged(token,e)||version!==intentVersion)return;
      notice('Update refused: '+e.message+'. Browser draft retained.',true);
      live.rejectedVersion=version;clearCapture('Unavailable','Live update refused');
    }
    finally{liveBusy=false;renderLive();if(live&&live.sentVersion!==intentVersion&&live.rejectedVersion!==intentVersion)queueUpdate();}
  }
  async function heartbeat(){
    if(!live||liveBusy||saveBusy||circuitSwitching||document.hidden||page!=='editor')return;
    const token=live.token;liveBusy=true;
    receiptWait=api('liveReceipt',{token});
    try{const r=await receiptWait;if(live?.token===token)setReceipt(r);}
    catch(e){
      if(ownerBusy(e)||live?.token!==token||await livePlaybackChanged(token,e))return;
      live=null;notice('Live Edit connection lost. Browser draft retained; Kodi restores expired sessions.',true);
      clearCapture('Unavailable','Live receipt unavailable');
    }
    finally{receiptWait=null;liveBusy=false;renderLive();if(live&&live.sentVersion!==intentVersion&&live.rejectedVersion!==intentVersion)queueUpdate();}
  }
  async function compare(adjusted){
    if(!livePresented())return;
    const token=live.token,version=intentVersion,generation=live.receipt.generation;
    // A presence poll must not consume a visible user action. Wait for its
    // receipt before allocating the next sequence; never affect a new session.
    if(receiptWait){renderLive();try{await receiptWait;}catch{}}
    if(document.hidden||page!=='editor'||live?.token!==token||version!==intentVersion||!equalId(generation,state.playback?.generation)||!livePresented())
      throw Error('Playback changed; comparison was not applied.');
    if(liveBusy)throw Error('Wait for the current Live Edit request.');
    liveBusy=true;live.receipt.state='pending';renderLive();waitCapture('Pending','Waiting for comparison');
    try{const r=await api('liveCompare',{token,seq:nextSequence(live.seq),adjusted});if(live?.token===token)setReceipt(r);}
    finally{liveBusy=false;renderLive();if(live&&live.sentVersion!==intentVersion&&live.rejectedVersion!==intentVersion)queueUpdate();}
  }
  bind('original',()=>compare(false));bind('adjusted',()=>compare(true));
  async function restoreLive(){
    if(!live)return;
    const token=live.token;
    if(receiptWait){renderLive();try{await receiptWait;}catch{}}
    if(live?.token!==token)return;
    if(liveBusy)throw Error('Wait for the current Live Edit request.');
    clearTimeout(liveTimer);liveBusy=true;live.receipt.state='pending';renderLive();waitCapture('Pending','Waiting for original picture');
    try{const r=await api('liveRestore',{token,seq:nextSequence(live.seq)});if(live?.token===token)setReceipt(r);return r;}
    finally{liveBusy=false;renderLive();}
  }
  bind('restore',()=>{if(live)return restoreLive();dialog('Discard browser draft?','<p>Return to the saved profile. Kodi playback will not change.</p>','Discard',()=>{draft=copy(baseline);toneFeedback='';markDirty();renderComparisonOptions();renderEditor();});});
  async function saveProfile(asNew,name){
    if(selectedSlot)throw Error('Return to Editable before saving.');
    if(saveBusy||liveBusy||openingEditor||presetPending()||toneBusy||circuitSwitching||page!=='editor')throw Error('Wait for the current profile operation.');
    if(live&&(!livePresented()||liveBusy||!live.receipt.adjusted))throw Error('Wait for the adjusted draft to be presented.');
    if(!live&&!asNew&&equalId(row.id,state.playback?.effectiveId))throw Error('This profile is active. Save as new or start Live Edit to save the presented draft.');
    if(isLegacy())throw Error('Use Kodi to edit a legacy profile.');
    const version=draftVersion,profile=copy(draft);
    if(asNew)profile.name=name;
    saveBusy=true;renderLive();
    try{
      let result;
      if(live){
        const args={token:live.token,seq:live.seq};
        if(asNew)args.name=name;else Object.assign(args,{id:row.id,profileRevision:row.revision});
        result=await api('liveSave',args);live=null;
        notice(result.applyState==='pending'?'Saved · waiting for native presentation':'Saved, not applied');
        if(result.applyState==='pending')pollSaved(result.generation,result.revision);
      }else{
        result=await api(asNew?'create':'update',asNew?{profile}:{id:row.id,profileRevision:row.revision,profile});
        notice('Profile saved. Playback assignments are unchanged.');
      }
      if(!result.profile)throw Error('Save response did not include a profile. Reload the library to verify storage.');
      row=result.profile;baseline=portable(row).profile;
      rememberProfile();
      if(version===draftVersion){draft=copy(baseline);dirty=false;}else dirty=true;
      await refreshCatalogue();renderEditor();queuePreview();
    }finally{saveBusy=false;renderLive();}
  }
  async function pollSaved(generation,revision){
    for(let i=0;i<12;i++){
      await new Promise(resolve=>setTimeout(resolve,750));
      if(document.hidden){notice('Profile saved. Presentation not verified.');return;}
      try{
        const r=await api('receipt',{generation,revision});
        if(r.state==='presented'){notice('Profile saved and presented. Playback assignments are unchanged.');return;}
        if(['refused','obsolete','unavailable'].includes(r.state)){notice('Saved, not applied: '+(r.reason||r.state),true);return;}
      }catch(e){notice('Profile saved. Presentation not verified: '+e.message,true);return;}
    }
    notice('Profile saved. Presentation still pending.');
  }
  function saveAs(){
    dialog('Save as new',nameInput(draft.name+' copy')+'<p class="muted">Create an independent profile without changing default assignments.</p>','Save as new',()=>saveProfile(true,nameValue()));
  }
  bind('save-as',saveAs);
  bind('save-profile',()=>{
    if(!live&&equalId(row.id,state.playback?.effectiveId)){saveAs();return;}
    return saveProfile(false);
  });
  let fullFrame=true,frameCrop=null;
  const picture=$('picture'),viewport=$('video-viewport');
  let videoFrame=$('video-frame'),captureSerial=null,captureFresh=false,captureEpoch=0;
  let sampleCanvas;
  function displayFrameCrop(){
    const w=videoFrame.naturalWidth,h=videoFrame.naturalHeight;
    if(!w||!h)return;
    const c=fullFrame?0:frameCrop?.crop||0,active=h-2*c;
    picture.parentElement.style.setProperty('--frame-ratio',String(w/active));
    picture.style.setProperty('--frame-top',(-100*c/active)+'%');
    analyzer?.refreshMask();
  }
  function readFrameCrop(){
    if(!captureFrame||videoFrame.src!==captureFrame.image||videoFrame.hidden)return;
    const w=videoFrame.naturalWidth,h=videoFrame.naturalHeight;
    if(!w||!h)return;
    const key=[captureFrame.generation,captureFrame.stream,w,h].join(':');
    try {
      sampleCanvas??=document.createElement('canvas');
      if(sampleCanvas.width!==w||sampleCanvas.height!==h){sampleCanvas.width=w;sampleCanvas.height=h;}
      const ctx=sampleCanvas.getContext('2d',{willReadFrequently:true});
      ctx.drawImage(videoFrame,0,0);
      frameCrop=stableLetterbox(frameCrop,key,letterboxCrop(ctx.getImageData(0,0,w,h).data,w,h));
    }catch{frameCrop={key,crop:0,pending:null};}
    displayFrameCrop();
    viewport.hidden=false;
    if(page==='editor'&&tab==='tone')renderGraph();
  }
  function setFrameFit(full){
    fullFrame=full;
    $('frame-fit').setAttribute('aria-pressed',String(fullFrame));
    $('frame-crop').setAttribute('aria-pressed',String(!fullFrame));
    displayFrameCrop();
  }
  bind('frame-fit',()=>setFrameFit(true));bind('frame-crop',()=>setFrameFit(false));
  // Keep the measurements attached to the JPEG still on screen during an edit.
  // Never use this receipt to accept a new capture, freeze a frame or save a draft.
  let editingPicture=null,editingTimer=0;
  function releaseEditedPicture(){
    clearTimeout(editingTimer);
    editingPicture=null;
  }
  function holdingPicture(){
    const held=editingPicture,player=state.player,p=state.playback;
    return held && live===held.session && page==='editor' && state.ok && player?.playing &&
      held.version===intentVersion && !selectedSlot && !circuitPending() && !live.receipt.restoring &&
      live.rejectedVersion!==intentVersion && equalId(captureSerial,player.serial) &&
      p?.circuit===editCircuit && equalId(p.generation,held.receipt.generation) &&
      (p.stream==null||equalId(p.stream,held.receipt.stream)) && captureMatches(captureFrame,held.receipt);
  }
  function displayedReceipt(){
    return holdingPicture()?editingPicture.receipt:expectedFrame();
  }
  function holdEditedPicture(){
    const receipt=displayedReceipt();
    if(selectedSlot||!receipt?.adjusted||!captureFresh||!captureMatches(captureFrame,receipt))return;
    releaseEditedPicture();
    ++captureEpoch;
    $('editor').classList.add('editing-picture');
    editingPicture={session:live,version:intentVersion+1,receipt:{...receipt}};
    editingTimer=setTimeout(()=>{
      const current=holdingPicture();
      releaseEditedPicture();
      if(!current)return;
      waitCapture('Updating','Waiting for the revised picture');
      renderLive();
    },1800);
  }
  function clearCapture(label,reason){
    releaseEditedPicture();
    if(!captureFrame&&viewport.hidden&&$('capture-placeholder').textContent===reason)return;
    captureEpoch++;captureSerial=null;captureFresh=false;viewport.hidden=true;
    captureFrame=null;$('video-frame').hidden=true;$('video-frame').removeAttribute('src');
    $('capture-placeholder').hidden=false;$('capture-placeholder').textContent=reason;$('frame-badge').hidden=true;
    $('capture-status').hidden=false;
    status('capture-status',label);
    $('capture-status').title=reason;
    if(page==='editor'&&tab==='tone')renderGraph();
    analyzer?.refreshMask();
  }
  function waitCapture(label,reason){
    if(holdingPicture())return;
    releaseEditedPicture();
    if(!captureFrame||!equalId(captureSerial,state.player?.serial)){clearCapture(label,reason);return;}
    if(captureFresh){captureFresh=false;captureEpoch++;if(tab==='tone')renderGraph();}
    $('frame-badge').hidden=true;
    $('capture-status').hidden=false;
    status('capture-status',label);
    $('capture-status').title=reason;
  }
  function expectedFrame(){
    if(circuitPending())return null;
    const receipt=state.observation??state.playback;
    if(studioSignalOnly(state.videoInfo?.input,receipt))return null;
    if(live)return livePresented()?live.receipt:null;
    return receipt;
  }
  function analyzerSelection(){
    const receipt=expectedFrame();
    const profile=selectedSlot?references[selectedSlot-1]:row;
    const matchesSaved=equalId(profile?.id,receipt?.effectiveId??receipt?.profileId) &&
      equalId(profile?.revision,receipt?.effectiveProfileRevision??receipt?.profileRevision) &&
      (selectedSlot!==0||!dirty);
    const matches=state.player?.playing && receipt?.state==='presented' && (live||matchesSaved)
      ? result=>presentedContextMatches(result,receipt) : null;
    const reason=!state.player?.playing?'Nothing playing':
      studioSignalOnly(state.videoInfo?.input,receipt)?t('Unavailable'):
      receipt?.state!=='presented'?'Waiting for a presented picture':
      !matches?(selectedSlot?'Return to Editable to start Live Edit.':'Start live edit'):
      live&&!receipt.adjusted?'Original on TV':'';
    const key=[state.player?.serial,intentVersion,receipt?.generation,receipt?.stream,receipt?.revision,
      receipt?.effectiveId??receipt?.profileId,receipt?.effectiveProfileRevision??receipt?.profileRevision,
      receipt?.adjusted,Boolean(matches),reason].join(':');
    const hold=Boolean(holdingPicture());
    const session=hold?editingPicture.receipt:matches&&receipt.adjusted?receipt:null;
    const owner=live&&!selectedSlot&&session?[live.token,state.player.serial,editCircuit,
      session.generation,session.stream,profile?.id].join(':'):'';
    return {key,matches,reason,owner,hold};
  }
  function signalOnly(){
    if(!studioSignalOnly(state.videoInfo?.input,state.observation??state.playback))return false;
    clearCapture('Unavailable','Onscreen · '+t('Unavailable'));
    return true;
  }
  function verifyFrame(){
    if(signalOnly())return;
    if(captureFrame&&!equalId(captureSerial,state.player?.serial))
      clearCapture('Pending','Waiting for the new title');
    else if(captureFrame&&!captureMatches(captureFrame,expectedFrame()))
      waitCapture('Updating','Waiting for the current playback picture');
  }
  async function capture(){
    if(analyzer?.holdsPreview())return;
    const fast = testPreviewPipeline && captureFrame?.gpuPreview && state.playback?.circuit==='dv-dv-master';
    if(capturePending>=(fast?2:1)||document.hidden||page!=='editor'||circuitPending()||!state.player?.playing||signalOnly())return;
    const expected=expectedFrame();
    if(!expected||expected.state!=='presented'){waitCapture('Pending','Waiting for a presented picture');return;}
    ++capturePending;
    const serial=state.player.serial,epoch=captureEpoch;
    const current=()=>page==='editor'&&!analyzer?.holdsPreview()&&!document.hidden&&equalId(serial,state.player?.serial)&&epoch===captureEpoch;
    try{
      let f=await api('capture',{framePeak:tab==='tone', ...(fast ? {fastPreview:true} : {})});
      if(!current())return;
      if(!captureMatches(f,expectedFrame())||!/^data:image\/jpeg;base64,/.test(f.image)){
        waitCapture('Updating','Waiting for the current presented picture');return;
      }
      if(fast&&captureFrame?.gpuPreview&&captureMatches(captureFrame,expectedFrame())&&
          BigInt(f.picture)<=BigInt(captureFrame.picture))return;
      const previousDynamic=captureFresh?captureFrame?.dynamicPeakNits:undefined;
      const receipt=live?expectedFrame():state.observation??expectedFrame();
      if(state.player.paused&&holdingPicture()&&captureFrame.sceneBase===draft.advanced?.baseCurve)
        f.dynamicPeakNits=pausedScene(f,captureFrame,receipt);
      f.sceneBase=draft.advanced?.baseCurve;
      const holdImage=state.player.paused&&captureFresh&&!videoFrame.hidden&&
        matchesPausedReceipt(captureFrame,receipt)&&matchesPausedReceipt(f,receipt)&&
        equalId(captureFrame.picture,f.picture);
      if(holdImage){
        f=retainPausedFrameMetrics(f,captureFrame,receipt);
        f={...f,image:captureFrame.image};
      }else{
        const decoded=new Image();
        decoded.src=f.image;
        await decoded.decode();
        if(!current()||!captureMatches(f,expectedFrame()))return;
        decoded.id='video-frame';decoded.alt=videoFrame.alt;
        videoFrame.replaceWith(decoded);videoFrame=decoded;
      }
      const edited=Boolean(editingPicture);
      releaseEditedPicture();
      captureFrame=f;captureSerial=serial;captureFresh=true;
      $('capture-placeholder').hidden=true;
      $('frame-badge').hidden=!live;$('frame-badge').textContent=live?.receipt.adjusted?'ADJUSTED ON TV':'ORIGINAL ON TV';
      $('capture-status').hidden=true;
      if(edited)renderLive();
      if(!holdImage)readFrameCrop();
      else if(tab==='tone')renderGraph();
      const latestDynamic=f.dynamicPeakNits;
      if(isDynamicBase(draft?.advanced?.baseCurve)&&
          JSON.stringify(previousDynamic)!==JSON.stringify(latestDynamic)){
        queuePreview();
        if((previousDynamic?.[0]<0)!==(latestDynamic?.[0]<0))renderOutput();
      }
    }catch(e){
      const pausedPicture=state.player?.paused&&captureFresh&&
        !circuitPending()&&matchesPausedReceipt(captureFrame,state.observation??expectedFrame());
      if(current()&&e.message!=='capture-busy'&&!(e.message==='capture-unavailable'&&pausedPicture))
        waitCapture('Updating',e.message);
    }
    finally{--capturePending;}
  }
  function clock(value){
    if(typeof value!=='number'||!Number.isFinite(value))return '—';
    const s=Math.max(0,Math.floor(value));return [Math.floor(s/3600),Math.floor(s/60)%60,s%60].map(v=>String(v).padStart(2,'0')).join(':');
  }
  function updatePlayer(){
    const p=state.player||{},enabled=p.playing&&!playerBusy&&!circuitSwitching&&!ownerRecovering;
    $('elapsed').textContent=clock(p.time);
    $('duration').textContent=Number.isFinite(p.duration)&&Number.isFinite(p.time)?'−'+clock(p.duration-p.time):'—';
    $('duration').title=clock(p.duration);
    const chapters=p.chapters||[],chapter=$('studio-chapter');
    $('studio-chapters').hidden=!chapters.length;
    const items=chapters.map((c,i)=>option(i,t('Chapter')+' '+(i+1)+' / '+chapters.length)).join('');
    if(chapter.dataset.options!==items){chapter.innerHTML=items;chapter.dataset.options=items;}
    const index=Math.max(0,chapters.findLastIndex(c=>c.time<=p.time+.05));
    if(document.activeElement!==chapter)chapter.value=String(index);
    chapter.disabled=!enabled||!p.canSeek||!chapters.length;
    $('studio-prev-chapter').disabled=chapter.disabled||index===0;
    $('studio-next-chapter').disabled=chapter.disabled||index===chapters.length-1;
    const timeline=$('timeline');
    if(!seekDragging&&document.activeElement!==timeline){timeline.max=p.duration||1;timeline.value=p.time||0;}
    paintRange(timeline);
    const stops=chapters.filter(c=>c.time>0&&c.time<p.duration).map(c=>{
      const x=100*c.time/p.duration+'%';
      return 'transparent calc('+x+' - 1px),var(--bg) calc('+x+' - 1px) calc('+x+' + 1px),transparent calc('+x+' + 1px)';
    });
    timeline.style.setProperty('--chapters',stops.length?'linear-gradient(to right,'+stops.join(',')+')':'none');
    timeline.disabled=!(enabled&&p.canSeek&&p.duration>0);
    all('[data-play]').forEach(b=>{b.disabled=!enabled||(b.dataset.play==='pause'?!p.canPause:['back','forward'].includes(b.dataset.play)?!p.canSeek:false);if(b.dataset.play==='pause'){const label=t(p.paused?'Play':'Pause');b.dataset.paused=String(Boolean(p.paused));b.setAttribute('aria-label',label);b.title=label;}});
    $('more-player').disabled=!enabled;
    if(!p.playing)clearCapture('Unavailable','No video playing in Kodi');
    if(page==='system'){
      const blocked=systemOpening||systemBusy||Boolean(p.playing||live||systemState.pending||systemState.restarting);
      $('system-restart').disabled=!restartAvailable||blocked;$('system-install').disabled=!systemAvailable||blocked;
      $('system-boot-once').disabled=!canBootOnce||blocked||bootBusy;
    }
  }
  async function playback(action,value,serial=state.player?.serial){
    if(ownerRecovering)throw Error('owner-busy');
    if(playerBusy||circuitSwitching||!state.player?.playing||serial==null)throw Error('No active playback.');
    const args={action,serial};if(value!==undefined)args.value=value;
    playerBusy=true;updatePlayer();
    if(action==='stop')clearCapture('Pending','Stopping playback');
    else if(['seek','relative'].includes(action))
      waitCapture('Updating','Waiting for new playback picture');
    try{
      const r=await api('playback',args);if(r.player)state.player=r.player;
      if(action==='stop'&&live){live=null;notice('Playback stopped. Browser draft retained.');renderLive();}
    }finally{playerBusy=false;updatePlayer();refreshState();}
  }
  function stopPlayer(){
    const serial=state.player?.serial;
    if(live||dirty){dialog('Stop playback?','<p>Playback will stop and Live Edit will end. Your unsaved browser draft is retained.</p>','Stop playback',()=>playback('stop',undefined,serial));return;}
    return playback('stop');
  }
  document.querySelector('.player-actions').addEventListener('click',handle(e=>{
    const k=e.target.closest('[data-play]')?.dataset.play;if(k==='pause')return playback(state.player?.paused?'play':'pause');
    if(k==='back'||k==='forward')return playback('relative',k==='back'?-10:10);
    if(k==='stop')return stopPlayer();
  }));
  function seekChapter(index){
    const target=state.player?.chapters?.[index];
    if(target&&state.player?.canSeek)return playback('seek',target.time);
  }
  bind('studio-chapter',e=>seekChapter(Number(e.target.value)),'change');
  for(const [id,delta] of [['studio-prev-chapter',-1],['studio-next-chapter',1]])
    bind(id,()=>seekChapter(Number($('studio-chapter').value)+delta));
  $('timeline').addEventListener('pointerdown',()=>seekDragging=true);
  $('timeline').addEventListener('pointerup',()=>seekDragging=false);
  $('timeline').addEventListener('pointercancel',()=>seekDragging=false);
  bind('timeline',e=>{seekDragging=false;return playback('seek',e.target.valueAsNumber);},'change');
  bind('more-player',()=>dialog('Playback controls','<div class="actions"><button id="more-stop">Stop</button></div>','Close',()=>{}));
  $('dialog-body').addEventListener('click',handle(e=>{
    if(e.target.id==='more-stop')return stopPlayer();
  }));
  bind('enabled',async e=>{
    const requested=e.target.checked;e.target.disabled=true;
    try{await api('bypass',{enabled:requested});}finally{await refreshState();}
  },'change');
  function playbackSettingsError(reason){
    return ({'owner-busy':ownerCommandRefused,'owner-timeout':ownerCommandRefused,
      'stale-value':'This preference changed in Kodi. Review the refreshed value and try again.',
      'stale-profile':'The Kodi profile changed. Settings have been refreshed.',
      'stale-profile-or-display':'The Kodi profile or display changed. Review the refreshed settings.',
      'stale-display':'The connected display changed. Review the refreshed settings.',
      'rollback-conflict':'A preference changed elsewhere while Kodi was saving. Review the refreshed values.',
      'dependency-not-met':'Unavailable with the current playback configuration.',
      'stop-playback-to-change-display':'Stop playback to change the video output.',
      'no-output-options':'No compatible output found.',
      'live-edit-active':'Restore the active Live Edit session before changing playback settings.',
      'playback-switch-pending':'Wait for the current playback switch to finish.',
      'active-lldv-use-kodi':'Stop playback before changing the LLDV format, or use Kodi.',
      'lldv-format-unavailable':'The selected format is not available on the current display.',
      'sdr-format-unavailable':'The selected SDR format and bit depth are unavailable in the current HDMI mode.',
      'gamut-unavailable':'The selected gamut is not available on the current display.',
      'save-failed':'Kodi could not save the preference. The previous value was restored.',
      'rollback-failed':'Kodi could not restore every value. Review the refreshed settings.',
      'setting-refused':'Kodi refused the setting. Review the current value.',
      'invalid-value':'Choose a supported value for this setting.'})[reason]||reason;
  }
  const settingsPage=()=>page==='display'||page==='playback-settings';
  const settingsRoot=()=>$(page==='display'?'output-settings':'settings-groups');
  function playbackSettingsStatus(message,good=false,failed=false){
    const id=page==='display'?'output-settings-status':'settings-status';
    status(id,message,good);$(id).classList.toggle('bad',failed);
  }
  const settingUnavailable=item=>(item.options||[]).filter(o=>o.enabled===false&&o.reason);
  const settingItem=id=>(playbackSettings?.groups||[]).flatMap(g=>g.items||[]).find(i=>i.id===id);
  let infoTrigger=null;
  const settingPopover=$('setting-info-popover');
  function closeSettingInfo(focus=false){
    const trigger=infoTrigger;infoTrigger=null;
    trigger?.setAttribute('aria-expanded','false');
    if(settingPopover.matches(':popover-open'))settingPopover.hidePopover();
    if(focus&&trigger?.isConnected)trigger.focus();
  }
  const localizedSetting=item=>({...item,label:nativeText(item.labelId,item.label),help:nativeText(item.helpId,item.help),
    options:item.options?.map(o=>({...o,label:nativeText(o.labelId,o.label)}))});
  function openSettingInfo(trigger){
    const stored=settingItem(trigger.dataset.settingInfo);if(!stored)return;
    const item=localizedSetting(stored);
    const notes=[...new Set([settingHelp(item),item.applicability,item.reason&&playbackSettingsError(item.reason)].filter(Boolean).map(t))];
    showSettingInfo(trigger,t(playbackSettingLabel(item)),notes,settingUnavailable(item));
  }
  function showSettingInfo(trigger,title,notes,unavailable=[]){
    if(settingPopover.matches(':popover-open')){const same=infoTrigger===trigger;closeSettingInfo();if(same)return;}
    infoTrigger=trigger;
    $('setting-info-title').textContent=title;
    $('setting-info-body').innerHTML=notes.map(n=>'<p>'+esc(n)+'</p>').join('')+(unavailable.length?'<ul>'+unavailable.map(o=>'<li><strong>'+esc(o.label)+'</strong> — '+esc(playbackSettingsError(o.reason))+'</li>').join('')+'</ul>':'');
    const anchor=trigger.getBoundingClientRect(),zoom=studioZoom();
    settingPopover.style.left='12px';settingPopover.style.top='12px';settingPopover.showPopover();
    const below=anchor.bottom/zoom+8,above=anchor.top/zoom-settingPopover.offsetHeight-8;
    settingPopover.style.left=Math.max(12,Math.min(anchor.left/zoom,innerWidth/zoom-settingPopover.offsetWidth-12))+'px';
    settingPopover.style.top=Math.max(12,below+settingPopover.offsetHeight<=innerHeight/zoom-12?below:above)+'px';
    trigger.setAttribute('aria-expanded','true');
  }
  settingPopover.addEventListener('toggle',e=>{if(e.newState==='closed'&&!settingPopover.matches(':popover-open')){infoTrigger?.setAttribute('aria-expanded','false');infoTrigger=null;}});
  bind('setting-info-close',()=>closeSettingInfo(true));
  window.addEventListener('resize',()=>closeSettingInfo());
  window.addEventListener('scroll',()=>closeSettingInfo(),{passive:true});
  for(const id of ['settings-groups','output-settings']){
    $(id).addEventListener('click',handle(e=>{const trigger=e.target.closest('[data-setting-info]');if(trigger)openSettingInfo(trigger);}));
    $(id).addEventListener('change',handle(e=>{if(e.target.matches('[data-setting]'))return applyPlaybackSetting(e.target);}));
  }
  const same=(a,b)=>JSON.stringify(a)===JSON.stringify(b);
  function control(item){
    const attr=' data-setting="'+esc(item.id)+'" id="setting-'+esc(item.id)+'"'+(item.enabled===false||settingsWriting?' disabled':'');
    if(item.kind==='boolean')return '<input type="checkbox" class="switch"'+attr+(item.value?' checked':'')+'>';
    if(item.kind==='path')return '<input type="text"'+attr+' value="'+esc(item.value??'')+'" maxlength="4096" spellcheck="false" autocomplete="off">';
    if(item.kind==='choice'){
      const current=item.displayValue??item.value;
      return '<select'+attr+'>'+(!item.options?.some(o=>same(o.value,current))?option('',t('Unavailable'),true,true):'')+(item.options||[]).map((o,i)=>option(i,t(o.label)+(o.experimental?' · '+t('Experimental'):o.forced?' · '+t('Forced'):''),same(o.value,current),o.enabled===false)).join('')+'</select>';
    }
    if(item.kind==='number')return '<input type="number"'+attr+' value="'+esc(item.value??'')+'"'+['minimum','maximum','step'].map((k,i)=>Number.isFinite(item[k])?' '+['min','max','step'][i]+'="'+esc(item[k])+'"':'').join('')+'>';
    return '<span class="muted">'+esc(t('Unavailable'))+'</span>';
  }
  function settingRow(item){
    const defaultLabel=playbackDefaultLabel(item),label=t(playbackSettingLabel(item));
    const note=item.id==='videoplayer.adjustrefreshrate'?t('Applies to the next video'):
      item.id==='audiooutput.channels'?t('For decoded audio'):'';
    const selected=item.options?.find(o=>same(o.value,item.displayValue??item.value)),key=selected&&Object.hasOwn(selected,'circuit')?selected.circuit:(item.family&&state.defaults?.[item.family]);
    const profileName=assignedProfileLabel(catalogue,key,t);
    const assignment=item.family?'<div class="profile-assignment"><span>'+esc(key?t('Default')+': '+profileName:profileName)+'</span></div>':'';
    const reason=selected?.enabled===false&&selected.reason||(!['live-edit-active','playback-switch-pending'].includes(item.reason)?item.reason:'');
    const info='<button type="button" class="setting-info-trigger'+(reason?' is-unavailable':'')+'" data-setting-info="'+esc(item.id)+'" aria-label="Information about '+esc(label)+(reason?'. Unavailable: '+esc(playbackSettingsError(reason)):'')+'"'+(reason?' title="'+esc(playbackSettingsError(reason))+'"':'')+' aria-haspopup="dialog" aria-controls="setting-info-popover" aria-expanded="false"><span aria-hidden="true">i</span></button>';
    return '<div class="setting-row"'+(item.family?' data-family="'+esc(item.family)+'"':'')+'><div><div class="setting-title"><label for="setting-'+esc(item.id)+'"><strong>'+esc(label)+'</strong></label>'+info+'</div>'+(note?'<small>'+esc(note)+'</small>':defaultLabel&&!item.family?'<small class="setting-scope">'+esc(t('Default'))+': '+esc(t(defaultLabel))+'</small>':'')+'</div><div class="setting-control'+(reason?' is-unavailable':'')+'">'+control(item)+'</div>'+assignment+'</div>';
  }
  function renderPlaybackSettings(){
    if(!playbackSettings)return;
    if(page==='display'){renderOutputSettings();return;}
    if(page!=='playback-settings')return;
    closeSettingInfo();
    const root=$('settings-groups'),open=new Set([...root.querySelectorAll('details[data-group][open]')].map(d=>d.dataset.group));
    const formatsOpen=Boolean(root.querySelector('#passthrough-formats[open]'));
    const first=!root.children.length;
    function outputs(items) {
      const codecIds=new Set(['audiooutput.ac3passthrough','audiooutput.eac3passthrough',
        'audiooutput.dtspassthrough','audiooutput.truehdpassthrough','audiooutput.dtshdpassthrough']);
      const video=items.filter(item=>!item.id.startsWith('audiooutput.'));
      const audio=items.filter(item=>item.id.startsWith('audiooutput.')&&!codecIds.has(item.id));
      const codecs=items.filter(item=>codecIds.has(item.id));
      const allow=items.find(item=>item.id==='audiooutput.passthrough');
      const heading=label=>'<h3 class="output-settings-heading">'+esc(t(label))+'</h3>';
      const configured=codecs.filter(item=>item.value===true).length;
      return '<div class="output-settings">'+(video.length?heading('Video')+video.map(settingRow).join(''):'')+
        (audio.length?heading('Audio')+audio.map(settingRow).join(''):'')+
        (allow?.value&&codecs.length?'<details id="passthrough-formats"'+(formatsOpen?' open':'')+'><summary><span>'+
          esc(t('Passthrough formats'))+'</span><span class="muted">'+esc(t('{count} enabled').replace('{count}',num(configured)))+
          '</span></summary>'+codecs.map(settingRow).join('')+'</details>':'')+
        '<section id="current-output" class="current-output" hidden><h3>'+esc(t('Current output'))+'</h3>'+
          '<div><span>'+esc(t('Video'))+'</span><strong id="current-output-video"></strong></div>'+
          '<div><span>'+esc(t('Audio'))+'</span><strong id="current-output-audio"></strong></div></section></div>';
    }
    const columns=[[],[]];
    const groups=playbackSettings.groups||[];
    for(const key of ['defaults','dolby','targets','upscaling','outputs','video','general']){
      const g=groups.find(group=>group.key===key);
      if(!g)continue;
      const items=(g.items||[]).filter(i=>i.visible!==false).map(localizedSetting);
      if(!items.length)continue;
      const column=['outputs','video','general'].includes(key)?1:0;
      const expanded=first?['dolby','defaults','outputs'].includes(key):open.has(key);
      const content=key==='outputs'?outputs(items):items.map(settingRow).join('');
      columns[column].push('<details class="panel settings-group" data-group="'+esc(key)+'"'+(expanded?' open':'')+
        '><summary>'+esc(t(g.label))+'</summary>'+(key==='defaults'?'<p class="muted settings-group-note">'+
        esc(t('Default circuits apply to the next playback. Assign profiles in Circuit Profiles.'))+
        '</p><div class="setting-columns">'+['Source','Default circuit','Processing profile'].map(label=>'<span>'+
        esc(t(label))+'</span>').join('')+'</div>':'')+content+'</details>');
    }
    const stacks=columns.filter(column=>column.length).map(column=>'<div class="settings-stack">'+column.join('')+'</div>');
    root.innerHTML=stacks.join('')||'<div class="panel"><p class="muted">No playback settings are available.</p></div>';
    renderCurrentOutput();
  }
  function renderCurrentOutput(){
    const root=$('current-output');
    if(!root)return;
    const values=studioOutputSummary(state,t,languageTag);
    root.hidden=!state.player?.playing;
    for(const key of ['video','audio']){
      const node=$('current-output-'+key);
      const value=values[key]||t('Unavailable');
      if(node.textContent!==value)node.textContent=value;
      node.classList.toggle('muted',!values[key]);
    }
  }
  async function loadPlaybackSettings(force=false){
    if(!settingsPage()||settingsReading||settingsWriting||document.hidden||ownerRecovering||(!force&&((!playbackSettings?.guiOutput?.preview&&settingsRoot().contains(document.activeElement))||settingPopover.matches(':popover-open'))))return;
    settingsReading=true;
    try{const next=await api('settingsRead');if(!settingsPage()||settingsWriting||(!force&&((!playbackSettings?.guiOutput?.preview&&settingsRoot().contains(document.activeElement))||settingPopover.matches(':popover-open'))))return;const recovered=!playbackSettings,changed=JSON.stringify(playbackSettings)!==JSON.stringify(next);playbackSettings=next;if(changed||force)renderPlaybackSettings();if(force||recovered)playbackSettingsStatus('Preferences synchronized with Kodi',true);}
    catch(e){if(settingsPage()&&!ownerBusy(e)){playbackSettingsStatus(playbackSettingsError(e.message),false,true);playbackSettings=null;settingsRoot().querySelectorAll('[data-setting]').forEach(e=>e.disabled=true);}}
    finally{settingsReading=false;}
  }
  async function applyPlaybackSetting(element){
    if(!playbackSettings||settingsWriting)return;
    const snapshot=playbackSettings,item=(snapshot.groups||[]).flatMap(g=>g.items||[]).find(i=>i.id===element.dataset.setting);
    if(!item||item.enabled===false)return;
    let value;
    try{value=playbackSettingValue(item,item.kind==='boolean'?element.checked:element.value);}
    catch(e){renderPlaybackSettings();playbackSettingsStatus(playbackSettingsError(e.message),false,true);return;}
    if(JSON.stringify(value)===JSON.stringify(item.value))return;
    if(item.scope==='transport'){
      renderPlaybackSettings();
      const selected=item.options?.find(o=>JSON.stringify(o.value)===JSON.stringify(value));
      const warningText=selected?.forced?'This format uses the experimental forced transport. Verify your display accepts it.':
        selected?.experimental?'This HDMI format is experimental. Verify your display accepts it.':'';
      const warning=warningText?'<p class="muted">'+esc(t(warningText))+'</p>':'';
      dialog('Change HDMI format?','<p>Save '+esc(selected?.label||item.label)+' for the next playback.</p>'+warning,'Apply',()=>savePlaybackSetting(snapshot,item,value));
      return;
    }
    await savePlaybackSetting(snapshot,item,value);
  }
  async function savePlaybackSetting(snapshot,item,value){
    if(settingsWriting||!settingsPage())return;
    try{
      settingsWriting=true;settingsRoot().querySelectorAll('[data-setting]').forEach(e=>e.disabled=true);
      playbackSettingsStatus(item.scope==='display'?'Confirm the display change in Kodi.':'Saving in Kodi…');
      const next=await api('settingsApply',{id:item.id,value,expected:item.value,context:snapshot.context});
      playbackSettings=next;playbackSettingsStatus(next.result==='next-playback'?'Saved · next playback':'Saved in Kodi',true);
      await refreshState();if(item.family||item.id==='dvbridge.outputtransport')await refreshCatalogue();
    }catch(e){playbackSettingsStatus(playbackSettingsError(e.message),false,!ownerBusy(e));}
    finally{settingsWriting=false;renderPlaybackSettings();await loadPlaybackSettings();}
  }
  bind('refresh-settings',async()=>{await loadPlaybackSettings(true);await refreshCatalogue();});
  bind('display-target',()=>{
    const snapshot=playbackSettings,row=snapshot?.displayTarget;
    if(!row)return;
    if(!row.enabled){playbackSettingsStatus(playbackSettingsError(row.reason));return;}
    const [peak,black,gamut,manual]=row.value||['',0,2,false];
    const labels=['BT.709','P3-D65','BT.2020'];
    const heading=nativeText(43877,'TV profile');
    const number=(id,label,value,min,max,step)=>field(esc(label),id,
      '<input id="'+id+'" type="number" min="'+min+'" max="'+max+'" step="'+step+'" value="'+esc(value)+'" required>');
    async function apply(value){
      try {
        settingsWriting=true;
        playbackSettings=await api('settingsApply',{id:row.id,value,expected:row.value,context:snapshot.context});
        playbackSettingsStatus('Saved in Kodi',true);
        renderOutputSettings();
      } catch(e) { throw Error(t(playbackSettingsError(e.message))); }
      finally { settingsWriting=false; }
    }
    dialog(heading,'<p class="muted">'+esc(nativeText(43879,'Shared by HDR10 LLDV Reference, Adaptive and CM4. LLDV uses the display EDID by default.'))+'</p>'+
      number('display-target-peak',nativeText(43880,'Peak luminance (nits)'),peak,1,10000,'any')+
      number('display-target-black',nativeText(43881,'Black level (nits)'),black,0,.5,'any')+
      field(esc(nativeText(43882,'Target gamut')),'display-target-gamut','<select id="display-target-gamut">'+labels.map((label,i)=>
        '<option value="'+(i+1)+'"'+(gamut===i+1?' selected':'')+'>'+label+'</option>').join('')+'</select>')+
      field(esc(nativeText(43922,'LLDV target')),'display-target-lldv','<select id="display-target-lldv">'+
        '<option value="edid"'+(!manual?' selected':'')+'>'+esc(nativeText(43923,'Display EDID'))+'</option>'+
        '<option value="manual"'+(manual?' selected':'')+'>'+esc(nativeText(43877,'TV profile'))+'</option></select>')+
      (row.value?'<button id="clear-display-target" class="danger" type="button">'+esc(t('Remove'))+'</button>':''),t('Save'),async()=>{
        const peakInput=$('display-target-peak'),blackInput=$('display-target-black');
        const manual=$('display-target-lldv').value==='manual';
        peakInput.setCustomValidity(manual&&peakInput.valueAsNumber<50?nativeText(43924,'Manual LLDV target requires at least 50 nits.'):'');
        if(!peakInput.reportValidity()||!blackInput.reportValidity())return true;
        await apply([peakInput.valueAsNumber,blackInput.valueAsNumber,Number($('display-target-gamut').value),manual]);
      });
    if(row.value)bind('clear-display-target',()=>dialog(heading,
      '<p>'+esc(nativeText(43925,'Remove the saved TV profile?'))+'</p>',t('Remove'),()=>apply(null)));
  });
  const guiOutputErrors={
    'gui-output-display-unavailable':'The display connection or refresh rate is changing.',
    'gui-output-hdr-disabled':'HDR output is disabled in Kodi.',
    'gui-output-partial-redraw':'This output requires full-screen GUI redraws.',
    'gui-output-hdr10-unsupported':'HDR10 is unavailable on this display or video output.',
    'gui-output-tv-led-unsupported':'Dolby Vision TV-Led is unavailable at the current display timing.',
    'gui-output-lldv-timing':'Dolby Vision LLDV is unavailable at the current refresh rate.',
    'gui-output-lldv-unsupported':'No native Dolby Vision LLDV format is available on this display and output.',
    'gui-output-preview-busy':'The output preview is unavailable or has expired.',
    'gui-output-unavailable':'This output is unavailable.'
  };
  async function applyGuiOutput(id,value,expected){
    if(settingsWriting||!playbackSettings)return;
    try{
      settingsWriting=true;
      playbackSettings=await api('settingsApply',{id,value,expected,context:playbackSettings.context});
      renderOutputSettings();
    }catch(error){
      playbackSettingsStatus(guiOutputErrors[error.message]||playbackSettingsError(error.message),false,true);
    }finally{
      settingsWriting=false;
      await loadPlaybackSettings();
    }
  }
  function renderGuiOutput(snapshot){
    if(!snapshot)return '';
    const p=snapshot.preview,playing=!!state.player?.playing;
    const fallback=!playing&&!p&&snapshot.format!==snapshot.effective;
    const outputLabel=o=>o.value===4?nativeText(43921,o.label):t(o.label);
    const options=snapshot.options.map(o=>'<option value="'+o.value+'"'+
      ((p?.format??snapshot.format)===o.value?' selected':'')+(o.enabled?'':' disabled')+'>'+
      esc(outputLabel(o)+(o.reason?' · '+t(o.reason):''))+'</option>').join('');
    const locked=playing||!!p;
    const white=snapshot.whiteAdjustable?'<div class="setting-row"><label for="gui-white"><strong>'+
      esc(t(snapshot.whiteLabel))+'</strong></label><div class="setting-control"><input id="gui-white" type="number"'+
      ' min="80" max="150" step="1" value="'+(p?.white??snapshot.white)+'"'+(locked?' disabled':'')+'></div></div>':'';
    const note=p?.presented?'<span>'+esc(t('Can you see the Kodi menu? The previous output returns automatically if you do not confirm.'))+'</span>'+
      '<div class="gui-output-confirm"><button id="gui-keep" type="button">'+esc(t('Keep output'))+'</button> '+
      '<button id="gui-restore" type="button">'+esc(t('Restore previous output'))+'</button></div>':
      p?esc(t('Waiting for the display…')):fallback?esc(t('Active menu output')+' · '+
        outputLabel(snapshot.options.find(o=>o.value===snapshot.effective)||{label:'SDR'})):'';
    return '<div class="setting-row"><label for="gui-output"><strong>'+esc(nativeText(43900,snapshot.label))+
      '</strong><small>'+esc(t('Applies while Kodi is idle. Playback uses its own output.'))+'</small></label>'+
      '<div class="setting-control"><select id="gui-output"'+(locked?' disabled':'')+'>'+options+'</select></div></div>'+
      white+(note?'<div class="gui-output-note" role="status">'+note+'</div>':'');
  }
  function renderOutputSettings(){
    const row=playbackSettings?.displayTarget,button=$('display-target');
    button.textContent=nativeText(43877,'TV profile');
    button.disabled=!row;
    button.title=row&&!row.enabled?t(playbackSettingsError(row.reason)):'';
    const items=(playbackSettings?.groups||[]).find(group=>group.key==='output-formats')?.items||[];
    const root=$('output-settings'),gui=playbackSettings?.guiOutput;
    const standard=items.map(localizedSetting).map(settingRow).join('');
    const rendered=renderGuiOutput(gui)+standard;
    root.innerHTML=rendered;
    if(!gui)return;
    $('gui-output').onchange=e=>applyGuiOutput('gui.output',Number(e.target.value),gui.format);
    if($('gui-white'))$('gui-white').onchange=e=>{
      if(e.target.reportValidity())applyGuiOutput('gui.white',Number(e.target.value),gui.white);
    };
    if(gui.preview?.presented){
      bind('gui-keep',()=>applyGuiOutput('gui.confirm',true,gui.preview.token));
      bind('gui-restore',()=>applyGuiOutput('gui.confirm',false,gui.preview.token));
    }
  }
  function renderActiveSignal(){
    const signal=state.player?.playing&&state.videoInfo?.output;
    const field=(label,value)=>value?'<div><dt>'+esc(t(label))+'</dt><dd>'+esc(value)+'</dd></div>':'';
    const rate=signal?.committedHz;
    const rows=signal?[
      field('Resolution',signal.width&&signal.height?signal.width+' × '+signal.height:''),
      field('Refresh rate',rate?num(rate)+' Hz':''),
      field('Requested',signal.requestedFormat===undefined?t('Unavailable'):
        signal.preferred&&!signal.minimum&&!signal.requestedFormat?t('Auto · 10-bit preferred'):
        [signal.requestedFormat||t('Auto'),signal.requestedBits?
          (signal.minimum?'≥ ':'')+signal.requestedBits+'-bit':''].filter(Boolean).join(' · ')),
      field(signal.linkSource==='programmed'?'Programmed':'Actual',signal.linkSource?
        [signal.linkFormat,signal.linkBits+'-bit',signal.fallback?t('Fallback'):''].filter(Boolean).join(' · '):
        t('Unavailable')),
      field('Dolby Vision precision',signal.payloadBits&&signal.payloadBits!==signal.linkBits?
        signal.payloadBits+'-bit':''),
      field('Scanout container',signal.scanout),
      field('Fallback',signal.fallbackLabel?nativeText(signal.fallbackLabel,'Compatibility fallback'):''),
      field('Colour',signal.tunnel||[signal.linkGamut,signal.linkEotf,signal.linkRange?
        t(signal.linkRange):''].filter(Boolean).join(' · ')||t('Unavailable')),
      field('Connection',signal.connector)
    ].join(''):'';
    const html=signal?.format?'<strong class="output-signal-type">'+esc(t(signal.format))+'</strong>'+
      '<dl class="display-levels">'+rows+'</dl>':
      '<p class="muted">'+esc(t(state.player?.playing?'Unavailable':'No video playing'))+'</p>';
    const root=$('output-active-signal');
    if(root.innerHTML!==html)root.innerHTML=html;
  }
  const displayReasons={
    'edid-unavailable':'No EDID received',
    'edid-incomplete':'TV EDID is incomplete',
    'edid-invalid':'TV EDID is invalid',
    'no-dolby-vision-block':'TV does not advertise Dolby Vision',
    'dolby-block-unusable':'Dolby Vision EDID data is unusable',
    'tv-does-not-announce-lldv':'TV does not advertise Dolby Vision LLDV',
    'target-luminance-invalid':'Invalid luminance in Dolby Vision EDID',
    'target-primaries-invalid':'Invalid primaries in Dolby Vision EDID',
    'target-gamut-invalid':'Unsupported gamut in Dolby Vision EDID',
    'format-not-advertised-by-tv':'TV does not advertise this format',
    'format-not-supported-by-driver-or-port':'Driver or port limitation',
    'hdmi-timing-unavailable':'Unavailable at this resolution or refresh rate',
    'atomic-format-rejected':'Driver rejected this HDMI format',
    'experimental-format-not-selected':'Select the experimental format explicitly',
    'no-common-format':'TV and driver have no compatible format'
  };
  function renderDisplay(){
    const d=state.display;
    if(!d){$('display-data').innerHTML='<div class="panel"><p class="muted">' + esc(t('Display details unavailable.')) + '</p></div>';return;}
    const field=(label,value)=>'<div><dt>'+esc(t(label))+'</dt><dd>'+esc(value)+'</dd></div>';
    const mark=value=>'<span class="display-symbol '+(value===true?'good':value===false?'bad':'muted')+
      '" aria-hidden="true">'+(value===true?'✓':value===false?'×':'—')+'</span>';
    const formats=[['TV-led Dolby Vision',d.tvLed],['Dolby Vision LLDV',d.lldv],['HDR10',d.hdr10],['HDR10+',d.hdr10Plus],['HLG',d.hlg]];
    const capabilities=formats.map(([label,value])=>'<li class="display-capability">'+mark(value)+'<span>'+esc(t(label))+
      '</span><span class="muted">'+esc(t(value===true?'Supported':value===false?'Unsupported':'Unknown'))+'</span></li>');
    const rgb=d.reportedPrimaries||d.edidChromaticity,white=d.edidChromaticity?.slice(6,8);
    const pairs=[rgb?.slice(0,2),rgb?.slice(2,4),rgb?.slice(4,6),white];
    const valid=pair=>pair?.length===2&&pair.every(value=>Number.isFinite(value)&&value>0&&value<=1);
    const colourRows=['Red','Green','Blue','White point'].map((label,i)=>'<div class="display-colour">'+
      '<strong><span class="display-swatch swatch-'+i+'" aria-hidden="true"></span>'+esc(t(label))+'</strong>'+
      (valid(pairs[i])?'<span class="muted">x </span>'+num(pairs[i][0])+
        ' <span class="muted">y </span>'+num(pairs[i][1]):'<span class="muted">' + esc(t('Unavailable')) + '</span>')+'</div>');
    const identity=[d.connector&&d.connector!=='0'?t('Connector')+' '+d.connector:'',
      d.edidGeneration&&d.edidGeneration!=='0'?t('EDID generation')+' '+d.edidGeneration:''].filter(Boolean).join(' · ');
    const rows=(d.formats||[]).map(f=>{
      const available=f.status==='available';
      const reason=available?(f.id===0?'Chooses a compatible format':f.native?'Native':''):
        (Object.hasOwn(displayReasons,f.reason)?displayReasons[f.reason]:'Reason unavailable');
      const details=[reason,f.forced?'Forced':null,f.experimental?'Experimental':null].filter(Boolean).map(t).join(' · ');
      return '<tr><td>'+esc(f.label)+'</td><td class="muted">'+esc(details)+'</td><td class="display-format-status">'+mark(available)+
        ' <span class="status-word '+(available?'good':'muted')+'">'+
        esc(t(f.active?'Active':available?'Available':'Unavailable'))+'</span></td></tr>';
    });
    $('display-data').innerHTML='<div class="display-heading"><h2>'+esc(d.model||t('Detected display'))+'</h2>'+
      (identity?'<p class="muted">'+esc(identity)+'</p>':'')+'</div>'+
      '<div class="display-columns"><div class="panel display-panel">'+
      '<section class="display-section"><h3>'+esc(t('Formats advertised by the TV'))+'</h3><ul class="display-capabilities">'+capabilities.join('')+'</ul></section>'+
      '<section class="display-section"><h3>' + esc(t('EDID chromaticity')) + '</h3><p class="muted">'+
      esc(t(d.reportedPrimaries?'Dolby Vision primaries · Base EDID white point':'Base EDID'))+
      '</p><div class="display-colour-grid">'+colourRows.join('')+'</div></section>'+
      '<section class="display-section"><h3>' + esc(t('LLDV luminance')) + '</h3><dl class="display-levels">'+
      field('Peak',graphNits(d.peak))+field('Black level',blackNits(d.black))+'</dl></section></div>'+
      '<section class="panel display-panel"><h3>'+esc(t('LLDV output compatibility'))+'</h3>'+
      (!d.available&&Object.hasOwn(displayReasons,d.reason)?'<p class="muted">'+esc(t(displayReasons[d.reason]))+'</p>':'')+
      (rows.length?'<table class="display-formats"><thead><tr><th scope="col">'+esc(t('HDMI format'))+'</th><th scope="col">'+esc(t('Details'))+'</th>'+
        '<th scope="col"><span class="display-format-status"><span class="status-word">'+esc(t('Status'))+'</span></span></th></tr></thead><tbody>'+
        rows.join('')+'</tbody></table>':'<p class="muted">'+esc(t('LLDV output compatibility is unavailable.'))+'</p>')+
      (d.tvLed===true?'<p class="muted display-advice">'+esc(t('Master Reference is recommended for TV-led Dolby Vision.'))+'</p>':'')+'</section></div>';
  }
  async function loadBuildInfo(){
    $('build-name').textContent='';
    $('build-details').replaceChildren();
    status('build-status','Loading build info…');
    try{
      const data=await api('buildInfo');
      $('build-name').textContent=data.buildName||t('Unavailable');
      const fields=[['System',[data.system,data.systemVersion].filter(Boolean).join(' ')],
        ['Revision',data.revision],['Kodi',data.kodiVersion],['Kernel',data.kernel],['Platform',data.platform],
        ['CPU',data.cpu],['GPU',data.gpu],['Graphics driver',data.graphicsDriver],['Graphics API',data.graphicsApi],
        ['CB1 engine',data.cb1Engine],['CB1 NScale',data.nscale],['CB1 NScale Fast',data.nscaleFast]];
      if(data.omniphony)fields.push(['Omniphony',data.omniphony]);
      $('build-details').innerHTML=fields.map(([label,value])=>
        '<div><dt>'+esc(t(label))+'</dt><dd>'+esc(value||t('Unavailable'))+'</dd></div>').join('');
      status('build-status',fields.some(([,value])=>value)||data.buildName?'':'Build info unavailable.');
    }catch{status('build-status','Could not read build info.');}
  }
  let systemEntries=[],systemState={},systemEntry='',systemAvailable=false,restartAvailable=false,systemOpening=false,systemBusy=false,systemMessage='';
  let canBootOnce=false,bootBusy=false,bootMessage='';
  const bootReasons={
    'boot-firmware-unavailable':'Restart into another system is unavailable.',
    'boot-target-changed':'The selected boot entry or disk has changed. Open the list again.',
    'boot-next-already-set':'The next boot target is already set.',
    'system-job-busy':'An update or restart is already pending.',
    'system-legacy-update-pending':'A manual update is already staged. Use Kodi to continue.',
    'system-playback-active':'Stop playback before restarting.',
    'live-edit-active':'Restore Live Edit before continuing.',
    'boot-pvr-active':'A recording is active or about to start.',
    'boot-next-rejected':'The firmware refused the next boot target.',
    'boot-restart-failed':'The next boot could not be scheduled.',
    'boot-next-still-armed':'Check the next boot target in the firmware before restarting.',
    'boot-result-unknown':'Restart status is unknown. The selected system may still start on the next reboot.'
  };
  const systemReasons={'Unsupported update protocol':'32530','Below security floor':'32531',
    'Recovery policy must authorize the new security epoch':'32532','Revoked release':'32533','Already installed':'32534'};
  function releaseLabel(entry){
    return [entry.version,t(entry.preview?'32511':'32510')].join(' · ');
  }
  function renderSystem(){
    if(page!=='system')return;
    const restartBlocked=state.player?.playing||live||systemState.pending||systemState.restarting;
    const busy=systemOpening||systemBusy;
    $('system-restart').disabled=!restartAvailable||busy||Boolean(restartBlocked);
    $('system-boot-once').hidden=!canBootOnce;
    $('system-boot-once').disabled=!canBootOnce||busy||bootBusy||Boolean(restartBlocked);
    $('system-boot-once').textContent=t('Restart into…');
    $('system-boot-status').hidden=!bootMessage;
    $('system-boot-status').textContent=t(bootMessage);
    $('system-check').disabled=!systemAvailable||busy;
    $('system-discard').hidden=!systemAvailable||systemState.recovery_required||
      !['rejected','installing'].includes(systemState.pending?.state);
    $('system-discard').disabled=busy||Boolean(systemState.restarting);
    $('system-recover-settings').hidden=!systemAvailable||!systemState.saved_profile;
    $('system-recover-settings').disabled=busy||Boolean(restartBlocked);
    $('system-status').textContent=!systemAvailable?t('Updates are not configured on this build.'):t(systemMessage);
    $('system-versions').hidden=!systemEntries.length;
    $('system-version').innerHTML=systemEntries.map(entry=>option(entry.id,releaseLabel(entry),entry.id===systemEntry)).join('');
    const entry=systemEntries.find(entry=>entry.id===systemEntry);
    if(!entry)return;
    const ready=systemState.ready?.id===entry.id&&systemState.ready.action===entry.action;
    const reason=entry.reason?t(systemReasons[entry.reason]||'32539'):'';
    $('system-version-detail').textContent=[entry.action==='rollback'?t('32512'):'',entry.archive_bytes?num(Math.round(entry.archive_bytes/1048576))+' MiB':'',reason].filter(Boolean).join(' · ');
    $('system-no-studio').hidden=entry.id!=='CB1-R1.4.1';
    $('system-release-notes').disabled=!String(entry.notes??'').trim();
    $('system-download').disabled=busy||Boolean(systemState.pending)||!entry.action;
    $('system-download').hidden=ready;
    $('system-download').textContent=t('Download');
    $('system-install').hidden=!ready||!entry.action;
    $('system-install').disabled=busy||Boolean(restartBlocked);
  }
  async function followSystemJob(started){
    const command=started.command;
    const progress=$('system-progress');
    progress.hidden=command!=='download';progress.removeAttribute('value');
    systemMessage=command==='catalogue'?'32513':command==='download'?'32514':
      ['confirm','restart','recover_profile'].includes(command)?'Restarting…':'';
    renderSystem();
    for(;;){
      await new Promise(resolve=>setTimeout(resolve,500));
      let job;
      try{
        job=(await api('systemStatus')).job;
      }catch(error){
        if(!['confirm','restart','recover_profile'].includes(command)||
           !(error instanceof TypeError||error.name==='TimeoutError'||error.name==='AbortError'||error.message==='login-required'))throw error;
        systemState.restarting=true;
        return;
      }
      if(!job||job.jobId!==started.jobId)throw Error('system-job-failed');
      if(!job.running){
        if(job.reason)throw Error(job.reason);
        return job.result;
      }
      if(Number.isFinite(job.progress))progress.value=job.progress;
      if(job.stage==='Verifying'){systemMessage='32515';renderSystem();}
    }
  }
  async function systemJob(command,args={}){
    if(systemBusy)return;
    systemBusy=true;renderSystem();
    try{
      const started=await api('systemJob',{command,...args});
      return started.job.running?await followSystemJob(started.job):started.job.result;
    }finally{
      systemBusy=false;$('system-progress').hidden=true;renderSystem();
    }
  }
  function applySystemReceipt(command,result){
    if(!result)return;
    if(command==='catalogue'){
      systemEntries=[...result.entries].sort((a,b)=>b.sequence-a.sequence);
      if(!systemEntries.some(entry=>entry.id===systemEntry))systemEntry=systemEntries[0]?.id||'';
      systemMessage=systemEntries.length?'32521':'32520';
    }else if(command==='status'){
      systemState=result;
      if(systemState.restarting)systemMessage='Restarting…';
      else if(systemState.recovery_required)systemMessage='Use the trusted CB1 recovery image.';
      else if(systemState.pending)systemMessage=({request:'32535',installing:'32536',installed:'32537',rejected:'32538'})[systemState.pending.state]||'';
    }else if(command==='discard'){
      systemState.pending=null;systemMessage='';
    }else if(command==='download'){
      systemState.ready={id:result.ready,action:result.action};
      systemMessage='32518';
    }else if(command==='confirm'){
      systemState.pending=true;systemMessage='32535';
    }else if(command==='restart'||command==='recover_profile'){
      systemState.restarting=true;systemMessage='Restarting…';
    }
    renderSystem();
  }
  function systemFailure(error,command){
    systemMessage=error.message==='system-playback-active'?(command==='restart'?'Stop playback before restarting.':'32523'):
      error.message==='system-job-busy'?'Another update operation is running.':
      error.message==='system-restart-unavailable'?'Restart is unavailable.':
      error.message==='system-legacy-update-pending'?'A manual update is already staged. Use Kodi to continue.':
      error.message==='live-edit-active'?'Restore Live Edit before continuing.':'32516';
    renderSystem();
  }
  async function openSystem(){
    if(systemOpening)return;
    systemOpening=true;renderSystem();
    try{
      const status=await api('systemStatus');
      systemAvailable=status.available;
      restartAvailable=status.canRestart??systemAvailable;
      canBootOnce=status.canBootOnce===true;
      if(canBootOnce){
        try{await readBootTargets();}
        catch(error){bootMessage=bootReasons[error.message]||'Restart into another system is unavailable.';}
      }else bootMessage='';
      if(systemAvailable&&!systemBusy){
        const job=status.job;
        if(job?.running){
          systemBusy=true;
          try{applySystemReceipt(job.command,await followSystemJob(job));}
          finally{systemBusy=false;$('system-progress').hidden=true;}
        }else applySystemReceipt('status',await systemJob('status'));
      }
    }catch(error){systemFailure(error);}
    finally{systemOpening=false;renderSystem();}
  }
  bind('system-check',async()=>{
    try{
      applySystemReceipt('catalogue',await systemJob('catalogue'));
    }catch(error){systemFailure(error);}
  });
  bind('system-discard',()=>dialog(t('Software updates'),'<p>'+esc(t('32526'))+'</p>',t('Clear failed update'),async()=>{
    try{
      applySystemReceipt('discard',await systemJob('discard'));
    }catch(error){systemFailure(error);}
  }));
  bind('system-recover-settings',()=>{
    const saved=systemState.saved_profile;
    if(!saved||$('system-recover-settings').disabled)return;
    const date=new Intl.DateTimeFormat(languageTag,{dateStyle:'medium',timeStyle:'short'})
      .format(new Date(saved.saved_at*1000));
    const details='<p>'+esc(date)+'</p><p>'+esc(t('32541'))+'</p>';
    dialog(t('32540'),details,t('32540'),async()=>{
      try{
        applySystemReceipt('recover_profile',await systemJob('recover_profile',{digest:saved.sha256}));
      }catch(error){systemFailure(error);}
    });
  });
  bind('system-version',event=>{systemEntry=event.target.value;renderSystem();},'change');
  bind('system-release-notes',()=>{
    const entry=systemEntries.find(entry=>entry.id===systemEntry);
    if(!entry)return;
    $('release-notes-title').textContent=[t('Release notes'),entry.version||entry.id].join(' · ');
    const body=$('release-notes-body');
    body.innerHTML=releaseNotesHtml(entry.notes,entry.id)||'<p>'+esc(t('No release notes.'))+'</p>';
    $('release-notes-dialog').showModal();
    body.scrollTop=0;
  });
  bind('system-download',async()=>{
    const entry=systemEntries.find(entry=>entry.id===systemEntry);
    if(!entry?.action)return;
    try{
      applySystemReceipt('download',await systemJob('download',{release:entry.id,action:entry.action}));
    }catch(error){systemFailure(error);}
  });
  bind('system-install',()=>{
    const entry=systemEntries.find(entry=>entry.id===systemEntry);
    if(!entry?.action || systemState.ready?.id!==entry.id || systemState.ready.action!==entry.action)return;
    const prompt=t(entry.action==='rollback'?'32525':'32524').replace('{version}',entry.version);
    dialog(t('Software updates'),'<p>'+esc(prompt)+'</p>',t('Install and restart'),async()=>{
      try{
        applySystemReceipt('confirm',await systemJob('confirm',{release:entry.id,action:entry.action}));
      }catch(error){systemFailure(error);}
    });
  });
  async function readBootTargets(){
    const result=await api('systemJob',{command:'boot_targets'});
    const targets=result.targets||[];
    bootMessage=targets.length?'':'No other bootable system found.';
    return targets;
  }
  bind('system-boot-once',async()=>{
    if(bootBusy||$('system-boot-once').disabled)return;
    bootBusy=true;renderSystem();
    try{
      const targets=await readBootTargets();
      if(!targets.length||page!=='system')return;
      const options=targets.map(target=>option(target.target,
        [target.label,target.partition].filter(Boolean).join(' · '))).join('');
      dialog(t('Restart into…'),field(esc(t('Boot target')),'boot-target',
        '<select id="boot-target">'+options+'</select>')+
        '<p>'+esc(t('This choice applies to the next start only.'))+'</p>',t('Restart device'),async()=>{
        bootBusy=true;renderSystem();
        try{
          const result=await api('systemJob',{command:'boot_once',target:$('boot-target').value});
          if(result.restarting!==true)throw Error('boot-result-unknown');
          systemState.restarting=true;
          bootMessage='Restarting…';
        }catch(error){
          bootMessage=bootReasons[error.message]||'Restart status is unknown. The selected system may still start on the next reboot.';
        }finally{bootBusy=false;renderSystem();}
      });
    }catch(error){
      bootMessage=bootReasons[error.message]||'Restart into another system is unavailable.';
    }finally{bootBusy=false;renderSystem();}
  });
  bind('system-restart',()=>dialog(t('Restart device'),'<p>'+esc(t('Restart now'))+'?</p>',t('Restart device'),async()=>{
    try{
      applySystemReceipt('restart',await systemJob('restart'));
    }catch(error){systemFailure(error,'restart');}
  }));
  // The host chooses each app's default. Browser overrides never write Kodi.
  const studioThemes=['Vert','Ink','Altair','Frost','Boreal'];
  const samples=['#17212b #36464f #70dca4','#0a1730 #29435f #aacdf4','#10213a #334b66 #f4cf87','#0b1f36 #2d5983 #a9ddff','#0b1f32 #246378 #69e3cb'];
  const localAppearance={};
  for(const field of ['theme','borders']){
    try{localAppearance[field]=localStorage.getItem('cb1.studio.'+field)||'';}catch{}
  }
  function studioAppearance(){
    const root=document.documentElement.dataset;
    const palette=studioThemes.includes(localAppearance.theme)?localAppearance.theme:studioThemes[state.palette]||'Ink';
    const borders=localAppearance.borders || String(state.windowBorders??2);
    if(root.windowBorders!==borders) root.windowBorders=borders;
    if(root.palette!==palette){root.palette=palette;analyzer?.draw();}
  }
  function chooseLook(field,value){
    localAppearance[field]=value;
    try{localStorage.setItem('cb1.studio.'+field,value);}catch{}
    studioAppearance();
    for(const button of all('#studio-swatches button'))
      button.setAttribute('aria-pressed',String(button.value===(localAppearance.theme||'')));
  }
  bind('appearance-button',()=>{
    const swatches=$('studio-swatches');
    swatches.replaceChildren();
    for(const idx of [-1,1,0,2,3,4]){
      const button=document.createElement('button');
      button.type='button';
      button.value=studioThemes[idx]||'';
      const icon=document.createElement('i');
      samples[idx<0?(state.palette??1):idx].split(' ').forEach((colour,i)=>icon.style.setProperty(['--a','--b','--c'][i],colour));
      button.append(icon,idx<0?t('Follow Kodi'):idx===0?'Slate':button.value);
      button.setAttribute('aria-pressed',String(button.value===(localAppearance.theme||'')));
      button.onclick=()=>chooseLook('theme',button.value);
      swatches.append(button);
    }
    $('studio-borders').value=localAppearance.borders||'';
    $('app-appearance').showModal();
  });
  $('studio-borders').onchange=e=>chooseLook('borders',e.target.value);
  if(languageSelect){
    bind('studio-language',async e=>{
      chosenLanguage=e.target.value===kodiLocale?'':e.target.value;
      try{
        if(chosenLanguage)localStorage.setItem(languageKey,chosenLanguage);
        else localStorage.removeItem(languageKey);
      }catch{}
      await applyLanguage();
      analyzer?.draw();
      if(page==='profiles')renderLibrary();
      if(page==='assignments')renderAssignments();
      if(page==='playback-settings'&&playbackSettings)renderPlaybackSettings();
      if(page==='display'){renderDisplay();renderOutputSettings();renderActiveSignal();}
      if(page==='omniphony')audioPage?.translate();
      if(page==='system'){loadBuildInfo();renderSystem();}
      if(page==='editor')renderEditor();
      else renderCircuits();
    },'change');
    applyLanguage();
  }
  async function refreshState(snapshot){
    if(stateBusy||document.hidden)return;
    stateBusy=true;
    try{
      const previous=state,refs=page==='editor'&&draft?currentRef():null;
      state=snapshot??await readStudioState(()=>api('studioState'),waitForStudioOwner);
      studioAppearance();
      const audioNav=document.querySelector('[data-page="omniphony"]');
      if(audioNav)audioNav.hidden=!state.omniphony;
      $('log-omni').hidden=!state.omniphony;
      if(!state.omniphony)$('log-omni').setAttribute('aria-pressed','false');
      if(page==='omniphony'&&!state.omniphony)showPage('playback-settings');
      ownerRecovering=false;status('connection','Connected',true);
      if(!equalId(previous.player?.serial,state.player?.serial)){circuitFeedback='';circuitReconciling=false;}
      if(live&&!equalId(live.serial,state.player?.serial)){
        live=null;clearTimeout(liveTimer);
        notice(t('Playback changed. Browser draft retained.'));
      }
      else if(live?.confirmed&&!liveBusy&&state.playback?.liveActive===false){
        live=null;clearTimeout(liveTimer);
        notice(t('Original restored. Browser draft is retained.'));
      }
      $('enabled').disabled=typeof state.enabled!=='boolean';$('enabled').checked=Boolean(state.enabled);$('enabled-text').textContent=t(state.enabled===true?'Enabled':state.enabled===false?'Bypassed':'Unavailable');
      if(page==='editor'){
        const active=state.player?.playing?circuit(state.playback?.circuit):null;
        const previousEditCircuit=editCircuit;
        const nextCircuit=active&&active.route===draft?.route?active.key:'';
        if(!live&&!liveBusy&&!saveBusy&&!openingEditor&&nextCircuit!==editCircuit){
          editCircuit=nextCircuit;dynamic=null;previewPoints=[];previewMarkers={};previewContext=null;
          queuePreview();
        }
        const fresh=currentRef();
        if(JSON.stringify(refs)!==JSON.stringify(fresh)||(!previous.ok&&references.some(r=>r?.profile))){
          renderInputPeak(fresh.input);queuePreview();
          if(!$('quick-controls').contains(document.activeElement))renderQuick();
          if(!$('graph-panel').contains(document.activeElement)&&!$('output-controls').contains(document.activeElement))renderOutput();
          if(tab==='calibration'&&!$('reference-controls').contains(document.activeElement))renderReferenceControls();
        }
        else if(!previewBusy&&previewRetryAt&&Date.now()>=previewRetryAt&&(!live||fresh.native)&&Number.isFinite(fresh.black)&&Number.isFinite(fresh.white))queuePreview(true);
        verifyFrame();updatePlayer();renderLive();
        if(previousEditCircuit!==editCircuit||previous.playback?.circuit!==state.playback?.circuit||previous.playback?.generation!==state.playback?.generation)updateCaps();
      }
      if(page!=='editor')renderCircuits();
      if(picker.matches(':popover-open'))renderProfileChoices();
      const reading=refreshCircuits();
      if(firstEntry&&state.player?.playing&&state.playback?.state!=='presented')await reading;
      if(page==='display'){
        if(JSON.stringify(previous.display)!==JSON.stringify(state.display))renderDisplay();
        renderActiveSignal();
      }
      if(page==='playback-settings')renderCurrentOutput();
      if(!firstEntry&&!previous.ok&&!catalogue.circuits.length&&previous!==initialState)refreshCatalogue().catch(e=>notice(e.message,true));
    }catch(e){
      if(ownerBusy(e))return;
      ownerRecovering=false;
      if(e.httpStatus===401||e.httpStatus===404){
        showLogin(e.httpStatus===404?'Enable CB1 Studio & Remote in Kodi Settings.':'Your session has ended. Sign in again.');
        return;
      }
      status('connection','Disconnected');$('enabled').disabled=true;
      state={};clearCapture('Unavailable','Connection lost');renderCircuits();
      if(page==='playback-settings')renderCurrentOutput();
      if(page==='display'){renderDisplay();renderOutputSettings();renderActiveSignal();}
      if(page==='editor'){circuitChoices=null;circuitReconciling=false;renderInputPeak();for(let i=0;i<2;i++)invalidateReference(i,'Connection lost.');updatePlayer();renderLive();}
    }finally{stateBusy=false;}
  }
  const logText=()=>log?new TextDecoder().decode(log.bytes):'';
  function renderLog(autoscroll=true){
    const raw=logText();
    const filtered=$('log-omni').getAttribute('aria-pressed')==='true';
    $('log-omni-note').hidden=!filtered;
    if(filtered)$('log-omni-note').textContent=t('Only the view is filtered. Copy, download and share include other log entries.');
    const text=filtered ?
      raw.split('\n').filter(line=>/omniphony|orender|harletty/i.test(line)).join('\n'):raw;
    const query=$('log-search').value,lower=text.toLocaleLowerCase(),needle=query.toLocaleLowerCase(),root=$('log-text');
    root.replaceChildren();
    let count=0;
    if(!query)root.textContent=text;
    else{
      let offset=0,index;
      while((index=lower.indexOf(needle,offset))>=0){
        root.append(document.createTextNode(text.slice(offset,index)));
        const mark=document.createElement('mark');mark.textContent=text.slice(index,index+query.length);root.append(mark);
        offset=index+query.length;count++;
      }
      root.append(document.createTextNode(text.slice(offset)));
    }
    $('log-matches').textContent=query?count+' matches':'';
    $('log-older').disabled=!log?.earlier;
    if(log&&autoscroll&&!query&&!logPaused)$('log-frame').scrollTop=$('log-frame').scrollHeight;
    else if(query)root.querySelector('mark')?.scrollIntoView({block:'nearest'});
  }
  async function loadLog(before=false){
    if(logBusy||document.hidden||page!=='logs'||(logPaused&&!before&&log))return;
    if(before&&(!log?.earlier||!log?.beforeCursor))return;
    logBusy=true;const epoch=logEpoch,source=logSource;
    try{
      const args={source,direction:before?'before':'tail'};
      if(log)args.cursor=before?log.beforeCursor:log.cursor;
      const oldHeight=$('log-frame').scrollHeight,oldTop=$('log-frame').scrollTop;
      const r=await api('logRead',args);
      if(epoch!==logEpoch||page!=='logs')return;
      const next=mergeLog(log,r,before);
      if(next.bytes.length>2*1024*1024){logPaused=true;$('log-pause').textContent='Resume';throw Error('Loaded log limit reached. Download the complete log or switch sources to continue.');}
      log=next;renderLog(!before);
      if(before)$('log-frame').scrollTop=oldTop+$('log-frame').scrollHeight-oldHeight;
      status('log-status',logPaused?'Paused':r.reset?'Log changed · following new file':'Connected · Following log',!logPaused);
      $('log-copy').disabled=!log;$('log-download').disabled=false;
    }catch(e){if(epoch===logEpoch){status('log-status',e.message);if(!log)$('log-text').textContent='Log unavailable: '+e.message;}}
    finally{logBusy=false;if(epoch!==logEpoch&&page==='logs')loadLog();}
  }
  bind('log-source',e=>{
    logSource=e.target.value;log=null;logEpoch++;logPaused=false;
    $('log-pause').textContent='Pause';$('log-text').textContent='Loading…';$('log-search').value='';status('log-status','Loading');loadLog();
  },'change');
  bind('log-pause',()=>{logPaused=!logPaused;$('log-pause').textContent=logPaused?'Resume':'Pause';status('log-status',logPaused?'Paused':'Following log',!logPaused);if(!logPaused)loadLog();});
  bind('log-older',()=>loadLog(true));
  bind('log-omni',()=>{
    const button=$('log-omni');
    button.setAttribute('aria-pressed',String(button.getAttribute('aria-pressed')!=='true'));
    renderLog();
  });
  bind('log-search',()=>renderLog(false),'input');
  $('log-wrap').checked=matchMedia('(max-width:900px)').matches;
  $('log-frame').classList.toggle('wrap',$('log-wrap').checked);
  bind('log-wrap',e=>$('log-frame').classList.toggle('wrap',e.target.checked),'change');
  bind('log-copy',()=>{
    if(!log)throw Error('No loaded log.');
    const selection=getSelection(),frame=$('log-frame');
    if(selection&&!selection.isCollapsed&&frame.contains(selection.anchorNode)&&frame.contains(selection.focusNode))return clipboard(selection.toString()).then(()=>notice('Selected log text copied.'));
    dialog('Copy loaded log','<p>Copy the currently loaded raw text ('+num(log.bytes.length)+' bytes). Use Download for the complete file.</p>','Copy text',async()=>{await clipboard(logText());notice('Loaded log text copied.');});
  });
  bind('log-download',async()=>{
    const r=await api('logDownload',{source:logSource});download(r.name,fromBase64(r.data),'application/octet-stream');
    notice('Downloaded '+r.name+'.');
  });
  let shareBusy=false;
  bind('share-log',async()=>{
    if(shareBusy)return;
    shareBusy=true;$('share-log').disabled=true;
    try{
      const source=logSource,r=await api('sharePrepare',{source});
      if(page!=='logs'||source!==logSource)return;
      dialog('Create share link','<h3>'+esc(t('Share {file} with LibreELEC’s paste service.').replace('{file}',r.name))+'</h3><p class="muted">'+esc(t('Anyone with the link can read this log.'))+'</p><p class="muted">'+esc(t('Review the log for private information before sharing.'))+'</p><div class="ref"><strong>'+esc(r.name)+'</strong><span>'+esc(r.length)+' '+esc(t('bytes · frozen snapshot'))+'</span><span>'+esc(r.destination||'https://paste.libreelec.tv')+'</span></div>',
        'Create link',async()=>{
          const result=await api('shareCreate',{token:r.token,confirm:true});
          const url=new URL(result.url);if(url.protocol!=='https:'||url.hostname!=='paste.libreelec.tv')throw Error('Unexpected share service URL.');
          dialog('Share log','<span class="badge good">Link created</span><p>Your Kodi log is available on LibreELEC’s paste service.</p><p class="muted">Anyone with this link can read the shared log.</p><input id="share-url" readonly aria-label="Share URL" value="'+esc(url.href)+'">','Copy link',async()=>{await clipboard(url.href);notice('Link copied.');return true;});
          $('dialog-cancel').textContent='Close';return true;
        });
    }finally{shareBusy=false;$('share-log').disabled=false;}
  });
  // The native lease expires if the page closes or becomes hidden. No mutation
  // is repeated automatically after a transport failure.
  window.addEventListener('beforeunload',e=>{if(signedIn&&!goingToRemote&&(dirty||live||liveBusy||saveBusy||presetPending()||ruleBusy.size||pendingRules().length)){e.preventDefault();e.returnValue='';}});
  document.addEventListener('visibilitychange',async()=>{
    if(document.hidden){
      clearTimeout(liveTimer);clearTimeout(previewTimer);previewTimer=0;++captureEpoch;
      return;
    }
    if(!signedIn)return;
    await refreshState();
    if(live)await heartbeat();
    if(document.hidden||!signedIn)return;
    if(page==='editor'){queuePreview();if(!ownerRecovering)capture();}
    if(page==='logs')loadLog();
    if(settingsPage())loadPlaybackSettings();
  });
  function showLoginFields(visible){
    for(const id of ['login-intro','login-form','login-help'])$(id).hidden=!visible;
    $('login-wait').hidden=visible;
    if(visible){
      $('studio-password').type='password';
      $('login-reveal').setAttribute('aria-pressed','false');
      $('login-reveal').setAttribute('aria-label',t('Show'));
    }
  }
  function waitForStudioOwner(){
    if(ownerRecovering)return;
    ownerRecovering=true;
    if(signedIn){
      status('connection','Waiting for Kodi…');
      $('enabled').disabled=true;
      if(state.player?.playing)updatePlayer();
    }else{
      $('login-wait').textContent=t('Waiting for Kodi…');
      showLoginFields(false);
    }
  }
  function showLogin(message=''){
    if(localAccess&&signedIn){
      signedIn=false;
      connectStudio();
      return;
    }
    audioPage?.show(false);
    closeMenus();
    if($('dialog').open)$('dialog').close();
    onConfirm=null;
    analyzer?.close();
    if($('release-notes-dialog').open)$('release-notes-dialog').close();
    signedIn=false;ownerRecovering=false;showLoginFields(true);
    state={};live=null;log=null;circuitChoices=null;circuitReconciling=false;circuitFeedback='';renderCircuits();
    clearTimeout(liveTimer);clearTimeout(previewTimer);previewTimer=0;
    clearCapture('Unavailable','Sign in to see Onscreen');
    $('studio-shell').hidden=true;$('studio-login').hidden=false;$('sign-out').hidden=true;$('studio-header').hidden=true;
    $('login-error').textContent=message;
    status('connection','Sign in');
  }
  const localAccess=document.documentElement.dataset.localStudio==='true';
  const remoteLogin=location.search==='?remote=1';
  if(remoteLogin){
    $('login-title').replaceChildren($('login-title').firstElementChild, ' Remote');
    document.title='CB1 Remote';
    $('login-intro').textContent='';
  }
  async function activateStudio(snapshot){
    if(remoteLogin){location.replace('/cb1/remote/');return;}
    signedIn=true;
    status('connection','Connecting');
    $('studio-login').hidden=true;$('studio-shell').hidden=false;$('sign-out').hidden=localAccess;$('studio-header').hidden=false;
    $('login-error').textContent='';
    if(firstEntry)$('profiles').hidden=true;
    try{
      await Promise.all([refreshState(snapshot),refreshCatalogue()]);
      if(firstEntry&&signedIn&&state.player?.playing&&state.playback?.state==='pending'){
        await pauseCircuitPoll();
        if(firstEntry&&signedIn)await refreshState();
      }
      if(firstEntry&&signedIn&&state.ok&&!ownerRecovering){
        await enterEditor();
        firstEntry=false;
      }
    }catch(e){
      if(e.httpStatus===401)showLogin('Your session has ended. Sign in again.');
      else if(!ownerBusy(e))notice(e.message,true);
    }
    finally{if(page==='profiles')$('profiles').hidden=false;}
  }
  async function signOut(){
    analyzer?.close();
    guardEditorTransition();
    const button=$('sign-out');
    if(button.disabled)return;
    button.disabled=true;
    try{
      if(live)await restoreLive();
      const response=await fetch('/cb1/logout',{method:'POST',credentials:'same-origin',cache:'no-store',
        headers:{'Content-Type':'application/json'},body:'{}',signal:AbortSignal.timeout(10000)});
      if(!response.ok)throw Error('Could not sign out. Try again.');
      try{sessionStorage.removeItem(remoteKey);}catch{}
      signedIn=false;
      location.reload();
    }finally{if(signedIn)button.disabled=false;}
  }
  bind('sign-out',()=>{
    if(dirty||live||presetPending()||ruleDrafts.size){
      dialog('Sign out?','<p>Unsaved changes will be discarded.</p>','Sign out',signOut);
      return;
    }
    return signOut();
  });
  bind('login-reveal',()=>{
    const field=$('studio-password'),visible=field.type==='password';
    field.type=visible?'text':'password';
    $('login-reveal').setAttribute('aria-pressed',String(visible));
    $('login-reveal').setAttribute('aria-label',t(visible?'Hide':'Show'));
  });
  $('login-form').addEventListener('submit',async e=>{
    e.preventDefault();
    const button=$('login-submit'),label=$('login-submit-text'),field=$('studio-password');
    if(button.disabled||!field.value)return;
    $('login-error').textContent='';button.disabled=true;label.textContent='Connecting…';
    try{
      const response=await fetch('/cb1/login',{method:'POST',credentials:'same-origin',cache:'no-store',
        headers:{'Content-Type':'application/json'},body:JSON.stringify({password:field.value}),
        signal:AbortSignal.timeout(10000)});
      if(!response.ok){
        $('login-error').textContent=response.status===429?'Too many attempts. Try again in 30 seconds.':
          response.status===401?'Incorrect password.':response.status===404?'Enable CB1 Studio & Remote in Kodi Settings.':'Could not connect to Kodi.';
        return;
      }
      await activateStudio();
    }catch{ $('login-error').textContent='Could not connect to Kodi.'; }
    finally{field.value='';button.disabled=false;label.textContent='Sign in';if(!signedIn)field.focus();}
  });
  async function connectStudio(){
    if(checkingSession||signedIn)return;
    checkingSession=true;
    showLoginFields(false);
    try{
      if(localAccess){
        const login=await fetch('/cb1/login',{method:'POST',credentials:'same-origin',cache:'no-store',
          headers:{'Content-Type':'application/json',Authorization:''},body:JSON.stringify({local:true}),
          signal:AbortSignal.timeout(10000)});
        if(login.status===404){location.reload();return;}
        if(!login.ok)throw Error('Could not connect to Kodi.');
      }
      const snapshot=await readStudioState(()=>api('studioState'),waitForStudioOwner);
      await activateStudio(snapshot);
    }catch(e){
      if(ownerBusy(e))return;
      if(e.httpStatus===404)showLogin('Enable CB1 Studio & Remote in Kodi Settings.');
      else showLogin(e.httpStatus===401?'':'Could not connect to Kodi.');
    }finally{checkingSession=false;}
  }
  connectStudio();
  setInterval(()=>{if(signedIn&&canRefreshCatalogue())refreshCatalogue(true).catch(()=>{});},5000);
  setInterval(()=>{if(signedIn)refreshState();else if(ownerRecovering&&!document.hidden)connectStudio();},1250);
  setInterval(()=>{if(signedIn)heartbeat();},1250);
  const testOptions = new URLSearchParams(location.search);
  const testOnscreenFps = testOptions.get('onscreenFps');
  const testPreviewPipeline = testOptions.get('previewPipeline')==='1';
  function pollOnscreen(){
    if(signedIn&&!ownerRecovering)capture();
    const gpuPreview=captureFrame?.gpuPreview&&captureMatches(captureFrame,expectedFrame());
    setTimeout(pollOnscreen,onscreenCaptureInterval(testOnscreenFps,gpuPreview));
  }
  setTimeout(pollOnscreen,onscreenCaptureInterval(testOnscreenFps));
  setInterval(()=>{if(signedIn&&page==='logs')loadLog();else if(signedIn&&settingsPage())loadPlaybackSettings();},2000);
}
