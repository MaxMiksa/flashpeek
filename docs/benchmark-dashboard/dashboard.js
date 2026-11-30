"use strict";
const db = window.FLASHPEEK_BENCHMARKS;
const by = id => document.getElementById(id);
const deck = by("display");
const controls = by("controls");
const state = {view:"peers", peerLane:"idle-open", peerFixture:"small.txt", peerRun:"v1", peerMetric:"title_ms",
  group:"正式包请求链", timeLane:"idle-open", timeFixture:"video-4k.mp4", timeMetric:"title_ms",
  runner:"", ciKind:"backend", ciDesktop:"", fileFilter:""};
const entries = {FlashPeek:"通用请求", QuickLook:"命令入口", "PowerToys Peek":"直接命令 · 新进程",
  "WinQuickLook 3.11.11":"Explorer → 可见标题"};
const lanes = {"idle-open":"待机后打开","resident-open":"常驻后打开","cold":"新预览进程","reopen":"关闭后重开",
  "idle":"空闲","burst":"六连切","playback":"播放专项","warm-reopen":"热重开","warm-expiry":"热至冷",
  "comparison":"独立窗口","runner-standby":"模块待机"};
const fixtureNames = {"small.txt":"小文本", "large.png":"12 MP 透明 PNG", "large.jpg":"12 MP JPEG",
  "log-32m.log":"32 MiB 日志", "video-4k.mp4":"4K 视频", "document.pdf":"单页 PDF","—":"无文件"};
