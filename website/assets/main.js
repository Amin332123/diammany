"use strict";
const reduced = matchMedia("(prefers-reduced-motion: reduce)").matches;

/* OS tabs + auto-detect */
const tabs=[...document.querySelectorAll('[role="tab"]')];
function selectOS(os,focus){
  tabs.forEach(t=>{const on=t.dataset.os===os;t.setAttribute("aria-selected",on);t.tabIndex=on?0:-1;
    document.getElementById("panel-"+t.dataset.os).hidden=!on;if(on&&focus)t.focus();});
}
tabs.forEach(t=>t.addEventListener("click",()=>selectOS(t.dataset.os)));
document.querySelector(".tabs").addEventListener("keydown",e=>{
  const i=tabs.indexOf(document.activeElement);if(i<0)return;
  if(e.key==="ArrowRight")selectOS(tabs[(i+1)%tabs.length].dataset.os,true);
  if(e.key==="ArrowLeft")selectOS(tabs[(i-1+tabs.length)%tabs.length].dataset.os,true);
});
const ua=navigator.userAgent;
/* Linux is the default; only Windows auto-selects. macOS is coming soon,
   so never land a visitor on a dead-end tab. */
selectOS(/Windows/i.test(ua)?"windows":"linux");

/* Copy buttons */
document.querySelectorAll(".copy[data-copy]").forEach(btn=>{
  btn.addEventListener("click",async()=>{
    const text=document.getElementById(btn.dataset.copy).textContent.trim();
    try{await navigator.clipboard.writeText(text);}
    catch{const ta=document.createElement("textarea");ta.value=text;document.body.append(ta);ta.select();document.execCommand("copy");ta.remove();}
    const old=btn.textContent;btn.textContent="Copied ✓";setTimeout(()=>btn.textContent=old,1600);
  });
});

/* Animated terminal */
const term=document.getElementById("term");
const script=[
 {t:'<span class="p">$</span> <span class="cmdline">diammany doctor</span>\n',type:true},
 {t:'<span class="ok">✓</span> CPU&nbsp;&nbsp;&nbsp;2 cores&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;<span class="ok">✓</span> RAM&nbsp;&nbsp;&nbsp;8 GB\n',d:380},
 {t:'<span class="ok">✓</span> Disk&nbsp;&nbsp;42 GB free&nbsp;&nbsp;&nbsp;&nbsp;<span class="ok">✓</span> GPU&nbsp;&nbsp;&nbsp;not needed\n',d:320},
 {t:'<span class="cyan">This PC can run AI. Best model for you: qwen2.5-0.5b</span>\n\n',d:520},
 {t:'<span class="p">$</span> <span class="cmdline">diammany models</span>\n',type:true},
 {t:'<span class="head">MODEL&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;SIZE&nbsp;&nbsp;&nbsp;&nbsp;RAM&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;SPEED (approx)</span>\n',d:340},
 {t:'smollm2-135m&nbsp;&nbsp;&nbsp;92 MB&nbsp;&nbsp;&nbsp;~200 MB&nbsp;&nbsp;<span class="speed">25–45 tok/s</span>&nbsp;&nbsp;<span class="dim">fastest</span>\n',d:320},
 {t:'qwen2.5-0.5b&nbsp;&nbsp;&nbsp;353 MB&nbsp;&nbsp;~500 MB&nbsp;&nbsp;<span class="speed">7–14 tok/s</span>&nbsp;&nbsp;&nbsp;<span class="dim">smarter</span>\n\n',d:520},
 {t:'<span class="p">$</span> <span class="cmdline">diammany chat smollm2-135m</span>\n',type:true},
 {t:'<span class="dim">You:</span> What is the capital of France?\n',d:520},
 {t:'<span class="ai">Diammany:</span> ',d:360},
 {t:'The capital of France is Paris.',stream:true},
 {t:'\n<span class="dim">43 tok/s · ~160 MB RAM · offline ✓</span>',d:420},
];
let timer;
async function playTerm(){
  clearTimeout(timer);term.innerHTML="";
  const sleep=ms=>new Promise(r=>timer=setTimeout(r,reduced?0:ms));
  for(const step of script){
    if(step.type&&!reduced){
      const tmp=document.createElement("div");tmp.innerHTML=step.t;const plain=tmp.textContent;
      const span=document.createElement("span");term.append(span);
      for(const ch of plain){span.textContent+=ch;await sleep(34);}
      span.innerHTML=step.t;
    }else if(step.stream&&!reduced){
      const span=document.createElement("span");term.append(span);
      for(const w of step.t.split(" ")){span.textContent+=(span.textContent?" ":"")+w;await sleep(90);}
    }else{term.innerHTML+=step.t;await sleep(step.d||200);}
  }
  term.innerHTML+=' <span class="cursor" aria-hidden="true"></span>';
}
document.getElementById("replay").addEventListener("click",playTerm);
new IntersectionObserver((e,o)=>{if(e[0].isIntersecting){playTerm();o.disconnect();}}).observe(term);

