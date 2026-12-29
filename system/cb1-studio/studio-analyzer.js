/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';

// CIE 1931 2° observer, CIE 018:2019 Table 6 (https://doi.org/10.25039/CIE.DS.xvudnb9b).
const spectralLocus = [
  [0.1741,0.0050],[0.1740,0.0050],[0.1738,0.0049],[0.1736,0.0049],[0.1733,0.0048],[0.1730,0.0048],[0.1726,0.0048],
  [0.1721,0.0048],[0.1714,0.0051],[0.1703,0.0058],[0.1689,0.0069],[0.1669,0.0086],[0.1644,0.0109],[0.1611,0.0138],
  [0.1566,0.0177],[0.1510,0.0227],[0.1440,0.0297],[0.1355,0.0399],[0.1241,0.0578],[0.1096,0.0868],[0.0913,0.1327],
  [0.0687,0.2007],[0.0454,0.2950],[0.0235,0.4127],[0.0082,0.5384],[0.0039,0.6548],[0.0139,0.7502],[0.0389,0.8120],
  [0.0743,0.8338],[0.1142,0.8262],[0.1547,0.8059],[0.1929,0.7816],[0.2296,0.7543],[0.2658,0.7243],[0.3016,0.6923],
  [0.3374,0.6588],[0.3731,0.6245],[0.4087,0.5896],[0.4441,0.5547],[0.4788,0.5202],[0.5125,0.4866],[0.5448,0.4544],
  [0.5752,0.4242],[0.6029,0.3965],[0.6270,0.3725],[0.6482,0.3514],[0.6658,0.3340],[0.6801,0.3197],[0.6915,0.3083],
  [0.7006,0.2993],[0.7079,0.2920],[0.7140,0.2859],[0.7190,0.2809],[0.7230,0.2769],[0.7260,0.2740],[0.7283,0.2717],
  [0.7300,0.2700],[0.7311,0.2689],[0.7320,0.2680],[0.7327,0.2673],[0.7334,0.2666],[0.7340,0.2660],[0.7344,0.2656],
  [0.7346,0.2654],[0.7347,0.2653],
];
const cieGamuts = [
  [null,[.2,3.8],[[.64,.33],[.30,.60],[.15,.06]]],
  ['#ffe2bb',[5,4.5],[[.68,.32],[.265,.69],[.15,.06]]],
  ['#d5ecff',[],[[.708,.292],[.170,.797],[.131,.046]]]
];
const pqLinear = Float64Array.from({length:1024},(_,code)=>{
  const p=(code/1023)**(32/2523);
  return (Math.max(0,p-3424/4096)/(2413/128-2392/128*p))**(16384/2610);
});

function studioRgbRaster(scope) {
  return scope?.rgbSamples ? new DataView(Uint8Array.from(
    atob(scope.rgbSamples),char=>char.charCodeAt(0)).buffer) : null;
}

function studioCieMatrix(scope) {
  const matrix=scope?.rgbToXyz;
  return Array.isArray(matrix) && matrix.length===9 && matrix.every(Number.isFinite) &&
    matrix[3]+matrix[4]+matrix[5]>0 ? matrix : null;
}

function ciePoint(code,matrix) {
  const r=pqLinear[code&1023], g=pqLinear[(code>>10)&1023], b=pqLinear[code>>20];
  const X=matrix[0]*r+matrix[1]*g+matrix[2]*b;
  const Y=matrix[3]*r+matrix[4]*g+matrix[5]*b;
  const Z=matrix[6]*r+matrix[7]*g+matrix[8]*b;
  const sum=X+Y+Z;
  return sum>0 ? [X/sum,Y/sum] : null;
}

// Render the fixed reference field once. Measured points use the frame's RGB to XYZ matrix.
function cieReference() {
  const ref=document.createElement('canvas');
  ref.width=256;ref.height=288;
  const ctx=ref.getContext('2d');
  const img=ctx.createImageData(ref.width,ref.height);
  for (let i=0;i<img.data.length;i+=4) {
    const x=(i/4%ref.width+.5)/320, y=.9-(Math.floor(i/4/ref.width)+.5)/320, z=1-x-y;
    const rgb=[3.2406*x-1.5372*y-.4986*z,-.9689*x+1.8758*y+.0415*z,.0557*x-.204*y+1.057*z];
    const max=Math.max(...rgb,.001);
    for(let k=0;k<3;k++)img.data[i+k]=18+200*Math.sqrt(Math.max(0,rgb[k])/max);
    img.data[i+3]=255;
  }
  ctx.putImageData(img,0,0);
  return ref;
}

