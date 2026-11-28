// Use the production Better-Codex stager and its published protocol, not a prebuilt payload.
const {spawn}=require('node:child_process'),fs=require('node:fs'),path=require('node:path');
const {createInterface}=require('node:readline');
const [bridge,exe,isolatedId]=process.argv.slice(2);
const stager=require(bridge);
if(stager.appId!==isolatedId||isolatedId!=='dev.bettercodex.preview-benchmark')throw Error('Isolated bridge required');
const send=(value)=>process.stdout.write(JSON.stringify(value)+'\n');
let source;
const show=stager.createNativePreview({timeout:6500,language:'en',start:(program,args)=>new Promise((ok,bad)=>{
  const child=spawn(program,args,{cwd:path.dirname(program),windowsHide:true,stdio:'ignore'});
  child.once('error',bad);
  child.once('spawn',()=>{
    send({type:'launcher',pid:child.pid,request:args[0].startsWith('--')?null:args[0]});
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
  show(exe,file,{openable:false,open:async()=>{},stillCurrent:async()=>true,session}).then(result=>{
    send({id,result,elapsedMs:Number(process.hrtime.bigint()-started)/1e6});
  },()=>send({id,error:true}));
});
