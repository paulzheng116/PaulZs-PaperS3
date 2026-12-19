// 无线传书的网页：电脑浏览器打开设备地址看到的就是它。整页内嵌在固件里，不连外网。
// 接口：GET /api/books（书单 + SD 卡剩余空间）、POST /api/upload?name=（请求体就是文件）、POST /api/delete?name=
#pragma once

static const char TRANSFER_PAGE[] = R"PAGE(<!doctype html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Paper S3 传书</title>
<style>
:root{--ink:#161616;--mid:#7a7a74;--line:#e2e2dc;--bg:#f7f7f3;--bad:#a8231c}
*{box-sizing:border-box}
html{min-height:100%}
body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.55 -apple-system,BlinkMacSystemFont,"PingFang SC","Helvetica Neue",sans-serif;-webkit-font-smoothing:antialiased}
main{max-width:720px;margin:0 auto;padding:48px 24px 72px}
h1{font-size:28px;line-height:1.2;margin:0 0 6px;font-weight:600;letter-spacing:.01em}
.sub{color:var(--mid);margin:0 0 28px;font-variant-numeric:tabular-nums}
#drop{display:block;border:2px dashed #c4c4bc;border-radius:20px;padding:60px 24px;text-align:center;background:#fff;cursor:pointer;transition:border-color .15s ease-out,background-color .15s ease-out}
#drop:hover{border-color:#8f8f88}
body.over #drop{border-color:var(--ink);background:#efefe8}
#drop b{display:block;font-size:20px;font-weight:600;margin-bottom:6px}
#drop span{color:var(--mid)}
h2{font-size:13px;font-weight:600;margin:40px 0 4px;color:var(--mid);letter-spacing:.04em}
ul{list-style:none;margin:0;padding:0}
li{display:flex;align-items:center;gap:14px;min-height:52px;padding:10px 0;border-bottom:1px solid var(--line)}
.n{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.m{color:var(--mid);font-size:13px;white-space:nowrap;font-variant-numeric:tabular-nums}
.bar{width:120px;height:6px;border-radius:3px;background:#e8e8e2;overflow:hidden;flex:none}
.bar i{display:block;height:100%;width:0;background:var(--ink);transition:width .2s linear}
.bad{color:var(--bad)}
.del{border:0;background:none;color:var(--mid);font:inherit;font-size:13px;cursor:pointer;padding:6px 10px;margin-right:-10px;border-radius:8px}
.del:hover{color:var(--bad);background:#f4e9e7}
.empty{color:var(--mid)}
@media (prefers-reduced-motion:reduce){*{transition:none!important}}
</style></head><body><main>
<h1>Paper S3 传书</h1>
<p class="sub" id="sub">正在读 Paper S3 上的书单…</p>
<label id="drop"><b>把 EPUB / TXT 拖到这里</b><span>或点这里选文件 · 一次可以拖多本</span>
<input id="pick" type="file" accept=".epub,.txt" multiple hidden></label>
<section id="qwrap" hidden><h2>这次传的</h2><ul id="queue"></ul></section>
<h2>Paper S3 上的书</h2><ul id="books"><li class="empty">读取中…</li></ul>
</main><script>
const $=s=>document.querySelector(s);
let free=Infinity,queue=[],busy=false;
const size=b=>b>=1048576?(b/1048576).toFixed(1)+' MB':Math.max(1,Math.round(b/1024))+' KB';
const big=b=>b>=1073741824?(b/1073741824).toFixed(1)+' GB':size(b);
const okName=n=>/\.(epub|txt)$/i.test(n)&&!n.startsWith('.');
async function load(){
  try{
    const r=await fetch('/api/books',{cache:'no-store'});const j=await r.json();
    if(!j.books){$('#sub').textContent=j.error||'读不到书单';return}
    free=j.free;
    $('#sub').textContent=`共 ${j.books.length} 本 · SD 卡还剩 ${big(j.free)}`;
    j.books.sort((a,b)=>b.mtime-a.mtime);
    const ul=$('#books');ul.textContent='';
    if(!j.books.length){ul.innerHTML='<li class="empty">还没有书，拖几本进来吧</li>';return}
    for(const b of j.books){
      const li=document.createElement('li');
      li.innerHTML='<span class="n"></span><span class="m"></span><button class="del">删除</button>';
      li.querySelector('.n').textContent=b.name;
      li.querySelector('.m').textContent=(b.pct>=100?'读完 · ':b.pct>=0?'读到 '+b.pct+'% · ':'')+size(b.size);
      li.querySelector('.del').onclick=()=>del(b.name);
      ul.appendChild(li);
    }
  }catch(e){$('#sub').textContent='连不上 Paper S3：确认它停在「无线传书」页，和电脑在同一个 Wi-Fi'}
}
async function del(name){
  if(!confirm(`从 Paper S3 删掉「${name}」？\n这本书的阅读进度也会一起删掉，删了不能恢复。`))return;
  try{
    const r=await fetch('/api/delete?name='+encodeURIComponent(name),{method:'POST'});
    if(!r.ok){const j=await r.json().catch(()=>({}));alert(j.error||'删除失败')}
  }catch(e){alert('连不上 Paper S3')}
  load();
}
function add(files){
  for(const f of files){
    const li=document.createElement('li');
    li.innerHTML='<span class="n"></span><span class="bar"><i></i></span><span class="m">等待</span>';
    li.querySelector('.n').textContent=f.name;
    $('#queue').prepend(li);$('#qwrap').hidden=false;
    const m=li.querySelector('.m');
    const skip=t=>{m.textContent=t;m.classList.add('bad');li.querySelector('.bar').remove()};
    if(!okName(f.name)){skip('跳过：只收 EPUB 和 TXT');continue}
    if(!f.size){skip('跳过：空文件');continue}
    queue.push({f,li});
  }
  next();
}
function next(){
  if(busy)return;
  const it=queue.shift();
  if(!it){load();return}
  const {f,li}=it,m=li.querySelector('.m'),bar=li.querySelector('.bar i');
  const done=(t,bad)=>{m.textContent=t;if(bad)m.classList.add('bad');busy=false;next()};
  if(f.size>free-262144){done('SD 卡空间不够',true);return}
  busy=true;
  const x=new XMLHttpRequest();
  x.open('POST','/api/upload?name='+encodeURIComponent(f.name));
  x.setRequestHeader('Content-Type','application/octet-stream');
  x.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.floor(e.loaded*100/e.total);bar.style.width=p+'%';m.textContent=p<100?p+'%':'写入 SD 卡…'}};
  x.onload=()=>{
    let j={};try{j=JSON.parse(x.responseText)}catch(e){}
    if(x.status==200&&j.ok){bar.style.width='100%';free-=f.size;done(j.replaced?'完成 · 替换了同名的书':'完成')}
    else done(j.error||'失败（'+x.status+'）',true);
  };
  x.onerror=()=>done('传到一半断了',true);
  x.send(f);
}
$('#pick').onchange=e=>{add(e.target.files);e.target.value=''};
let depth=0;
addEventListener('dragenter',e=>{e.preventDefault();depth++;document.body.classList.add('over')});
addEventListener('dragover',e=>e.preventDefault());
addEventListener('dragleave',()=>{if(--depth<=0){depth=0;document.body.classList.remove('over')}});
addEventListener('drop',e=>{e.preventDefault();depth=0;document.body.classList.remove('over');add(e.dataTransfer.files)});
addEventListener('beforeunload',e=>{if(busy||queue.length){e.preventDefault();e.returnValue=''}});
load();
</script></body></html>
)PAGE";