function drawCiePlot({ctx,width,top,bottom},scope,colours,reference) {
  const maxX=.8, maxY=.9;
  const scale=Math.min((width-48)/maxX,(bottom-top)/maxY);
  if(scale<=0)return;
  const origin=(width-maxX*scale)/2;
  const x=value=>origin+value*scale, y=value=>bottom-value*scale;
  ctx.strokeStyle=colours.grid;
  ctx.fillStyle=colours.text;
  ctx.lineWidth=1;
  for(let i=0;i<=9;i++){
    const tick=i/10;
    ctx.beginPath();ctx.moveTo(x(0),y(tick));ctx.lineTo(x(maxX),y(tick));ctx.stroke();
    if(i%4===0){
      ctx.textAlign='right';ctx.fillText(String(tick),x(0)-5,y(tick)+3);
    }
    if(i>8)continue;
    ctx.beginPath();ctx.moveTo(x(tick),y(0));ctx.lineTo(x(tick),y(maxY));ctx.stroke();
    if(i%4===0){
      ctx.textAlign='center';ctx.fillText(String(tick),x(tick),y(0)+13);
    }
  }
  ctx.textAlign='left';
  ctx.fillText('x',x(maxX)+15,y(0)+13);
  ctx.fillText('y',x(0)-22,y(maxY)+3);

  function outline(points,colour,dash) {
    ctx.beginPath();
    points.forEach(([a,b],i)=>i ? ctx.lineTo(x(a),y(b)) : ctx.moveTo(x(a),y(b)));
    ctx.closePath();
    ctx.save();
    if (dash) {
      ctx.lineJoin='round';
      ctx.lineCap='round';
      ctx.setLineDash(dash);
      ctx.lineWidth=2.4;
      ctx.strokeStyle=colours.background;
      ctx.stroke();
      ctx.lineWidth=1.25;
    }
    ctx.strokeStyle=colour;
    ctx.stroke();
    ctx.restore();
  }

  ctx.save();
  outline(spectralLocus,colours.text);
  ctx.clip();
  ctx.drawImage(reference,x(0),y(maxY),maxX*scale,maxY*scale);
  ctx.restore();
  const matrix=studioCieMatrix(scope);
  const samples=matrix && studioRgbRaster(scope);
  if(samples && samples.byteLength%4===0){
    // Accumulate at a fixed chromaticity resolution, independent of canvas size.
    const bins=128, rows=144, hits=new Uint16Array(bins*rows);
    for(let i=0;i<samples.byteLength;i+=4){
      const packed=samples.getUint32(i,true);
      if(packed<=1 || packed>0x40000000)continue;
      const point=ciePoint(packed-1,matrix);
      if(!point || point[0]<0 || point[0]>=maxX || point[1]<0 || point[1]>=maxY)continue;
      ++hits[Math.floor(point[1]*160)*bins+Math.floor(point[0]*160)];
    }
    const size=Math.max(1.25,scale/160);
    for(let i=0;i<hits.length;i++){
      if(!hits[i])continue;
      const cx=(i%bins+.5)/160, cy=(Math.floor(i/bins)+.5)/160;
      ctx.fillStyle=colours.background;
      ctx.globalAlpha=Math.min(.97,.46+.18*Math.log2(hits[i]));
      ctx.fillRect(x(cx)-size/2,y(cy)-size/2,size,size);
    }
    ctx.globalAlpha=1;
  }
  for(const [colour,dash,points] of cieGamuts)outline(points,colour ?? colours.output,dash);
  const cx=x(.3127),cy=y(.329);
  ctx.beginPath();ctx.moveTo(cx-5,cy);ctx.lineTo(cx+5,cy);ctx.moveTo(cx,cy-5);ctx.lineTo(cx,cy+5);
  ctx.strokeStyle=colours.background;ctx.lineWidth=2.5;ctx.stroke();
  ctx.strokeStyle='#fff';ctx.lineWidth=1.5;ctx.stroke();
}