/* Models + RAM picker (honest approximations, weak 2-core CPU) */
const models=[
 {tier:"Fast",name:"SmolLM2 135M",id:"smollm2-135m",size:"92 MB",ram:0.2,speed:"~25–45 tok/s",note:"Quick answers, tiny PC"},
 {tier:"Fast+",name:"SmolLM2 135M Q8",id:"smollm2-135m-q8",size:"145 MB",ram:0.3,speed:"~30–55 tok/s",note:"Best quality per MB"},
 {tier:"Balanced",name:"SmolLM2 360M",id:"smollm2-360m",size:"230 MB",ram:0.4,speed:"~11–20 tok/s",note:"Smarter, still light"},
 {tier:"Quality",name:"Qwen2.5 0.5B",id:"qwen2.5-0.5b",size:"353 MB",ram:0.5,speed:"~7–14 tok/s",note:"Smartest small model"},
];
function renderModels(ramGB){
  document.getElementById("model-grid").innerHTML=models.map(m=>{
    const fit=m.ram<ramGB*0.5?["yes","✓ Fits easily"]:m.ram<ramGB*0.8?["tight","⚠ Tight but OK"]:["no","✗ Too big"];
    return `<article class="model ${fit[0]==="no"?"dimmed":""}">
      <span class="tier">${m.tier}</span><h3>${m.name}</h3>
      <p class="mnote">${m.note}</p>
      <dl><dt>Download</dt><dd>${m.size}</dd><dt>RAM used</dt><dd>~${Math.round(m.ram*1000)} MB</dd>
      <dt>Speed*</dt><dd>${m.speed}</dd><dt>Command</dt><dd><code>pull ${m.id}</code></dd></dl>
      <p class="fit ${fit[0]}">${fit[1]} on ${ramGB} GB</p></article>`;
  }).join("");
}
renderModels(8);
document.querySelectorAll(".ram button").forEach(b=>b.addEventListener("click",()=>{
  document.querySelectorAll(".ram button").forEach(x=>{x.classList.remove("active");x.removeAttribute("aria-pressed");});
  b.classList.add("active");b.setAttribute("aria-pressed","true");renderModels(+b.dataset.ram);
}));

/* Commands showcase */
const commands=[
 ["diammany doctor","Check your PC and your tier"],
 ["diammany models","See models, size, RAM, your approx speed"],
 ["diammany pull smollm2-135m","Download a model once"],
 ["diammany chat smollm2-135m","Chat privately, offline"],
 ["diammany serve smollm2-135m","Get a local API link for your apps"],
 ["diammany bench smollm2-135m","Prove the real speed on your machine"],
];
document.getElementById("cmd-list").innerHTML=commands.map(([c,d],i)=>
 `<div class="cmd-row"><code id="cmdshow-${i}">${c}</code><span>${d}</span>
  <button class="copy" data-copy="cmdshow-${i}" aria-label="Copy ${c}">Copy</button></div>`).join("");
document.querySelectorAll("#cmd-list .copy").forEach(btn=>{
  btn.addEventListener("click",async()=>{
    try{await navigator.clipboard.writeText(document.getElementById(btn.dataset.copy).textContent.trim());}catch{}
    btn.textContent="Copied ✓";setTimeout(()=>btn.textContent="Copy",1600);
  });
});

/* Scroll reveal */
const io=new IntersectionObserver(es=>es.forEach(e=>{if(e.isIntersecting){e.target.classList.add("in");io.unobserve(e.target);}}),{threshold:.12});
document.querySelectorAll(".reveal").forEach((el,i)=>{el.style.setProperty("--d",(i%4)*70+"ms");io.observe(el);});
