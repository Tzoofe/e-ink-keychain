#pragma once
// Upload page served by the ESP32. All image decoding and dithering runs in the browser,
// so the board only receives ready-made 1-bit frames.
//
// Payload sent to POST /upload (little endian):
//   "EPA1" | uint16 frameCount | uint16 delayMs[frameCount] | frames (3904 bytes each)
// Each frame is 250x122, 32 bytes per row, MSB first, bit 1 = black.

static const char PAGE[] = R"EPD(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>E-paper</title>
<style>
body{font-family:system-ui,sans-serif;max-width:560px;margin:24px auto;padding:0 16px;color:#222}
h1{font-size:1.3rem}
#drop{border:2px dashed #999;border-radius:8px;padding:24px;text-align:center;cursor:pointer}
#drop.over{background:#eef}
canvas{display:block;max-width:100%;image-rendering:pixelated;border:1px solid #333;margin:14px 0;background:#fff}
label{display:block;margin:8px 0}
button{font-size:1rem;padding:8px 16px;margin:6px 8px 0 0}
#status{margin-top:12px;color:#555;min-height:1.2em}
</style></head><body>
<h1>E-paper image upload</h1>
<div id="drop">Drop a JPG, PNG or GIF here, or click to choose
  <input id="file" type="file" accept="image/*" hidden></div>
<canvas id="preview" width="250" height="122"></canvas>
<label>Orientation <select id="orient">
  <option value="auto">Auto (portrait for tall images)</option>
  <option value="landscape">Landscape</option>
  <option value="left">Portrait, image top at screen's left edge</option>
  <option value="right">Portrait, image top at screen's right edge</option></select></label>
<label>Fit <select id="fit">
  <option value="contain">Show whole image</option>
  <option value="cover">Fill screen and crop</option>
  <option value="stretch">Stretch</option></select></label>
<label><input id="dither" type="checkbox" checked> Dither (better for photos)</label>
<label>Brightness threshold <input id="threshold" type="range" min="0" max="255" value="128"></label>
<label><input id="invert" type="checkbox"> Invert</label>
<button id="send" disabled>Send to screen</button><button id="stop">Stop animation</button>
<div id="status"></div>
<script>
const W=250,H=122,ROW=Math.ceil(W/8),MAX_FRAMES=300;
const $=id=>document.getElementById(id);
const pctx=$('preview').getContext('2d');
let source=[];   // decoded frames: {img, delay}
let frames=[];   // converted frames: {bits, delay}
let anim=null;
const status=t=>$('status').textContent=t;

$('drop').onclick=()=>$('file').click();
$('file').onchange=e=>{if(e.target.files[0])load(e.target.files[0]);};
$('drop').ondragover=e=>{e.preventDefault();$('drop').classList.add('over');};
$('drop').ondragleave=()=>$('drop').classList.remove('over');
$('drop').ondrop=e=>{e.preventDefault();$('drop').classList.remove('over');
  if(e.dataTransfer.files[0])load(e.dataTransfer.files[0]);};
['orient','fit','dither','threshold','invert'].forEach(id=>$(id).oninput=convert);
$('send').onclick=send;
$('stop').onclick=async()=>{try{status(await (await fetch('/stop',{method:'POST'})).text());}
  catch(e){status('Stop failed: '+e.message);}};

async function load(file){
  status('Loading '+file.name+'...');
  try{
    const b=new Uint8Array(await file.arrayBuffer());
    if(b[0]===0x47&&b[1]===0x49&&b[2]===0x46) source=decodeGif(b);
    else source=[{img:await createImageBitmap(file),delay:0}];
    if(source.length>MAX_FRAMES){   // keep evenly spaced frames, stretch their delays
      const step=source.length/MAX_FRAMES;
      source=Array.from({length:MAX_FRAMES},(_,i)=>({img:source[Math.floor(i*step)].img,
        delay:Math.round(source[Math.floor(i*step)].delay*step)}));
    }
    convert();
    $('send').disabled=false;
  }catch(err){status('Could not read image: '+err.message);}
}

// Pick the layout: landscape (250x122) or portrait (122x250, rotated onto the screen).
function layoutFor(img){
  const o=$('orient').value;
  if(o==='auto')return img.height>img.width?'left':'landscape';
  return o;
}

function convert(){
  if(!source.length)return;
  const fit=$('fit').value,dither=$('dither').checked,thr=+$('threshold').value,inv=$('invert').checked;
  const layout=layoutFor(source[0].img);
  const vw=layout==='landscape'?W:H,vh=layout==='landscape'?H:W;   // upright view size
  const c=document.createElement('canvas');c.width=vw;c.height=vh;
  const ctx=c.getContext('2d',{willReadFrequently:true});
  ctx.imageSmoothingQuality='high';
  frames=source.map(f=>{
    ctx.fillStyle='#fff';ctx.fillRect(0,0,vw,vh);
    const iw=f.img.width,ih=f.img.height;let dw=vw,dh=vh;
    if(fit!=='stretch'){const s=(fit==='contain'?Math.min:Math.max)(vw/iw,vh/ih);dw=iw*s;dh=ih*s;}
    ctx.drawImage(f.img,(vw-dw)/2,(vh-dh)/2,dw,dh);
    return {bits:toMono(ctx.getImageData(0,0,vw,vh).data,vw,vh,dither,thr,inv),w:vw,h:vh,layout,delay:f.delay};
  });
  playPreview();
  status((frames.length===1?'1 image ready':frames.length+' frames ready (animation)')+
    (layout==='landscape'?'':', portrait'));
}

// Grayscale, then threshold with optional Floyd-Steinberg dithering. Returns 1 = black.
function toMono(d,w,h,dither,thr,inv){
  const g=new Float32Array(w*h),bits=new Uint8Array(w*h);
  for(let i=0;i<w*h;i++){g[i]=0.299*d[i*4]+0.587*d[i*4+1]+0.114*d[i*4+2];if(inv)g[i]=255-g[i];}
  for(let y=0;y<h;y++)for(let x=0;x<w;x++){
    const i=y*w+x,v=g[i],black=v<thr;bits[i]=black?1:0;
    if(!dither)continue;
    const err=v-(black?0:255);
    if(x+1<w)g[i+1]+=err*7/16;
    if(y+1<h){if(x>0)g[i+w-1]+=err*3/16;g[i+w]+=err*5/16;if(x+1<w)g[i+w+1]+=err/16;}
  }
  return bits;
}

// Preview shows the image upright, the way it reads once the screen is turned.
function playPreview(){
  clearTimeout(anim);let i=0;
  const cv=$('preview');cv.width=frames[0].w;cv.height=frames[0].h;cv.style.width=(frames[0].w*2)+'px';
  const step=()=>{
    const f=frames[i],img=pctx.createImageData(f.w,f.h);
    for(let k=0;k<f.w*f.h;k++){const v=f.bits[k]?0:255;img.data.set([v,v,v,255],k*4);}
    pctx.putImageData(img,0,0);
    const d=Math.max(f.delay,100);i=(i+1)%frames.length;
    if(frames.length>1)anim=setTimeout(step,d);
  };
  step();
}

// Is screen pixel (sx,sy) black? Portrait views are rotated 90 degrees onto the 250x122 screen.
function screenPixel(f,sx,sy){
  if(f.layout==='landscape')return f.bits[sy*f.w+sx];
  if(f.layout==='left')return f.bits[sx*f.w+(f.w-1-sy)];   // view top -> screen left edge
  return f.bits[(f.h-1-sx)*f.w+sy];                        // view top -> screen right edge
}

async function send(){
  const n=frames.length,buf=new Uint8Array(6+2*n+n*ROW*H),dv=new DataView(buf.buffer);
  buf.set([69,80,65,49],0);dv.setUint16(4,n,true);
  frames.forEach((f,k)=>dv.setUint16(6+2*k,Math.min(f.delay,65535),true));
  let off=6+2*n;
  for(const f of frames){
    for(let y=0;y<H;y++)for(let x=0;x<W;x++)if(screenPixel(f,x,y))buf[off+y*ROW+(x>>3)]|=0x80>>(x&7);
    off+=ROW*H;
  }
  const fd=new FormData();fd.append('data',new Blob([buf]),'frames.bin');
  status('Sending '+Math.round(buf.length/1024)+' KB...');$('send').disabled=true;
  try{const r=await fetch('/upload',{method:'POST',body:fd});status(await r.text());}
  catch(e){status('Send failed: '+e.message);}
  $('send').disabled=false;
}

// Minimal GIF decoder: returns every frame fully composited, with its delay in ms.
function decodeGif(b){
  let p=6;const u16=()=>{const v=b[p]|(b[p+1]<<8);p+=2;return v;};
  const gw=u16(),gh=u16(),pk=b[p++];p+=2;
  let gct=null;if(pk&0x80){const n=2<<(pk&7);gct=b.subarray(p,p+3*n);p+=3*n;}
  const comp=new Uint8ClampedArray(gw*gh*4),out=[];
  let delay=100,disposal=0,trans=-1;
  const subBlocks=()=>{const parts=[];let len=0;
    for(let n=b[p++];n;n=b[p++]){parts.push(b.subarray(p,p+n));len+=n;p+=n;}
    const d=new Uint8Array(len);let o=0;for(const s of parts){d.set(s,o);o+=s.length;}return d;};
  while(p<b.length){
    const t=b[p++];
    if(t===0x3B)break;
    if(t===0x21){
      const label=b[p++];
      if(label===0xF9){p++;const f=b[p++];disposal=(f>>2)&7;delay=(b[p]|(b[p+1]<<8))*10;p+=2;
        trans=(f&1)?b[p]:-1;p+=2;}
      else subBlocks();
    }else if(t===0x2C){
      const fx=u16(),fy=u16(),fw=u16(),fh=u16(),fp=b[p++];
      let ct=gct;if(fp&0x80){const n=2<<(fp&7);ct=b.subarray(p,p+3*n);p+=3*n;}
      const rows=(fp&0x40)?interlaceRows(fh):null;
      const minSize=b[p++],idx=lzw(minSize,subBlocks(),fw*fh);
      const saved=disposal===3?comp.slice():null;
      for(let r=0;r<fh;r++){
        const y=fy+(rows?rows[r]:r);if(y>=gh)continue;
        for(let x=0;x<fw;x++){
          const X=fx+x,c=idx[r*fw+x];
          if(X>=gw||c===trans||!ct||c*3>=ct.length)continue;
          const o=(y*gw+X)*4;comp[o]=ct[c*3];comp[o+1]=ct[c*3+1];comp[o+2]=ct[c*3+2];comp[o+3]=255;
        }
      }
      const cv=document.createElement('canvas');cv.width=gw;cv.height=gh;
      cv.getContext('2d').putImageData(new ImageData(comp.slice(),gw,gh),0,0);
      out.push({img:cv,delay:delay<20?100:delay});
      if(disposal===2){for(let y=fy;y<Math.min(fy+fh,gh);y++)
        comp.fill(0,(y*gw+fx)*4,(y*gw+Math.min(fx+fw,gw))*4);}
      else if(saved)comp.set(saved);
      delay=100;disposal=0;trans=-1;
    }else break;
  }
  if(!out.length)throw new Error('no frames found in GIF');
  return out;
}
function interlaceRows(h){const rows=[];
  for(const [s,st] of [[0,8],[4,8],[2,4],[1,2]])for(let y=s;y<h;y+=st)rows.push(y);return rows;}
function lzw(minSize,data,count){
  const clear=1<<minSize,eoi=clear+1,prefix=new Uint16Array(4096),suffix=new Uint8Array(4096),
    stack=new Uint8Array(4097),out=new Uint8Array(count);
  for(let i=0;i<clear;i++)suffix[i]=i;
  let size=minSize+1,mask=(1<<size)-1,next=eoi+1,old=-1,first=0,bits=0,datum=0,pos=0,op=0;
  while(op<count){
    while(bits<size){if(pos>=data.length)return out;datum|=data[pos++]<<bits;bits+=8;}
    let code=datum&mask;datum>>=size;bits-=size;
    if(code===clear){size=minSize+1;mask=(1<<size)-1;next=eoi+1;old=-1;continue;}
    if(code===eoi)break;
    if(old===-1){out[op++]=suffix[code];old=first=code;continue;}
    const inCode=code;let sp=0;
    if(code>=next){stack[sp++]=first;code=old;}
    while(code>=clear){stack[sp++]=suffix[code];code=prefix[code];}
    first=suffix[code];stack[sp++]=first;
    if(next<4096){prefix[next]=old;suffix[next]=first;next++;
      if((next&mask)===0&&next<4096){size++;mask=(1<<size)-1;}}
    while(sp>0&&op<count)out[op++]=stack[--sp];
    old=inCode;
  }
  return out;
}
</script></body></html>)EPD";