if(typeof module==='object')module.exports={ciePoint,studioCieMatrix};

function connectVideoAnalyzer(api, visible, translate, preview, selection) {
  const byId = id => document.getElementById(id);
  const panel = byId('video-analyzer');
  if (!panel) return;
  const body = byId('analyzer-body');
  const statusBar = byId('analyzer-readings');
  const controls = byId('analyzer-window-controls');
  const toggles = [byId('analyzer-toggle'), byId('analyzer-chevron')];
  const status = byId('analyzer-status');
  const histogram = byId('analyzer-histogram');
  const waveform = byId('analyzer-waveform');
  const chromaticity = byId('analyzer-chromaticity');
  let reference;
  const histogramScale = byId('analyzer-histogram-scale');
  const scopeDomain = byId('analyzer-domain');
  const waveformView = byId('waveform-view');
  const scopeUnit = byId('analyzer-scope-unit');
  const traceColours = [[255,46,40],[42,248,80],[60,96,255]];
  // Reproject measured luminance to the 100-nit BT.1886 reference signal.
  const sdrLevels = pqLinear.map(linear=>Math.min(1,(100*linear)**(1/2.4)));
  const density = document.createElement('canvas');
  const densityContext = density.getContext('2d');
  const timeline = byId('analyzer-history');
  const overlay = byId('analyzer-overlay');
  const maskButtons = [byId('analyzer-highlight-mask'),byId('analyzer-shadow-mask')];
  let clipping = null;
  let maskTime = 0;
  const freeze = byId('analyzer-freeze');
  const live = byId('analyzer-live');
  const resize = new ResizeObserver(draw);
  for (const canvas of [histogram, timeline, waveform, chromaticity]) resize.observe(canvas);

  let running = false, frozen = false, pending = false;
  let cieDomain='output', last={};
  let sequence = '0', context = '', selectionKey = '', owner = '', points = [];
  let timer = 0, epoch = 0;
  let colours;
  function chartColours() {
    const style = getComputedStyle(panel);
    const value = name => style.getPropertyValue(name).trim();
    const source = value('--scope-input'), output = value('--scope-output');
    // Density is written to ImageData in RGB bytes. CSS defines both traces in hex.
    const rgb = hex => [1,3,5].map(i => parseInt(hex.slice(i,i+2),16));
    return {source, output, sourceRGB:rgb(source), outputRGB:rgb(output),
      background:value('--bg'), grid:value('--scope-grid'), text:value('--muted'),
      palette:document.documentElement.dataset.palette};
  }
  const nits = (value,decimals=0) => value>=0 ?
    value.toLocaleString(document.documentElement.lang,{maximumFractionDigits:decimals}) : '—';

  function viewport(canvas) {
    const {width,height} = canvas.getBoundingClientRect();
    if (!width || !height) return null;
    const px = window.devicePixelRatio || 1;
    const pixelWidth = Math.round(width * px), pixelHeight = Math.round(height * px);
    if (canvas.width !== pixelWidth) canvas.width = pixelWidth;
    if (canvas.height !== pixelHeight) canvas.height = pixelHeight;
    const ctx = canvas.getContext('2d');
    ctx.setTransform(px,0,0,px,0,0);
    ctx.clearRect(0,0,width,height);
    ctx.lineWidth=1;
    ctx.font = (width >= 286 ? '13px ' : '11px ') + getComputedStyle(canvas).fontFamily;
    ctx.fillStyle = colours.text;
    return {ctx,width,left:width>=286?40:35,right:width-8,top:8,bottom:height-23};
  }

  function grid(plot,label,y) {
    const {ctx,left,right} = plot;
    ctx.strokeStyle = colours.grid;
    ctx.beginPath(); ctx.moveTo(left,y); ctx.lineTo(right,y); ctx.stroke();
    ctx.fillStyle = colours.text; ctx.textAlign = 'right'; ctx.fillText(label,left-5,y+3);
  }

  function setStatus(message) {
    status.textContent = message ? translate(message) : '';
    status.hidden = !message;
  }

  function pqSignal(nits) {
    const p = (nits / 10000) ** (2610 / 16384);
    return ((3424 / 4096 + 2413 / 128 * p) / (1 + 2392 / 128 * p)) ** (2523 / 32);
  }

  function drawDensity(plot, bins, columns, width, left, limit, colour) {
    if (!columns || bins.length%columns) return;
    if (density.width!==columns) density.width=columns;
    const rows = bins.length / density.width;
    if (!rows) return;
    if (density.height !== rows) density.height = rows;
    const image = densityContext.createImageData(density.width,rows);
    for (let i=0; i<bins.length; ++i) {
      if (!bins[i]) continue;
      const j = ((rows-1-Math.floor(i/density.width))*density.width + i%density.width)*4;
      image.data.set(colour,j);
      // Resolve density before blending channels. Adding overlapping marks
      // directly on the chart saturates even moderately dense RGB traces.
      image.data[j+3] = Math.round(236*(1-Math.exp(-.45*bins[i])));
    }
    densityContext.putImageData(image,0,0);
    plot.ctx.drawImage(density,0,rows*(1-limit),density.width,rows*limit,
                      left,plot.top,width,plot.bottom-plot.top);
  }

  function signal() {
    return preview().signals?.[waveformDomain()];
  }

  const waveformDomain = () => last.output || !last.input ? 'output' : 'input';

  function drawRgbTrace(plot, raster, columns, channel, start, width, limit, sdr, lumaWeights) {
    const {ctx,top,bottom} = plot;
    const px=window.devicePixelRatio || 1;
    const rows=Math.max(2,Math.round((bottom-top)*px));
    const hits=new Uint16Array(columns*rows);
    for(let i=0;i<raster.byteLength/4;++i){
      const packed=raster.getUint32(i*4,true);
      if(!packed)continue;
      const code=packed-1;
      const level=channel<0 ? lumaWeights[0]*sdrLevels[code&1023]+
        lumaWeights[1]*sdrLevels[(code>>10)&1023]+lumaWeights[2]*sdrLevels[code>>20] :
        sdr ? sdrLevels[(code>>(10*channel))&1023] : ((code>>(10*channel))&1023)/1023;
      if(level>limit)continue;
      const row=Math.min(rows-1,Math.round((1-level/limit)*(rows-1)));
      ++hits[(rows-1-row)*columns+i%columns];
    }
    drawDensity(plot,hits,columns,width,start,1,channel<0?[212,229,233]:traceColours[channel]);
  }

  function drawWaveform(plot, sdr, gamut) {
    const {ctx,left,right,top,bottom} = plot;
    const width=right-left;
    const peak=Number(byId('analyzer-scale').value);
    const limit=sdr?1:Math.round(pqSignal(peak)*1023)/1023;
    if(sdr){
      for(const level of [0,25,50,75,100])grid(plot,String(level),bottom-(bottom-top)*level/100);
    }else{
      const y=value=>bottom-(bottom-top)*pqSignal(value)/pqSignal(peak);
      grid(plot,nits(peak),top);
      let lastY=top;
      for(const tick of [10000,4000,2000,1000,400,200,100,20,1,.1,0]){
        if(tick>=peak || y(tick)-lastY<15 || (tick && bottom-y(tick)<15))continue;
        lastY=y(tick);
        grid(plot,nits(tick),lastY);
      }
    }
    ctx.strokeStyle=colours.grid;
    for(let i=0;i<=4;i++){
      const x=left+i*width/4;
      ctx.beginPath();ctx.moveTo(x,top);ctx.lineTo(x,bottom);ctx.stroke();
    }
    const scope=last[waveformDomain()];
    const view=waveformView.value;
    const raster=studioRgbRaster(scope);
    const columns=scope?.rgbWidth;
    const usable=raster && columns>0 && raster.byteLength%(4*columns)===0;
    ctx.save();
    ctx.beginPath();
    ctx.rect(left,top,width,bottom-top+1);
    ctx.clip();
    if(view==='luma'){
      if(sdr && usable){
        const weights=gamut==='BT.2020'?[.2627,.678,.0593]:[.2126,.7152,.0722];
        drawRgbTrace(plot,raster,columns,-1,left,width,limit,sdr,weights);
      }else if(!sdr && scope?.waveform){
        drawDensity(plot,scope.waveform,scope.waveformWidth,width,left,limit,
                    waveformDomain()==='input' ? colours.sourceRGB : colours.outputRGB);
      }
    }else if(view==='parade'){
      const gap=8,channelWidth=(width-2*gap)/3;
      for(let channel=0;channel<3;++channel){
        const start=left+channel*(channelWidth+gap);
        if(usable)drawRgbTrace(plot,raster,columns,channel,start,channelWidth,limit,sdr);
        if(channel){
          ctx.strokeStyle=colours.grid;
          ctx.beginPath();
          ctx.moveTo(start-gap/2,top);
          ctx.lineTo(start-gap/2,bottom);
          ctx.stroke();
        }
      }
    }else if(usable){
      ctx.globalCompositeOperation='lighter';
      ctx.globalAlpha=.91;
      for(let channel=0;channel<3;++channel)
        drawRgbTrace(plot,raster,columns,channel,left,width,limit,sdr);
    }
    ctx.restore();

    if(view==='parade'){
      const gap=8,channelWidth=(width-2*gap)/3;
      ctx.textAlign='center';
      for(const [channel,letter] of ['R','G','B'].entries()){
        ctx.fillStyle='rgb('+traceColours[channel].join(',')+')';
        ctx.fillText(letter,left+channel*(channelWidth+gap)+channelWidth/2,bottom+13);
      }
    }else{
      ctx.fillStyle=colours.text;
      ctx.textAlign='left';ctx.fillText('0%',left,bottom+13);
      ctx.textAlign='center';ctx.fillText('50%',left+width/2,bottom+13);
      ctx.textAlign='right';ctx.fillText('100%',right,bottom+13);
    }
  }

  // Use the same linear nit scale for bars, peaks and ticks. Keep samples above the
  // selected range in the denominator so zooming never changes pixel percentages.
  function drawHistogram() {
    const plot=viewport(histogram);
    if (!plot) return;
    const {ctx,left,right,bottom}=plot;
    const top=plot.top+13, width=right-left;
    const count=Math.max(1,Math.floor(width/3));
    const limit=Number(histogramScale.value);
    const x=n=>left+width*n/limit;
    const traces=[];
    let maximum=0;
    for (const [source,colour] of [[last.input,colours.source],[last.output,colours.output]]) {
      if (!source?.histogram) continue;
      const bins=new Float64Array(count);
      const total=source.histogram.reduce((a,b)=>a+b,0);
      if (!total) continue;
      const lastCode=Math.round(pqSignal(limit)*1023);
      source.histogram.forEach((value,i)=>{
        const nit=pqLinear[i]*10000;
        if (!value || i>lastCode) return;
        const column=Math.min(count-1,Math.floor(nit*count/limit));
        bins[column]+=100*value/total;
        maximum=Math.max(maximum,bins[column]);
      });
      traces.push({colour,bins,peak:source.peak});
    }
    const scale=Math.min(100,Math.max(10,Math.ceil(maximum/10)*10));
    const y=n=>bottom-(bottom-top)*n/scale;
    for (const tick of [0,scale/2,scale]) grid(plot,tick+'%',y(tick));
    ctx.fillStyle=colours.text;
    const divisions=width>340?4:2;
    ctx.strokeStyle=colours.grid;
    for(let i=1;i<divisions;i++){
      const mark=x(limit*i/divisions);
      ctx.beginPath();ctx.moveTo(mark,top);ctx.lineTo(mark,bottom);ctx.stroke();
    }
    for (let i=0;i<=divisions;i++) {
      ctx.textAlign=i===0?'left':i===divisions?'right':'center';
      ctx.fillText(nits(limit*i/divisions),x(limit*i/divisions),bottom+13);
    }
    for (const {colour,bins} of traces.slice().reverse()) {
      if (colour===colours.output || traces.length===1) {
        ctx.fillStyle=colour+'c9';
        bins.forEach((n,i)=>{ if(n)ctx.fillRect(left+i*width/count,y(n),width/count-1,bottom-y(n)); });
      }
      ctx.beginPath();
      bins.forEach((n,i)=>ctx.lineTo(left+(i+.5)*width/count,y(n)));
      ctx.lineWidth=1.6;
      ctx.strokeStyle=colour;ctx.stroke();
    }
    // Move only the captions when peaks coincide, never the measured positions.
    const marks=traces.filter(t=>t.peak>=0 && t.peak<=limit).sort((a,b)=>a.peak-b.peak);
    ctx.font='600 '+ctx.font;
    let next=left;
    for (const mark of marks) {
      mark.label=nits(Math.round(mark.peak));
      mark.width=ctx.measureText(mark.label).width;
      mark.start=Math.max(next,x(mark.peak)-mark.width/2);
      next=mark.start+mark.width+7;
    }
    next=right;
    ctx.textAlign='left';
    for (const mark of marks.reverse()) {
      const px=x(mark.peak);
      mark.start=Math.min(mark.start,next-mark.width);
      next=mark.start-7;
      ctx.fillStyle=ctx.strokeStyle=mark.colour;
      ctx.fillText(mark.label,mark.start,top-8);
      ctx.lineWidth=1;ctx.setLineDash([3,3]);
      ctx.beginPath();ctx.moveTo(px,top);ctx.lineTo(px,bottom);ctx.stroke();ctx.setLineDash([]);
      ctx.beginPath();ctx.moveTo(px-4,top-5);ctx.lineTo(px+4,top-5);ctx.lineTo(px,top+1);ctx.fill();
    }
  }

  function drawHistory() {
    const plot=viewport(timeline);
    if (!plot) return;
    const {ctx,left,top,bottom}=plot;
    // A fixed four-digit gutter keeps the time axis still as the peaks change.
    ctx.save();
    ctx.font='600 '+ctx.font;
    const labelWidth=Math.ceil(ctx.measureText('8888').width);
    ctx.restore();
    const right=plot.right-labelWidth-7;
    const horizon=5, width=right-left;
    const end=points.at(-1)?.seconds;
    const limit=Number(byId('analyzer-scale').value);
    const x=t=>right-(end-t)*width/horizon;
    const y=n=>bottom-Math.min(1,n/limit)*(bottom-top);
    ctx.lineWidth=1;ctx.strokeStyle=colours.grid;
    for(let i=1;i<=horizon;i++){
      const tick=right-i*width/horizon;
      ctx.beginPath();ctx.moveTo(tick,top);ctx.lineTo(tick,bottom);ctx.stroke();
    }
    for (const value of [0,limit/2,limit]) grid({...plot,right},nits(value),y(value));
    ctx.fillStyle=colours.text;
    for (let i=0;i<=horizon;i++) {
      if (width<240 && i!==0 && i!==horizon && i!==3) continue;
      ctx.textAlign=i===0?'right':i===horizon?'left':'center';
      ctx.fillText(i?'−'+i+'s':translate('Now'),right-i*width/horizon,bottom+13);
    }
    if (!Number.isFinite(end)) return;
    const shown=points.filter(p=>p.seconds<=end && end-p.seconds<=horizon);
    const labels=[];
    for (const [field,colour] of [['peak',colours.source],['output',colours.output]]) {
      ctx.beginPath();ctx.strokeStyle=colour;ctx.lineWidth=1.6;
      let previous=null;
      for (const point of shown) {
        if (!(point[field]>=0)) {previous=null;continue;}
        const adjacent=previous && point.seconds-previous.seconds<.25 && BigInt(point.picture)===BigInt(previous.picture)+1n;
        if (adjacent) ctx.lineTo(x(point.seconds),y(point[field]));
        else ctx.moveTo(x(point.seconds),y(point[field]));
        previous=point;
      }
      ctx.stroke();
      if (previous) {
        const pos=y(previous[field]);
        ctx.fillStyle=colour;ctx.beginPath();ctx.arc(right,pos,3.2,0,2*Math.PI);ctx.fill();
        labels.push({colour,value:previous[field],pos});
      }
    }
    labels.sort((a,b)=>a.pos-b.pos);
    if (labels.length===2 && labels[1].pos-labels[0].pos<15) {
      labels[0].pos=Math.min(bottom-15,Math.max(top,(labels[0].pos+labels[1].pos-15)/2));
      labels[1].pos=labels[0].pos+15;
    }
    ctx.textAlign='right';
    ctx.font='600 '+ctx.font;
    for (const {colour,value,pos} of labels) {
      ctx.fillStyle=colour;
      const peak=Math.round(value).toLocaleString(document.documentElement.lang,{useGrouping:false});
      ctx.fillText(peak,plot.right,pos+4,labelWidth);
    }
  }

  function drawMask() {
    const {frame,picture,bars,show} = preview();
    const matching = show && clipping && clipping.picture===frame.picture &&
      clipping.key===[frame.generation,frame.stream,frame.selectionRevision,frame.id,frame.profileRevision].join(':');
    const active = maskButtons.map(b=>b.getAttribute('aria-pressed')==='true');
    overlay.hidden = !matching || !active.some(Boolean);
    const counts=last.counts;
    const percent=field=>counts?.valid ? nits(100*counts[field]/counts.valid,2)+'%' : '—';
    byId('analyzer-highlight-percent').textContent=percent('highlights');
    byId('analyzer-shadow-percent').textContent=percent('shadows');
    if(overlay.hidden || !picture.naturalHeight) return;
    const rect=picture.getBoundingClientRect();
    const parent=picture.parentElement.getBoundingClientRect();
    const scale=rect.height/picture.naturalHeight;
    overlay.style.top=(rect.top-parent.top+bars*scale)+'px';
    overlay.style.height=((picture.naturalHeight-bars*2)*scale)+'px';
    overlay.width=clipping.width;
    overlay.height=clipping.height;
    const ctx=overlay.getContext('2d');
    ctx.clearRect(0,0,overlay.width,overlay.height);
    for(let i=0;i<clipping.cells.length;i++){
      const index=Number(clipping.cells[i])-1;
      if(index<0 || !active[index]) continue;
      ctx.fillStyle=index===0?'#ff646ebb':'#699affbb';
      // The GLES scope raster starts at the bottom of the picture.
      const row = overlay.height - 1 - Math.floor(i / overlay.width);
      ctx.fillRect(i % overlay.width, row, 1, 1);
    }
  }

  function draw() {
    if (!running) return;
    if (colours?.palette !== document.documentElement.dataset.palette) colours = chartColours();
    drawHistogram();
    drawHistory();
    const wave=viewport(waveform), cie=viewport(chromaticity);
    const current=signal();
    const sdr=current?.format==='SDR';
    const domain=waveformDomain();
    scopeUnit.textContent=(sdr?'IRE':'nits')+' · '+translate(domain==='input'?'Input':'Output');
    if(wave) drawWaveform(wave,sdr,current?.gamut);
    if(cie) {
      const useInput=cieDomain==='input' || (!studioCieMatrix(last.output) && studioCieMatrix(last.input));
      scopeDomain.value=useInput?'input':'output';
      drawCiePlot(cie,last[scopeDomain.value],colours,reference ??= cieReference());
    }
    for(const key of ['input','output']) {
      for (const el of statusBar.querySelectorAll('.analyzer-'+key)) el.hidden=!last[key];
      byId('analyzer-'+key+'-peak').textContent=nits(last[key]?.peak,2);
      byId('analyzer-'+key+'-mean').textContent=nits(last[key]?.mean,1);
    }
    statusBar.hidden=!last.input && !last.output;
    drawMask();
  }

  function reset() {
    sequence='0'; context=''; points=[]; last={}; clipping=null;maskTime=0;
  }

  function resume() {
    if(!frozen)return;
    frozen=false;
    live.setAttribute('aria-pressed','true');
    freeze.setAttribute('aria-pressed','false');
  }

  let replacementTimer=0;
  function clearReplacement(){
    clearTimeout(replacementTimer);
    replacementTimer=0;
  }
  function syncSelection() {
    if(!running)return null;
    const choice=selection();
    const key=choice.hold?'editing':choice.key;
    if(key===selectionKey&&owner===choice.owner)return choice.hold?null:choice;
    const replace=choice.owner && owner===choice.owner && (last.input||last.output);
    selectionKey=key;
    owner=choice.owner;
    ++epoch;
    if(!replace)reset();
    resume();
    freeze.disabled=Boolean(choice.hold||!choice.matches||replace);
    if(!replace)clearReplacement();
    if(replace&&!choice.hold&&!replacementTimer){
      // A matching JPEG can arrive before the first measurement of its revision.
      replacementTimer=setTimeout(()=>{
        replacementTimer=0;
        reset();
        setStatus('Waiting for signal measurements');
        draw();
      },600);
    }else if(!replace){
      setStatus(choice.reason || 'Waiting for signal measurements');
      draw();
    }
    return choice.hold?null:choice;
  }

  async function poll() {
    if (!running || document.hidden || !visible()) return;
    const choice=syncSelection();
    if (!choice?.matches || frozen || pending) return;
    pending=true;
    const token=epoch;
    try {
      const {frame,show}=preview();
      const requestMask=show && frame?.picture && performance.now()-maskTime>260;
      if(requestMask) maskTime=performance.now();
      const rgb=waveformDomain()==='input' ? 'input' :
        cieDomain==='input' || (last.output && !studioCieMatrix(last.output)) ? 'both' : 'output';
      const result=await api('videoAnalyzer',{seq:sequence,rgb,
        ...(requestMask ? {picture:frame.picture} : {})});
      if(token!==epoch || !running || frozen || !choice.matches(result)) return;
      if(replacementTimer&&!result.input&&!result.output)return;
      clearReplacement();
      freeze.disabled=false;
      const key=[result.generation,result.stream,result.selectionRevision,result.id,result.profileRevision].join(':');
      if(key!==context){reset();context=key;}
      sequence=result.seq;
      if(result.clipping)clipping={...result.clipping,key};
      if(result.history.length){
        for (const p of result.history) {
          if (p.seconds<points.at(-1)?.seconds) points=[];
          points.push(p);
        }
        points=points.slice(-360);
      }
      if(result.input || result.output || result.history.length) last={input:result.input,output:result.output,counts:result.counts};
      setStatus(last.input || last.output ? choice.reason : 'Waiting for signal measurements');
      draw();
    } catch (error) {
      if(token===epoch){
        if(replacementTimer){clearReplacement();reset();draw();}
        setStatus('Analysis unavailable');
      }
    } finally {pending=false;}
  }

  function open(value) {
    if(value===running)return;
    ++epoch;
    running=value;
    body.hidden=statusBar.hidden=controls.hidden=!value;
    for(const toggle of toggles)toggle.setAttribute('aria-expanded',String(value));
    clearInterval(timer);
    clearReplacement();owner='';
    reset();overlay.hidden=true;
    if(!value)return;
    selectionKey='';
    setStatus('');
    frozen=false;
    live.setAttribute('aria-pressed','true');
    freeze.setAttribute('aria-pressed','false');
    draw();
    poll();
    timer=setInterval(poll,120);
  }

  for(const toggle of toggles)toggle.onclick=()=>open(!running);
  freeze.onclick=async ()=>{
    const choice=syncSelection();
    const {frame,show}=preview();
    if(frozen || !show || !choice?.matches?.(frame))return;
    const token=++epoch;
    frozen=true;
    live.setAttribute('aria-pressed','false'); freeze.setAttribute('aria-pressed','true');
    setStatus('');
    try {
      // The image can be newer than the last poll. Read through its exact serial
      // so the history, the scopes and the mask all freeze on the same frame.
      const match=await api('videoAnalyzer',{seq:'0',picture:frame.picture,freeze:true});
      if(token!==epoch) return;
      const key=[match.generation,match.stream,match.selectionRevision,match.id,match.profileRevision].join(':');
      const position=match.history.findIndex(point=>String(point.picture)===String(frame.picture));
      if(!choice.matches(match) || position<0 || (!match.input && !match.output) ||
         key!==[frame.generation,frame.stream,frame.selectionRevision,frame.id,frame.profileRevision].join(':'))
        throw new Error('No matching measurement');
      points=match.history.slice(0,position+1);
      last={input:match.input,output:match.output,counts:match.counts};
      clipping=match.clipping?{...match.clipping,key}:null;
      draw();
    } catch (error) {
      if(token===epoch){
        reset();
        setStatus('No matching measurement');
        draw();
      }
    }
  };
  live.onclick=()=>{
    if(!frozen) return;
    ++epoch;reset();resume();poll();
  };
  scopeDomain.onchange=()=>{cieDomain=scopeDomain.value;draw();poll();};
  waveformView.onchange=draw;
  histogramScale.onchange=draw;
  byId('analyzer-scale').onchange=draw;
  for(const button of maskButtons)button.onclick=()=>{
    button.setAttribute('aria-pressed',String(button.getAttribute('aria-pressed')!=='true'));
    drawMask();
  };
  return {close:()=>open(false),syncSelection,draw,holdsPreview:()=>running&&frozen&&visible(),
          refreshMask:()=>{if(running)drawMask();}};
}