const COLORS = ["#87f6cb","#a9caff","#f3c6fd","#ffd49b"];
const fmt = (x, n=1) => x == null ? "未测" : x.toLocaleString("zh-CN", {minimumFractionDigits:n, maximumFractionDigits:n});
const fixLabel = key => fixtureNames[key] ? fixtureNames[key]+" · "+key : key;
function el(tag, cls, content) {
  const node = document.createElement(tag);
  if (cls) node.className=cls;
  if (content != null) node.textContent=content;
  return node;
}
function add(parent,...children){parent.append(...children.filter(Boolean));return parent}
function link(text, href){const a=el("a",null,text);a.href=href;return a}
function links(parent, specs){return add(parent,add(el("div","linklist"),...specs.map(([s,u])=>link(s,u))))}
function para(parent, text, cls){return add(parent,el("p",cls,text))}
function card(parent, title, label){
  const c=el("section","card");
  add(c,add(el("header"),el("h2",null,title),label && el("span","badge",label)));
  return add(parent,c).lastElementChild;
}
function table(parent, name, headers, rows) {
  const t=el("table"), head=el("tr");
  add(head,...headers.map(x=>{const c=el("th",null,x);c.scope="col";return c}));
  const body=el("tbody");
  for(const columns of rows){
    const tr=el("tr");
    columns.forEach((data,i)=>{
      const td=i===0?el("th"):el("td");
      if(i===0)td.scope="row";
      if(data instanceof Node)td.append(data);
      else if(data && typeof data==="object"){td.textContent=data.text;td.className=data.cls||"";}
      else td.textContent=data??"未测";
      tr.append(td);
    });
    body.append(tr);
  }
  add(t, add(el("thead"),head), body);
  const wrapper=el("div","scroll");wrapper.tabIndex=0;wrapper.role="region";wrapper.setAttribute("aria-label",name);
  return add(parent,add(wrapper,t));
}
function select(label, key, list, fallback, onChange){
  const sel=el("select");
  const tuples=list.map(x=>typeof x==="string"?[x,x]:x);
  if(!tuples.some(([id])=>id===state[key]))state[key]=tuples.some(([id])=>id===fallback)?fallback:tuples[0]?.[0];
  for(const [id,txt] of tuples){const o=el("option",null,txt);o.value=id;sel.append(o);}
  if(state[key])sel.value=state[key];
  sel.addEventListener("change",()=>{state[key]=sel.value;if(onChange)onChange();render(label);});
  return add(controls,add(el("label",null,label),sel));
}
function uniq(arr){return [...new Set(arr)];}
function getMetric(m){return db.metrics[m]||[m,""]}
function choices(m){return m.map(key=>[key,getMetric(key)[0]]);}
function note(parent,message){return add(parent,el("div","rule",message))}
function facts(parent, data){
  const dl=el("dl","facts");
  for (const [k,v] of Object.entries(data)) add(dl,el("dt",null,k),el("dd",null,v??"未记录"));
  return add(parent,dl);
}
function bars(parent, rows, unit, sampleLabel="可用读数"){
  if(!rows.length)return para(parent,"这一筛选组合没有记录。","empty");
  const max=Math.max(1,...rows.map(r=>r.stat?.value??0)), panel=el("div","barrows");
  rows.forEach((r,i)=>{
    const m=r.stat, track=el("span","track"), indicator=el("i");
    indicator.style.setProperty("--width",(m?.value==null?0:100*m.value/max)+"%");
    indicator.style.setProperty("--bar",COLORS[i%COLORS.length]);track.append(indicator); track.setAttribute("aria-hidden","true");
    add(panel,add(el("div","barrow"+(m?.value==null?" missing":"")),add(el("span","barlabel",r.name),el("small",null,r.sub)),
      track,add(el("span","barvalue",m?.value==null?"未测":fmt(m.value)+" "+unit),
      m && el("small",null,sampleLabel+" "+m.n+"/"+m.total))));
  });
  return add(parent,panel);
}
function pairLayout(){
  const d=el("div","deck"), main=el("div"), side=el("aside");
  add(deck,add(d,main,side));return [main,side];
}
function metricChoices(rows){return Object.keys(db.metrics).filter(key=>rows.some(r=>key in r.metrics))}
function peers(){
  select("测试批次","peerRun",[["v1","11-28 · 三方同机历史观察"],["winquicklook","11-30 · WinQuickLook 单独补测"]],"v1",()=>{
    state.peerLane=state.peerRun==="winquicklook"?"resident-open":"idle-open";
  });
  const run=db.desktop.find(r=>r.id===state.peerRun);
  const available=run.result;
  select("场景","peerLane",uniq(available.map(r=>r.lane)).map(x=>[x,lanes[x]??x]),"idle-open");
  const inLane=available.filter(r=>r.lane===state.peerLane);
  select("文件","peerFixture",uniq(inLane.map(r=>r.fixture)).map(x=>[x,fixLabel(x)]),state.peerRun==="winquicklook"?"large.png":"small.txt");
  const rows=inLane.filter(r=>r.fixture===state.peerFixture);
  select("指标","peerMetric",choices(metricChoices(rows)),"title_ms");
  const [title,unit]=getMetric(state.peerMetric);
  const [main,side]=pairLayout();
  const left=card(main,title,"p50 · "+unit);
  para(left,(lanes[state.peerLane]??state.peerLane)+" ／ "+fixLabel(state.peerFixture),"note");
  const products=run.id==="v1"?["FlashPeek","QuickLook","PowerToys Peek"]:["WinQuickLook 3.11.11"];
  const byEntry = name => state.peerLane==="idle" && run.id==="v1" ?
    ({FlashPeek:"托盘监听器",QuickLook:"常驻预览器","PowerToys Peek":"待机 UI · 不含共享 Runner"})[name] : entries[name];
  bars(left,products.map(name=>{
    const r=rows.find(r=>r.product===name);
    return {name,sub:byEntry(name),stat:r?.metrics[state.peerMetric]};
  }),unit);
  note(left,run.id==="v1"?"同机不等于同入口或同等画质。这些是历史观察值，不作跨产品首屏排名。":"补测走 Explorer 的空格到标题且使用另一轮素材；不要与 11-28 的命令入口混排名。");
  const matrix=card(main,"逐项观察","保留失败分母");
  table(matrix,"竞品逐项观察",["产品","入口","p50","最大观测","有效 / 记录","原始状态"],products.map(product=>{
    const r=rows.find(r=>r.product===product),m=r?.metrics[state.peerMetric];
    return [product,byEntry(product),{text:fmt(m?.value),cls:m?.value!=null?"num":"na"},
      fmt(m?.max),m?m.n+"/"+m.total:"未测",r?Object.entries(r.statuses).map(([s,v])=>s+" × "+v).join(" · "):"未测"];
  }));
  const scope=card(side,"测量口径","非首帧");
  para(scope,"桌面记录中的“窗口标题出现”并不代表正确内容已渲染。封面、播放、截断和完整预览也不互换。");
  facts(scope,{"设备":run.hardware,"系统":"Windows 11 25H2（26200.9974）","观察时间":run.time,"标称采样":run.pollMs+" ms","P95":"不发布：样本 < 20"});
  links(scope,[["原始报告",run.report],["逐次 JSONL",run.raw]]);
  if(run.id==="v1"){
    const idle=card(side,"待机专用数据","另列");
    note(idle,"Peek 待机 UI 数据不含 PowerToys 共享 Runner，不能作全系统内存排名。");
    links(idle,[["Peek 待机记录","../benchmarks/windows-2026-11-28-peek-standby.jsonl"],["Peek 关闭补测","../benchmarks/windows-2026-11-28-peek-close.jsonl"]]);
  }
}
function timeline(){
  const locals=db.desktop.filter(r=>r.id!=="winquicklook");
  select("同口径分组","group",uniq(locals.map(x=>x.cohort)),"正式包请求链");
  const runs=locals.filter(r=>r.cohort===state.group);
  const all=runs.flatMap(r=>r.result.filter(x=>x.product==="FlashPeek"));
  select("场景","timeLane",uniq(all.map(r=>r.lane)).map(x=>[x,lanes[x]??x]),"idle-open");
  const inLane=all.filter(r=>r.lane===state.timeLane);
  select("文件","timeFixture",uniq(inLane.map(r=>r.fixture)).map(x=>[x,fixLabel(x)]),"video-4k.mp4");
  const rows=inLane.filter(r=>r.fixture===state.timeFixture);
  select("指标","timeMetric",choices(metricChoices(rows)),"title_ms");
  const [title,unit]=getMetric(state.timeMetric);
  const [main,side]=pairLayout();
  const c=card(main,title,"p50 · "+unit);
  para(c,(lanes[state.timeLane]??state.timeLane)+" ／ "+fixLabel(state.timeFixture),"note");
  const readings=runs.map(run=>{
    const item=run.result.find(r=>r.product==="FlashPeek" && r.fixture===state.timeFixture && r.lane===state.timeLane);
    return {name:run.label,sub:run.commit,stat:item?.metrics[state.timeMetric],run};
  });
  bars(c,readings,unit);
  if(state.group==="正式包请求链")note(c,"真实构建记录可能包含未提交改动；不能把观察差值完全归因于所列 commit，也不能代表物理空格首帧。");
  else if(state.group==="隔离桌面请求链")note(c,"隔离主测和像素专项是不同测量轮次；只给各自采到的指标，像素专项多为单次读数。");
  else note(c,"历史 v1 与后续请求链分开。失败、未核验和未捕获均保留，不把缺失补成零。");
  const t=card(main,"版本档案","按测量时间");
  table(t,"版本观察记录",["批次","提交","工作树构建","p50","最大观测","有效 / 记录","来源"],
    readings.map(({run,stat})=>[run.label,run.commit??"未记录",run.dirty==null?"未记录":run.dirty?"是":"否",fmt(stat?.value),fmt(stat?.max),
      stat?stat.n+"/"+stat.total:"未测",link("报告",run.report)]));
  const s=card(side,"分组说明","不可跨组");
  for(const name of uniq(locals.map(x=>x.cohort))){
    const count=locals.filter(r=>r.cohort===name).length;
    add(s,add(el("div","cohort"),el("b",null,name),el("small",null,count+" 条快照；每条保留原始测量方法。")));
  }
  links(s,[["方法和复跑说明","../windows-preview-benchmark.md"]]);
}
function hosted(){
  select("测量链路","ciKind",[["backend","后端同机配对"],["desktop","桌面真实画面"]],"backend");
  if(state.ciKind==="desktop")return hostedDesktop();
  const ordered=[...db.hosted].reverse();
  select("工作流记录","runner",ordered.map(r=>[r.id,"#"+r.id+" · "+r.candidate.slice(0,7) ]),ordered[0]?.id);
  const r=ordered.find(r=>r.id===state.runner);if(!r)return para(deck,"暂无入库的 CI 后端记录","empty");
  const [main,side]=pairLayout(), c=card(main,"同机配对 · 逐素材","差值<0 才表示更快");
  para(c,"统计同一次 runner 上基线和候选的后端请求启动、准备与清理，不含 UI、热键、内容像素或内存。","note");
  table(c,"CI 后端按素材对照",["素材","可比 / 尝试","基线 p50 / p95","候选 p50 / p95","配对差（ms / %）"],r.rows.map(row=>[
    row.file,{text:row.n+"/"+row.total,cls:"num"},{text:fmt(row.baseline)+" / "+fmt(row.baselineP95),cls:"num"},
    {text:fmt(row.candidate)+" / "+fmt(row.candidateP95),cls:"num"},
    {text:row.delta==null?"未测":(row.delta>0?"+":"")+fmt(row.delta)+" / "+(row.percent>0?"+":"")+fmt(row.percent)+"%",cls:"num "+(row.delta<0?"fast":row.delta>0?"slow":"")}
  ]));
  const s=card(side,"运行与基线","同一 runner");
  facts(s,{"工作流":r.id,"基线 SHA":r.baseline,"候选 SHA":r.candidate,"操作系统":r.os,"镜像":r.image,
    "素材":r.fixtures,"可比配对":r.paired+"/"+r.attempted,"计量":r.metric});
  links(s,[["GitHub 运行",r.run],["本地汇总",r.report],["逐次 JSONL",r.raw],["环境与哈希",r.metadata]]);
  note(s,"微小差异不等于确定的优化；runner 之间的绝对耗时不拼成同机趋势。");
}
function hostedDesktop(){
  const runs=[...db.hostedDesktop].reverse(), [main,side]=pairLayout();
  const c=card(main,"桌面 · 合成 Space 到正确画面","只同次 runner");
  if(!runs.length){
    para(c,"暂无入库的桌面版本配对跑分。当前证据是能力验证，不是性能基线。");
    links(c,[["查看 6 次能力验证","https://github.com/MaxMiksa/flashpeek/actions/runs/46484823632"],
      ["归档 JSON","../benchmarks/hosted-desktop/46484823632/test-space/probe.json"]]);
    note(card(side,"比较边界"),"不将测试专用注入与物理按键混算；正确颜色判据适用于显式合成素材，不代表其他格式已测。");
    return;
  }
  select("桌面工作流","ciDesktop",runs.map(r=>[r.id,"#"+r.id]),runs[0].id);
  const r=runs.find(v=>v.id===state.ciDesktop);
  const metricLabels={pixels_verified_ms:"画面已验证（ms）",peak_private_bytes:"峰值专用（MB）",peak_working_set_bytes:"峰值工作集（MB）"};
  table(c,"CI 桌面场景对照",["素材","指标","基线 p50 / 有效","候选 p50 / 有效"],r.rows.map(v=>[v.file,
    metricLabels[v.metric],fmt(v.baseline.value)+" / "+v.baseline.n,fmt(v.candidate.value)+" / "+v.candidate.n]));
  const s=card(side,"运行与基线");
  facts(s,{"基线 SHA":r.baseline,"候选 SHA":r.candidate,"操作系统":r.os,"镜像":r.image,
    "注入次数（旧／新）":(r.counts.baseline??0)+" / "+(r.counts.candidate??0)});
  links(s,[["GitHub 运行",r.run],["元数据",r.metadata],...r.blocks.map(b=>[b.name+" · "+(b.status??"无状态"),b.raw])]);
}
function archive(){
  const [main,side]=pairLayout(), c=card(main,"基线证据索引","SHA-256");
  const q=el("input");q.type="search";q.value=state.fileFilter;q.placeholder="日期、工作流编号、JSONL";
  add(controls,add(el("label",null,"筛选档案"),q));
  const results=el("div");add(c,results);
  function refresh(){
    results.replaceChildren();
    const matches=db.files.filter(f=>f.name.toLowerCase().includes(state.fileFilter.trim().toLowerCase()));
    table(results,"原始文件与校验值",["文件","大小","SHA-256"],matches.map(f=>{
      const hash=el("code","commit",f.sha256.slice(0,16)+"…");hash.title=f.sha256;
      return [link(f.name,f.url),fmt(f.bytes/1024)+" KiB",hash];
    }));
    if(!matches.length)para(results,"未找到匹配的档案。","empty");
  }
  q.addEventListener("input",()=>{state.fileFilter=q.value;refresh()});refresh();
  const s=card(side,"如何新增记录","仅归档");
  para(s,"保留原始 JSONL、环境元数据和报告。CI 产物下载后走人工归档与复核，浏览页面不触发任何工作流。");
  para(s,"目录内的实验和能力验证只作为证据存档；未达到正式跑分口径的数字不会进入竞品或版本排名。");
  links(s,[["归档格式","README.md"],["GitHub Actions","https://github.com/MaxMiksa/flashpeek/actions"]]);
}
function render(label){
  deck.replaceChildren();controls.replaceChildren();
  ({peers,timeline,hosted,archive})[state.view]();
  if(label)Array.from(controls.querySelectorAll("label")).find(x=>x.firstChild?.textContent===label)?.querySelector("select")?.focus();
}
function kpis(){
  const competitors=uniq(db.desktop.flatMap(r=>r.result.map(s=>s.product))).filter(x=>x!=="FlashPeek").length;
  const pairs=db.hosted.reduce((sum,r)=>sum+r.paired,0);
  const cards=[["LOCAL RECORDS",db.desktop.length,"桌面测量批次"],["PEER PRODUCTS",competitors,"实测竞品"],
    ["VALID PAIRS",pairs.toLocaleString("zh-CN"),"CI 后端有效配对"],["SOURCE FILES",db.files.length,"可追溯源文件"]];
  by("kpis").replaceChildren(...cards.map(([k,n,s])=>add(el("div","kpi"),el("small",null,k),el("strong",null,n),el("span",null,s))));
}
by("tabs").addEventListener("click",e=>{
  const b=e.target.closest("[data-view]");if(!b)return;
  by("tabs").querySelectorAll("button").forEach(x=>x.setAttribute("aria-pressed",String(x===b)));
  state.view=b.dataset.view;render();
});
kpis();render();
