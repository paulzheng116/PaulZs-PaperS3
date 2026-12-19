// 锁屏壁纸的网页：电脑浏览器打开设备地址看到的就是它。整页内嵌在固件里，不连外网。
// 图片在浏览器里转成墨水屏风格（算法移植自 Nook 的 halftone-lab「壁纸抖动调参台」）：
// cover 裁切 → 亮度 → 黑白场 / Gamma → USM 锐化 → 暗部下限 / 高光保点 → 抖动（网点 / Bayer / FS / Atkinson / 阈值）。
// 锁屏顶上 240 高留白放时间，壁纸只占下面 540×720（正好 3:4）。
// 结果每像素 4 位（0 黑 … 15 白，高 4 位是左边的像素），共 194400 字节，原样传给设备。
// 接口：GET /api/wall（设备上现在的壁纸，没有时 404）、POST /api/wall（请求体就是那 194400 字节）、POST /api/wall/delete
// 预览画整块屏 540×960：顶上留白 + 壁纸；时间和滑轨（叠加层）的位置要和 lock.cpp 一致，只用来预览，不传上去。
#pragma once

static const char WALLPAPER_PAGE[] = R"PAGE(<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Paper S3 锁屏壁纸</title>
<style>
:root{--ink:#161616;--mid:#7a7a74;--line:#e2e2dc;--bg:#f7f7f3;--bad:#a8231c}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--ink);font:14px/1.5 -apple-system,BlinkMacSystemFont,"PingFang SC","Helvetica Neue",sans-serif;-webkit-font-smoothing:antialiased}
main{max-width:1120px;margin:0 auto;padding:36px 24px 64px;display:grid;grid-template-columns:minmax(0,1fr) 340px;gap:36px;align-items:start}
h1{font-size:26px;line-height:1.2;margin:0 0 4px;font-weight:600}
.sub{color:var(--mid);margin:0 0 20px}
#stage{position:sticky;top:20px;display:flex;flex-direction:column;align-items:center;gap:10px}
#cvwrap{background:#fff;border-radius:6px;box-shadow:0 0 0 1px var(--line),0 8px 30px rgba(0,0,0,.06);overflow:auto;max-width:100%}
#cv{display:block;image-rendering:pixelated;cursor:grab;touch-action:none}
#cv.drag{cursor:grabbing}
.meta{color:var(--mid);font-size:12px;font-variant-numeric:tabular-nums}
aside section{background:#fff;border-radius:14px;box-shadow:0 0 0 1px var(--line);padding:16px;margin-bottom:14px}
aside h2{font-size:12px;font-weight:600;color:var(--mid);letter-spacing:.04em;margin:0 0 10px}
button{font:inherit;border:1px solid #cfcfc8;background:#fff;color:var(--ink);border-radius:9px;padding:6px 12px;cursor:pointer;transition:background-color .12s ease-out,border-color .12s ease-out}
button:hover{border-color:#8f8f88}
button:active{background:#efefe8}
button.on{background:var(--ink);border-color:var(--ink);color:#fff}
button.pri{background:var(--ink);border-color:var(--ink);color:#fff;width:100%;padding:11px;font-size:15px;font-weight:600}
button.pri:disabled{opacity:.35;cursor:default}
button.bad{color:var(--bad)}
.btns{display:flex;flex-wrap:wrap;gap:6px}
.row{display:grid;grid-template-columns:72px 1fr 44px;align-items:center;gap:8px;margin:6px 0}
.row label{color:#444}
.row .v{text-align:right;color:var(--mid);font-size:12px;font-variant-numeric:tabular-nums}
.row select{grid-column:2 / 4}
.chk{display:flex;align-items:center;gap:6px;margin:6px 0;color:#444}
input[type=range]{width:100%;accent-color:var(--ink)}
select{font:inherit;padding:4px 6px;border-radius:8px;border:1px solid #cfcfc8;background:#fff}
details summary{cursor:pointer;color:var(--mid);font-size:12px;font-weight:600;letter-spacing:.04em;list-style:none}
details summary::before{content:'▸ '}
details[open] summary::before{content:'▾ '}
.note{color:var(--mid);font-size:12px;margin:8px 0 0}
#msg{min-height:21px;margin:10px 0 0;font-size:13px}
#msg.bad{color:var(--bad)}
#cur{display:flex;gap:14px;align-items:flex-end}
#curcv{width:135px;height:180px;border-radius:4px;box-shadow:0 0 0 1px var(--line);image-rendering:pixelated;background:#fff}
#drop{position:fixed;inset:0;background:rgba(247,247,243,.92);display:none;align-items:center;justify-content:center;font-size:22px;font-weight:600;border:3px dashed var(--ink);z-index:9}
body.over #drop{display:flex}
@media (max-width:820px){main{grid-template-columns:1fr}#stage{position:static}}
@media (prefers-reduced-motion:reduce){*{transition:none!important}}
</style></head><body><main>
<div id="stage">
  <div id="cvwrap"><canvas id="cv" width="540" height="960"></canvas></div>
  <div class="meta" id="meta">先选一张图</div>
</div>
<aside>
  <h1>Paper S3 锁屏壁纸</h1>
  <p class="sub">图片在这台电脑上转成墨水屏风格，预览满意再传到设备。锁屏顶上留白放时间，壁纸占下面 540×720（3:4）。</p>
  <section>
    <h2>图片</h2>
    <div class="btns"><button id="pickBtn">选一张图</button><button id="sampleBtn">示例图</button></div>
    <p class="note">也可以直接拖进窗口，或粘贴。在左边预览上拖动可以挪位置。</p>
    <input id="pick" type="file" accept="image/*" hidden>
  </section>
  <section>
    <h2>风格</h2>
    <div class="btns" id="presets">
      <button data-p="gray4">四阶网点</button><button data-p="ref">黑白网点</button><button data-p="soft">柔和网点</button>
      <button data-p="atk">老 Mac 颗粒</button><button data-p="fs">黑白颗粒</button><button data-p="fine">十六阶细腻</button>
    </div>
    <div class="row" style="margin-top:12px"><label>缩放</label><input type="range" id="zoom" min="0.5" max="4" step="0.01" value="1"><span class="v" id="zoomV">1.00</span></div>
    <div class="btns"><button id="centerBtn">居中复位</button><button id="autoBtn">自动黑白场</button></div>
  </section>
  <section>
    <details id="fine">
      <summary>细调</summary>
      <div class="row"><label>黑场</label><input type="range" id="black" min="0" max="0.9" step="0.005"><span class="v" id="blackV"></span></div>
      <div class="row"><label>白场</label><input type="range" id="white" min="0.1" max="1" step="0.005"><span class="v" id="whiteV"></span></div>
      <div class="row"><label>Gamma</label><input type="range" id="gamma" min="0.3" max="3" step="0.01"><span class="v" id="gammaV"></span></div>
      <div class="row"><label>锐化</label><input type="range" id="sharp" min="0" max="2" step="0.02"><span class="v" id="sharpV"></span></div>
      <div class="row"><label>锐化半径</label><input type="range" id="sharpR" min="1" max="6" step="1"><span class="v" id="sharpRV"></span></div>
      <div class="row"><label>暗部下限</label><input type="range" id="loClip" min="0" max="0.3" step="0.005"><span class="v" id="loClipV"></span></div>
      <div class="row"><label>高光保点</label><input type="range" id="hiClip" min="0.7" max="1" step="0.005"><span class="v" id="hiClipV"></span></div>
      <div class="row"><label>算法</label><select id="algo">
        <option value="clustered">聚集网点 Halftone</option><option value="bayer">Bayer 有序抖动</option>
        <option value="fs">Floyd–Steinberg</option><option value="atkinson">Atkinson</option><option value="threshold">纯阈值（无抖动）</option>
      </select></div>
      <div class="row"><label>灰阶</label><select id="levels">
        <option value="2">2 阶（纯黑白）</option><option value="4">4 阶</option><option value="8">8 阶</option><option value="16">16 阶（屏幕上限）</option>
      </select></div>
      <div class="row" data-for="clustered bayer"><label>网点间距</label><input type="range" id="cell" min="2" max="24" step="1"><span class="v" id="cellV"></span></div>
      <div class="row" data-for="clustered"><label>网屏角度</label><input type="range" id="angle" min="0" max="90" step="1"><span class="v" id="angleV"></span></div>
      <div class="row" data-for="clustered"><label>网点形状</label><select id="spot">
        <option value="round">圆形</option><option value="diamond">菱形</option><option value="square">方形</option><option value="line">线条</option>
      </select></div>
      <label class="chk" data-for="fs atkinson"><input type="checkbox" id="serp">蛇形扫描（减少方向纹路）</label>
      <label class="chk"><input type="checkbox" id="invert">反相</label>
      <p class="note">「高光保点」把最亮处压到纯白以下，白的地方也留一颗小网点。</p>
    </details>
  </section>
  <section>
    <h2>预览</h2>
    <label class="chk"><input type="checkbox" id="ovl" checked>叠上锁屏的时间和滑轨（只是预览，不会传上去）</label>
    <label class="chk"><input type="checkbox" id="src">看原图</label>
    <label class="chk"><input type="checkbox" id="one">1:1 实际像素（缩小显示网点会有摩尔纹）</label>
  </section>
  <section>
    <button class="pri" id="sendBtn" disabled>传到 Paper S3</button>
    <p id="msg"></p>
  </section>
  <section>
    <h2>设备上现在的壁纸</h2>
    <div id="cur"><canvas id="curcv" width="540" height="720"></canvas>
      <div><p class="note" id="curNote" style="margin:0 0 10px">读取中…</p><button class="bad" id="delBtn" hidden>删掉，用默认锁屏</button></div>
    </div>
  </section>
</aside>
</main>
<div id="drop">松手载入图片</div>
<script>
(() => {
'use strict';
const $ = id => document.getElementById(id);
const clamp = (v,a,b) => v<a?a:(v>b?b:v);
const SW = 540, SH = 960;        // 整块屏
const TOP = 240;                 // 顶上留白（时间日期），和 lock.cpp 一致
const W = 540, H = SH - TOP, BYTES = W*H/2;   // 壁纸 540×720
// 滑轨位置（屏幕坐标），和 lock.cpp 一致（只用来预览）
const TRACK = {x:30, y:850, w:480, h:80, r:40}, KNOB_R = 30;
const HINT = '滑动解锁';

const P = {
  black:0, white:1, gamma:1, sharp:0, sharpR:1, loClip:0, hiClip:1,
  algo:'clustered', levels:4, cell:4, angle:0, spot:'round', serp:true, invert:false,
  zoom:1, panX:0, panY:0
};
const PRESETS = {
  gray4: {algo:'clustered', levels:4, cell:4, angle:0, spot:'round', gamma:1.0, sharp:0.35, sharpR:1, loClip:0.02, hiClip:0.99},
  ref:   {algo:'clustered', levels:2, cell:6, angle:0, spot:'round', gamma:1.15, sharp:0.5, sharpR:2, loClip:0, hiClip:0.965},
  soft:  {algo:'clustered', levels:2, cell:3, angle:15, spot:'round', gamma:1.05, sharp:0.6, sharpR:2, loClip:0, hiClip:0.98},
  atk:   {algo:'atkinson', levels:2, gamma:1.0, sharp:0.3, sharpR:1, loClip:0, hiClip:1, serp:true},
  fs:    {algo:'fs', levels:2, gamma:1.0, sharp:0.2, sharpR:1, loClip:0, hiClip:1, serp:true},
  fine:  {algo:'fs', levels:16, gamma:1.0, sharp:0.3, sharpR:1, loClip:0, hiClip:1, serp:true}
};
const TONE0 = {black:0, white:1, gamma:1, sharp:0, sharpR:1, loClip:0, hiClip:1};

let bmp = null, grayRaw = null, out = null;
const srcCv = document.createElement('canvas'); srcCv.width = W; srcCv.height = H;
const cv = $('cv'), ctx = cv.getContext('2d');

/* ---- 1. 裁切（cover × 缩放 + 平移） ---- */
function drawSource(){
  const c = srcCv.getContext('2d', {willReadFrequently:true});
  c.fillStyle = '#fff'; c.fillRect(0,0,W,H);
  if(!bmp) return;
  c.imageSmoothingEnabled = true; c.imageSmoothingQuality = 'high';
  const s = Math.max(W/bmp.width, H/bmp.height) * P.zoom;
  const dw = bmp.width*s, dh = bmp.height*s;
  c.drawImage(bmp, (W-dw)/2 + P.panX, (H-dh)/2 + P.panY, dw, dh);
}
/* ---- 2. 灰度 ---- */
function toGray(){
  const d = srcCv.getContext('2d').getImageData(0,0,W,H).data;
  const g = new Float32Array(W*H);
  for(let i=0,p=0;i<g.length;i++,p+=4) g[i] = (0.2126*d[p] + 0.7152*d[p+1] + 0.0722*d[p+2]) / 255;
  grayRaw = g;
}
/* ---- 3. 色调映射 ---- */
function boxBlur(src, r){
  const tmp = new Float32Array(src.length), o = new Float32Array(src.length), n = 2*r+1;
  for(let y=0;y<H;y++){
    let sum=0;
    for(let x=-r;x<=r;x++) sum += src[y*W + clamp(x,0,W-1)];
    for(let x=0;x<W;x++){ tmp[y*W+x] = sum/n; sum += src[y*W + clamp(x+r+1,0,W-1)] - src[y*W + clamp(x-r,0,W-1)]; }
  }
  for(let x=0;x<W;x++){
    let sum=0;
    for(let y=-r;y<=r;y++) sum += tmp[clamp(y,0,H-1)*W + x];
    for(let y=0;y<H;y++){ o[y*W+x] = sum/n; sum += tmp[clamp(y+r+1,0,H-1)*W + x] - tmp[clamp(y-r,0,H-1)*W + x]; }
  }
  return o;
}
function tone(){
  const g = Float32Array.from(grayRaw);
  const lo = P.black, hi = Math.max(P.white, lo + 0.01), inv = 1/(hi-lo);
  for(let i=0;i<g.length;i++) g[i] = Math.pow(clamp((g[i]-lo)*inv, 0, 1), P.gamma);
  if(P.sharp > 0){
    const b = boxBlur(boxBlur(g, P.sharpR), P.sharpR);
    for(let i=0;i<g.length;i++) g[i] = clamp(g[i] + P.sharp*(g[i]-b[i]), 0, 1);
  }
  const a = P.loClip, b2 = Math.max(P.hiClip, a + 0.02);
  if(a > 0 || b2 < 1) for(let i=0;i<g.length;i++) g[i] = a + g[i]*(b2-a);
  return g;
}
/* ---- 4. 阈值矩阵 ---- */
const mats = new Map();
function clusteredMatrix(n, spot){
  const key = 'c'+n+spot; if(mats.has(key)) return mats.get(key);
  const items = [];
  for(let y=0;y<n;y++) for(let x=0;x<n;x++){
    const u = (x+0.5)/n - 0.5, v = (y+0.5)/n - 0.5;
    const d = spot==='round' ? Math.hypot(u,v) : spot==='diamond' ? Math.abs(u)+Math.abs(v)
            : spot==='square' ? Math.max(Math.abs(u),Math.abs(v)) : Math.abs(v);
    items.push([x, y, d + 1e-6*(y*n+x)]);
  }
  items.sort((A,B)=>A[2]-B[2]);
  const M = new Float32Array(n*n), N2 = n*n;
  items.forEach(([x,y], i) => { M[y*n+x] = 1 - (i+0.5)/N2; });
  mats.set(key, M); return M;
}
function bayerMatrix(n){
  const key = 'b'+n; if(mats.has(key)) return mats.get(key);
  let m = [[0]];
  while(m.length < n){
    const s = m.length, r = [];
    for(let y=0;y<s*2;y++) r.push(new Array(s*2));
    for(let y=0;y<s;y++) for(let x=0;x<s;x++){
      const v = m[y][x]*4; r[y][x]=v; r[y][x+s]=v+2; r[y+s][x]=v+3; r[y+s][x+s]=v+1;
    }
    m = r;
  }
  const N2 = m.length*m.length, M = new Float32Array(N2);
  for(let y=0;y<m.length;y++) for(let x=0;x<m.length;x++) M[y*m.length+x] = (m[y][x]+0.5)/N2;
  mats.set(key, M); return M;
}
/* ---- 5. 抖动 ---- */
function quantOrdered(g, M, n, levels, angle){
  const o = new Float32Array(g.length), q = levels-1;
  const rad = angle*Math.PI/180, ca = Math.cos(-rad), sa = Math.sin(-rad), rot = Math.abs(angle) > 1e-6;
  for(let y=0;y<H;y++) for(let x=0;x<W;x++){
    let mx, my;
    if(rot){ const rx = x*ca - y*sa, ry = x*sa + y*ca; mx = ((Math.floor(rx)%n)+n)%n; my = ((Math.floor(ry)%n)+n)%n; }
    else { mx = x%n; my = y%n; }
    const i = y*W+x, v = clamp(g[i],0,1)*q, f = Math.floor(v);
    o[i] = Math.min(q, f + ((v-f) > M[my*n+mx] ? 1 : 0)) / q;
  }
  return o;
}
const KERNELS = {
  fs:       [[1,0,7/16],[-1,1,3/16],[0,1,5/16],[1,1,1/16]],
  atkinson: [[1,0,1/8],[2,0,1/8],[-1,1,1/8],[0,1,1/8],[1,1,1/8],[0,2,1/8]]
};
function quantDiffuse(g, levels, kernel, serp){
  const buf = Float32Array.from(g), o = new Float32Array(g.length), q = levels-1;
  for(let y=0;y<H;y++){
    const ltr = !serp || (y%2===0);
    for(let k=0;k<W;k++){
      const x = ltr ? k : W-1-k, i = y*W+x;
      const old = buf[i], nv = Math.round(clamp(old,0,1)*q)/q;
      o[i] = nv;
      const err = old - nv;
      for(const [dx,dy,w] of kernel){
        const sx = x + (ltr ? dx : -dx), sy = y + dy;
        if(sx<0||sx>=W||sy>=H) continue;
        buf[sy*W+sx] += err*w;
      }
    }
  }
  return o;
}
function dither(g){
  const L = P.levels;
  switch(P.algo){
    case 'clustered': return quantOrdered(g, clusteredMatrix(P.cell,P.spot), P.cell, L, P.angle);
    case 'bayer': { const n = P.cell<=2?2 : P.cell<=4?4 : P.cell<=8?8 : 16; return quantOrdered(g, bayerMatrix(n), n, L, 0); }
    case 'fs':       return quantDiffuse(g, L, KERNELS.fs, P.serp);
    case 'atkinson': return quantDiffuse(g, L, KERNELS.atkinson, P.serp);
    default: { const o = new Float32Array(g.length), q = L-1; for(let i=0;i<g.length;i++) o[i] = Math.round(clamp(g[i],0,1)*q)/q; return o; }
  }
}
/* 抖动结果 → 屏幕的 16 级（0 黑 … 15 白） */
function levels16(){
  const lv = new Uint8Array(W*H);
  for(let i=0;i<lv.length;i++){ let v = out[i]; if(P.invert) v = 1-v; lv[i] = Math.round(clamp(v,0,1)*15); }
  return lv;
}

/* ---- 锁屏叠加层（预览用） ---- */
function rr(c, x, y, w, h, r){ c.beginPath(); c.roundRect ? c.roundRect(x,y,w,h,r) : c.rect(x,y,w,h); }
function overlay(c){
  const now = new Date(), wk = '日一二三四五六';
  c.fillStyle = '#000'; c.textAlign = 'center'; c.textBaseline = 'alphabetic';
  c.font = 'bold 92px Helvetica, Arial, sans-serif';
  c.fillText(String(now.getHours()).padStart(2,'0') + ':' + String(now.getMinutes()).padStart(2,'0'), SW/2, 128);
  c.font = '32px "PingFang SC", sans-serif';
  c.fillText(`${now.getMonth()+1}月${now.getDate()}日 周${wk[now.getDay()]}`, SW/2, 193);
  c.fillStyle = '#fff'; rr(c, TRACK.x, TRACK.y, TRACK.w, TRACK.h, TRACK.r); c.fill();
  c.lineWidth = 3; c.strokeStyle = '#000'; rr(c, TRACK.x+1.5, TRACK.y+1.5, TRACK.w-3, TRACK.h-3, TRACK.r-1.5); c.stroke();
  const kx = TRACK.x + TRACK.r, ky = TRACK.y + TRACK.h/2;
  c.fillStyle = '#000'; c.beginPath(); c.arc(kx, ky, KNOB_R, 0, 7); c.fill();
  c.strokeStyle = '#fff'; c.lineWidth = 5; c.beginPath(); c.moveTo(kx-6, ky-12); c.lineTo(kx+6, ky); c.lineTo(kx-6, ky+12); c.stroke();
  c.fillStyle = '#666'; c.font = '24px "PingFang SC", sans-serif'; c.textBaseline = 'middle';
  c.fillText(HINT, TRACK.x + TRACK.w/2 + KNOB_R, ky);
}

/* ---- 渲染 ---- */
let pending = false;
function render(){
  if(pending) return; pending = true;
  requestAnimationFrame(() => {
    pending = false;
    const t0 = performance.now();
    drawSource(); toGray(); out = dither(tone());
    ctx.fillStyle = '#fff'; ctx.fillRect(0, 0, SW, TOP);   // 顶上留白，设备上永远是白的
    if($('src').checked){ ctx.drawImage(srcCv, 0, TOP); }
    else {
      const lv = levels16(), img = ctx.createImageData(W, H), d = img.data;
      for(let i=0,p=0;i<lv.length;i++,p+=4){ d[p]=d[p+1]=d[p+2]=lv[i]*17; d[p+3]=255; }
      ctx.putImageData(img, 0, TOP);
    }
    if($('ovl').checked) overlay(ctx);
    const desc = P.algo==='clustered' ? `网点 ${P.cell}px` : $('algo').selectedOptions[0].textContent;
    $('meta').textContent = bmp ? `壁纸 540×720 · ${P.levels} 阶 · ${desc} · ${(performance.now()-t0).toFixed(0)} ms` : '先选一张图（现在是空白）';
    $('sendBtn').disabled = !bmp;
  });
}
function fitView(){
  const one = $('one').checked;
  const h = one ? SH : Math.min(SH, Math.max(360, window.innerHeight - 90));
  cv.style.height = h + 'px'; cv.style.width = (h * SW / SH) + 'px';
}
window.addEventListener('resize', fitView);

/* ---- 控件 ---- */
const SL = [['black',2],['white',2],['gamma',2],['sharp',2],['sharpR',0],['loClip',2],['hiClip',2],['cell',0],['angle',0],['zoom',2]];
function setUI(){
  SL.forEach(([id,dp]) => { $(id).value = P[id]; $(id+'V').textContent = (+P[id]).toFixed(dp) + (id==='angle'?'°':''); });
  $('algo').value = P.algo; $('levels').value = P.levels; $('spot').value = P.spot;
  $('serp').checked = P.serp; $('invert').checked = P.invert;
  document.querySelectorAll('[data-for]').forEach(el => { el.style.display = el.dataset.for.split(' ').includes(P.algo) ? '' : 'none'; });
}
SL.forEach(([id,dp]) => $(id).addEventListener('input', e => {
  P[id] = parseFloat(e.target.value); $(id+'V').textContent = P[id].toFixed(dp) + (id==='angle'?'°':''); markPreset(); render();
}));
['algo','spot'].forEach(id => $(id).addEventListener('change', e => { P[id] = e.target.value; setUI(); markPreset(); render(); }));
$('levels').addEventListener('change', e => { P.levels = +e.target.value; markPreset(); render(); });
['serp','invert'].forEach(id => $(id).addEventListener('change', e => { P[id] = e.target.checked; markPreset(); render(); }));
['ovl','src'].forEach(id => $(id).addEventListener('change', render));
$('one').addEventListener('change', fitView);

let preset = 'gray4';
function markPreset(){
  const p = PRESETS[preset];
  if(p && Object.keys(p).some(k => P[k] !== p[k])) preset = null;
  document.querySelectorAll('#presets button').forEach(b => b.classList.toggle('on', b.dataset.p === preset));
}
document.querySelectorAll('#presets button').forEach(b => b.addEventListener('click', () => {
  Object.assign(P, TONE0, PRESETS[b.dataset.p]); preset = b.dataset.p; setUI(); markPreset(); render();
}));
$('centerBtn').addEventListener('click', () => { P.zoom = 1; P.panX = 0; P.panY = 0; setUI(); render(); });
$('autoBtn').addEventListener('click', () => {   // 0.5% / 99.5% 分位
  if(!grayRaw || !bmp) return;
  const hist = new Uint32Array(256);
  for(let i=0;i<grayRaw.length;i++) hist[clamp(Math.round(grayRaw[i]*255),0,255)]++;
  const cut = grayRaw.length*0.005; let acc=0, lo=0, hi=255;
  for(let i=0;i<256;i++){ acc+=hist[i]; if(acc>cut){ lo=i; break; } }
  acc=0; for(let i=255;i>=0;i--){ acc+=hist[i]; if(acc>cut){ hi=i; break; } }
  P.black = lo/255; P.white = Math.max(hi/255, P.black+0.05); setUI(); markPreset(); render();
});

/* 在预览上拖动挪位置，滚轮缩放 */
let drag = null;
cv.addEventListener('pointerdown', e => { if(!bmp) return; drag = {x:e.clientX, y:e.clientY}; cv.setPointerCapture(e.pointerId); cv.classList.add('drag'); });
cv.addEventListener('pointermove', e => {
  if(!drag) return;
  const k = W / cv.clientWidth;
  P.panX += (e.clientX - drag.x) * k; P.panY += (e.clientY - drag.y) * k;
  drag = {x:e.clientX, y:e.clientY}; render();
});
const endDrag = () => { drag = null; cv.classList.remove('drag'); };
cv.addEventListener('pointerup', endDrag); cv.addEventListener('pointercancel', endDrag);
cv.addEventListener('wheel', e => {
  if(!bmp) return; e.preventDefault();
  P.zoom = clamp(P.zoom * Math.exp(-e.deltaY * 0.0015), 0.5, 4); setUI(); render();
}, {passive:false});

/* ---- 图片输入 ---- */
async function loadFile(f){
  if(!f || !f.type.startsWith('image/')) return msg('这不是图片', true);
  try { bmp = await createImageBitmap(f, {imageOrientation:'from-image'}); }
  catch(e){ return msg('这张图浏览器打不开（iPhone 的 HEIC 可以先转成 JPG）', true); }
  P.zoom = 1; P.panX = 0; P.panY = 0; setUI(); msg(''); render();
}
$('pickBtn').addEventListener('click', () => $('pick').click());
$('pick').addEventListener('change', e => { loadFile(e.target.files[0]); e.target.value = ''; });
let depth = 0;
addEventListener('dragenter', e => { e.preventDefault(); if(++depth===1) document.body.classList.add('over'); });
addEventListener('dragover', e => e.preventDefault());
addEventListener('dragleave', e => { e.preventDefault(); if(--depth<=0){ depth=0; document.body.classList.remove('over'); } });
addEventListener('drop', e => { e.preventDefault(); depth=0; document.body.classList.remove('over'); loadFile(e.dataTransfer.files[0]); });
addEventListener('paste', e => { for(const it of e.clipboardData.items) if(it.type.startsWith('image/')) return loadFile(it.getAsFile()); });
$('sampleBtn').addEventListener('click', async () => {   // 程序生成：渐变 + 形状 + 灰阶台阶，用来看管线
  const c = document.createElement('canvas'); c.width = 800; c.height = 1400;
  const g = c.getContext('2d');
  const lin = g.createLinearGradient(0,0,800,1400);
  lin.addColorStop(0,'#fdfcf4'); lin.addColorStop(0.55,'#e9e2cf'); lin.addColorStop(1,'#9fa58e');
  g.fillStyle = lin; g.fillRect(0,0,800,1400);
  g.fillStyle = 'rgba(214,120,80,.85)'; g.beginPath(); g.ellipse(300,620,170,120,-0.35,0,7); g.fill();
  g.fillStyle = 'rgba(96,60,64,.8)'; g.beginPath(); g.ellipse(560,900,140,130,0.3,0,7); g.fill();
  g.strokeStyle = 'rgba(90,105,70,.9)'; g.lineWidth = 16; g.lineCap = 'round';
  g.beginPath(); g.moveTo(420,1390); g.quadraticCurveTo(360,980,300,680); g.stroke();
  for(let i=0;i<11;i++){ g.fillStyle = `rgb(${i*25.5|0},${i*25.5|0},${i*25.5|0})`; g.fillRect(70+i*60, 420, 60, 60); }
  bmp = await createImageBitmap(c); P.zoom = 1; P.panX = 0; P.panY = 0; setUI(); msg(''); render();
});

/* ---- 和设备通信 ---- */
function msg(t, bad){ $('msg').textContent = t; $('msg').className = bad ? 'bad' : ''; }
function paintCur(buf){
  const c = $('curcv').getContext('2d'), img = c.createImageData(W, H), d = img.data, b = new Uint8Array(buf);
  for(let i=0;i<b.length;i++){
    const hi = (b[i]>>4)*17, lo = (b[i]&15)*17, p = i*8;
    d[p]=d[p+1]=d[p+2]=hi; d[p+3]=255; d[p+4]=d[p+5]=d[p+6]=lo; d[p+7]=255;
  }
  c.putImageData(img, 0, 0);
}
async function loadCur(){
  try{
    const r = await fetch('/api/wall', {cache:'no-store'});
    if(r.status === 404){ $('curcv').getContext('2d').clearRect(0,0,W,H); $('curNote').textContent = '还没有壁纸，锁屏用默认样子。'; $('delBtn').hidden = true; return; }
    const buf = await r.arrayBuffer();
    if(buf.byteLength !== BYTES) throw 0;
    paintCur(buf); $('curNote').textContent = '锁屏现在用的就是这张。'; $('delBtn').hidden = false;
  }catch(e){ $('curNote').textContent = '读不到设备上的壁纸，确认 Paper S3 还开着「壁纸」这页。'; }
}
$('sendBtn').addEventListener('click', async () => {
  if(!out) return;
  const lv = levels16(), bytes = new Uint8Array(BYTES);
  for(let i=0;i<BYTES;i++) bytes[i] = (lv[2*i]<<4) | lv[2*i+1];
  $('sendBtn').disabled = true; msg('正在传…');
  try{
    const r = await fetch('/api/wall', {method:'POST', headers:{'Content-Type':'application/octet-stream'}, body:bytes});
    const j = await r.json().catch(() => ({}));
    if(!r.ok || !j.ok) throw new Error(j.error || ('HTTP ' + r.status));
    msg('传好了，点首页右上角的锁就能看到。'); paintCur(bytes.buffer); $('curNote').textContent = '锁屏现在用的就是这张。'; $('delBtn').hidden = false;
  }catch(e){ msg('没传上：' + (e.message || '连不上 Paper S3'), true); }
  $('sendBtn').disabled = !bmp;
});
$('delBtn').addEventListener('click', async () => {
  if(!confirm('删掉设备上的壁纸？锁屏会换回默认样子。')) return;
  try{
    const r = await fetch('/api/wall/delete', {method:'POST'});
    if(!r.ok) throw 0;
    msg('删掉了。'); loadCur();
  }catch(e){ msg('没删掉，连不上 Paper S3', true); }
});

Object.assign(P, PRESETS.gray4); setUI(); markPreset(); fitView(); render(); loadCur();
})();
</script></body></html>
)PAGE";
