// Use the production Better-Codex stager and its published protocol, not a prebuilt payload.
const {spawn}=require('node:child_process'),fs=require('node:fs'),path=require('node:path');
const {createInterface}=require('node:readline');
const {AsyncLocalStorage}=require('node:async_hooks');
const [bridge,exe,isolatedId]=process.argv.slice(2);
const stager=require(bridge);
if(stager.appId!==isolatedId||isolatedId!=='dev.bettercodex.preview-benchmark')throw Error('Isolated bridge required');
const send=(value)=>process.stdout.write(JSON.stringify(value)+'\n');
let source;
const requests=new AsyncLocalStorage();
const show=stager.createNativePreview({timeout:2200,language:'en',
  onDiagnostic:diagnostic=>{const run=requests.getStore();if(run)run.diagnostic=diagnostic;},
  start:(program,args)=>new Promise((ok,bad)=>{
  const child=spawn(program,args,{cwd:path.dirname(program),windowsHide:true,stdio:'ignore'});
  child.once('error',bad);
  child.once('spawn',()=>{
    const run=requests.getStore(),request=args[0].startsWith('--')?null:args[0];
    if(run&&request)run.request=request;
    send({type:'launcher',id:run?.id,pid:child.pid,request});
    child.unref();ok();
  });
})});
const session={id:'preview-benchmark',scope:'local-preview-benchmark'};
send({type:'driver',pid:process.pid});
createInterface({input:process.stdin}).on('line',line=>{
  const {id,file,action}=JSON.parse(line);
  if(action==='close'){
    if(source)show.dismiss(exe,source,session.id,session.scope,false).then(result=>send({id,result}),()=>send({id,error:true}));
    return;
  }
  source=file;
  const started=process.hrtime.bigint();
  const run={id};
  requests.run(run,async()=>{
    try{
      const result=await show(exe,file,{openable:false,open:async()=>{},stillCurrent:async()=>true,session});
      const elapsedMs=Number(process.hrtime.bigint()-started)/1e6;
      let notice;
      if((result==='dismissible'||result===true)&&run.request){
        try{
          const card=JSON.parse(fs.readFileSync(run.request,'utf8')).notice;
          if(['unsupported','limit','failed'].includes(card?.kind))notice={kind:card.kind,code:card.code};
        }catch{/* Superseded requests and older bridges may leave no payload. */}
      }
      send({id,result,elapsedMs,diagnostic:run.diagnostic,notice});
    }catch{send({id,error:true,diagnostic:run.diagnostic??{outcome:'failed',stage:'driver',reason:'driver-error'}});}
  });
});
