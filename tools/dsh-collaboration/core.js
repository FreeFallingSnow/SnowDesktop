import {execFile} from 'node:child_process';
import {createHash} from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import {promisify} from 'node:util';

const execFileAsync=promisify(execFile);
// Keep the command fixed: invocation data is JSON, never PowerShell source.
// A GUI parent can leave redirected PowerShell output on the system code page.
const coordinatorBootstrap=Buffer.from("$ErrorActionPreference='Stop'; [Console]::OutputEncoding=[Text.UTF8Encoding]::new($false); $OutputEncoding=[Console]::OutputEncoding; $invocation=ConvertFrom-Json -InputObject $env:SNOWDESKTOP_DSH_COORDINATOR_ARGS; Remove-Item Env:SNOWDESKTOP_DSH_COORDINATOR_ARGS; $parameters=@{}; foreach($property in $invocation.parameters.PSObject.Properties){$parameters[$property.Name]=$property.Value}; & $invocation.script @parameters; exit $LASTEXITCODE",'utf16le').toString('base64');
function dashboardPortAt(root,configured){
 if(configured!==8765)return configured;
 const parts=['.build','dashboard','preferred-port.json'];let cursor=root;
 for(let index=0;index<parts.length;index++){
  cursor=path.join(cursor,parts[index]);let stat;
  try{stat=fs.lstatSync(cursor);}catch(error){if(error.code==='ENOENT')return configured;throw error;}
  if(stat.isSymbolicLink()||(index<2?!stat.isDirectory():!stat.isFile()))throw new Error('Dashboard port preference must stay in this checkout');
 }
 const fd=fs.openSync(cursor,'r');
 try{
  if(fs.fstatSync(fd).size>1024)throw new Error('Dashboard port preference exceeds byte budget');
  const bytes=Buffer.alloc(1025),length=fs.readSync(fd,bytes,0,bytes.length,0);
  if(length>1024)throw new Error('Dashboard port preference exceeds byte budget');
  const preference=JSON.parse(bytes.subarray(0,length).toString('utf8').replace(/^\uFEFF/,''));
  if(preference?.schemaVersion!==1||!Number.isInteger(preference.port)||preference.port<1024||preference.port>65535)throw new Error('Invalid dashboard port preference');
  return preference.port;
 }finally{fs.closeSync(fd);}
}
const allowedCommands=new Set(['task-open','task-new','task-stage','task-close','task-list','event-read','event-wait','event-ack','begin','claim','edit-verify','plan','ready','status']);
export function taskId(agentId){return 'dsh-'+createHash('sha256').update(agentId).digest('hex').slice(0,24);}
const closed=task=>Boolean(task?.closedUtc)||['completed','cancelled'].includes(task?.phase);
// Historical broadcasts remain readable, but cannot activate sessions outside
// their still-active batch. Explicitly addressed events retain their target.
export function eventInScope(state,event,id){
 if(event.target!=='*')return true;
 if(!event.batchId)return false;
 return [state.current,...(state.activeCandidates||[])].some(batch=>batch?.id===event.batchId&&batch.participants?.some(member=>member.id===id&&member.state!=='withdrawn'));
}
export function inside(root,target){const rel=path.relative(root,target);return rel===''||(!rel.startsWith('..'+path.sep)&&rel!=='..'&&!path.isAbsolute(rel));}
export function canonicalTarget(file){
 let cursor=path.resolve(file),tail=[];
 while(!fs.existsSync(cursor)){
  const parent=path.dirname(cursor);if(parent===cursor)throw new Error('No existing path ancestor');
  tail.unshift(path.basename(cursor));cursor=parent;
 }
 return path.join(fs.realpathSync.native(cursor),...tail);
}
export function stateAt(root){
 const file=path.join(root,'.build/collaboration/state.json');
 if(!fs.existsSync(file))return {schemaVersion:1,repositoryRoot:root,current:null};
 const bytes=fs.readFileSync(file);if(bytes.length>6*1024*1024)throw new Error('Coordinator metadata exceeds byte budget');
 const state=JSON.parse(bytes.toString('utf8').replace(/^\uFEFF/,''));
 if(state.schemaVersion!==1||path.resolve(state.repositoryRoot).toLowerCase()!==root.toLowerCase())throw new Error('Coordinator root/version mismatch');
 return state;
}
function fullTask(root,task){
 if(!task.archiveId)return task;
 if(!/^[a-f0-9]{32}$/.test(task.archiveId))throw new Error('Invalid task archive identity');
 const directory=path.join(root,'.build/collaboration/task-archives');
 const file=path.join(directory,task.archiveId+'.json');
 if(!fs.lstatSync(directory).isDirectory()||!fs.lstatSync(file).isFile())throw new Error('Task archive must remain in this checkout');
 const bytes=fs.readFileSync(file);
 if(createHash('sha256').update(bytes).digest('hex').slice(0,32)!==task.archiveId)throw new Error('Task archive content does not match its identity');
 const archive=JSON.parse(bytes.toString('utf8'));
 if(archive.schemaVersion!==1||path.resolve(archive.repositoryRoot).toLowerCase()!==root.toLowerCase())throw new Error('Task archive root/version mismatch');
 const records=archive.tasks.filter(record=>record.id===task.id&&record.revision===task.revision&&closed(record));
 if(records.length!==1)throw new Error('Archived task record does not match the active index');
 return records[0];
}
export function grantFor(state,id,files){
 const batch=state.current,entry=batch?.participants?.find(x=>x.id===id);
 if(!batch||batch.phase!=='editing'||!entry||entry.state!=='editing')throw new Error('Use snow_collaboration begin and claim before writing; no active editing authority.');
 for(const file of files){
  if(!entry.ownedFiles?.some(owned=>file.toLowerCase()===owned.toLowerCase()||file.toLowerCase().startsWith(owned.toLowerCase().replace(/\/$/,'')+'/')))throw new Error('Unclaimed write path: '+file);
 }
 return {batchId:batch.id,revision:entry.editRevision??0};
}
export function powershellPath(){
 const programFolders=[process.env.ProgramFiles||'C:/Program Files',process.env.ProgramW6432].filter(Boolean);
 const searchPath=(process.env.PATH||'').split(path.delimiter).map(folder=>folder.trim().replace(/^"(.*)"$/,'$1')).filter(path.isAbsolute);
 const storeAlias=process.env.LOCALAPPDATA&&path.join(process.env.LOCALAPPDATA,'Microsoft/WindowsApps/pwsh.exe');
 const candidates=[process.env.SNOWDESKTOP_ENTRY_POWERSHELL,
  ...programFolders.map(folder=>path.join(folder,'PowerShell/7/pwsh.exe')),
  ...searchPath.map(folder=>path.join(folder,'pwsh.exe')),
  path.join(process.env.SystemRoot||'C:/Windows','System32/WindowsPowerShell/v1.0/powershell.exe')];
 const found=candidates.find(file=>{
  if(!file||!path.isAbsolute(file)||!/^(pwsh|powershell)\.exe$/i.test(path.basename(file)))return false;
  if(fs.existsSync(file))return true;
  // The Microsoft Store execution alias can be spawned even when stat cannot follow it.
  if(storeAlias&&path.relative(storeAlias,file)===''){
   try{return fs.lstatSync(file).isSymbolicLink();}catch{return false;}
  }
  return false;
 });
 if(!found)throw new Error('A supported PowerShell runtime is required');return found;
}
export class CollaborationBridge{
 constructor(root,{port=8765,powershell=powershellPath(),capabilities=()=>[]}={}){
  this.root=fs.realpathSync.native(root);this.port=port;this.powershell=powershell;this.capabilities=capabilities;this.grants=new Map();
  if(!Number.isInteger(port)||port<1024||port>65535)throw new Error('Invalid dashboard port');
  this.script=path.join(this.root,'scripts/build_manager.ps1');
  if(!fs.existsSync(this.script)||!fs.existsSync(path.join(this.root,'.git')))throw new Error('Not a SnowDesktop coordinator checkout');
 }
 state(){return stateAt(this.root);}
 taskId(agentId,state=this.state()){
  const base=taskId(agentId),tasks=(state.taskLedger?.tasks||[]).filter(task=>task.adapter==='dsh'&&(task.id===base||task.continuationRoot===base));
  return tasks.sort((a,b)=>(b.generation||1)-(a.generation||1))[0]?.id||base;
 }
 grant(id,files=[]){
  const current=grantFor(this.state(),id,files),accepted=this.grants.get(id);
  if(!accepted)throw new Error('This plugin has not acquired a grant; call begin before claim or write.');
  if(current.batchId!==accepted.batchId||current.revision!==accepted.revision){this.grants.delete(id);throw new Error('Edit grant was superseded; re-evaluate and explicitly begin again.');}
  return accepted;
 }
 async call(command,id,args=[],{timeout=15000,signal}={}){
  if(!allowedCommands.has(command))throw new Error('Unsupported plugin coordinator operation');
  if(id&&!/^[a-zA-Z0-9][a-zA-Z0-9._-]{0,79}$/.test(id))throw new Error('Invalid task ID');
  const parameters={Command:command,...(id?{Participant:id}:{})};
  for(let index=0;index<args.length;index++){
   if(!/^-[A-Za-z][A-Za-z0-9]*$/.test(args[index])||/^-(Command|Participant)$/i.test(args[index]))throw new Error('Invalid coordinator argument name');
   const name=args[index].slice(1);
   if(['AdoptExistingChanges','Add','DeferBatchResult','Compact'].includes(name))parameters[name]=true;
   else{if(index+1>=args.length)throw new Error('Missing coordinator argument value');parameters[name]=args[++index];}
  }
  const invocation={script:this.script,parameters};
  const argv=['-NoProfile','-EncodedCommand',coordinatorBootstrap];
  try{
   const result=await execFileAsync(this.powershell,argv,{cwd:this.root,windowsHide:true,shell:false,timeout,signal,maxBuffer:8*1024*1024,env:{...process.env,PSExecutionPolicyPreference:'Bypass',SNOWDESKTOP_DSH_COORDINATOR_ARGS:JSON.stringify(invocation)}});
   return JSON.parse(result.stdout.replace(/^\uFEFF/,''));
  }catch(error){
   if(error.code===6&&error.stdout){return JSON.parse(error.stdout.replace(/^\uFEFF/,''));}
   const message=String(error.stderr||error.message).trim();
   throw new Error(message+(/access.*denied|拒绝访问|unauthorized|EACCES|EPERM/i.test(message)?'\nCheck scripts/build.bat diagnose in the failing tool context. Host and tool sandbox permissions can differ; ACL changes do not establish sandbox write permission. Use an authorized full-access context or external terminal; preserve the request and logs.':''));
  }
 }
 async open(agentId,name,hostParticipation){
  if(name!==undefined&&(typeof name!=='string'||!name.trim()||name.trim().length>160||/[\r\n]/.test(name)))throw new Error('open text must be a nonempty single-line task name of at most 160 characters.');
  if(hostParticipation!==undefined&&!['host','independent'].includes(hostParticipation))throw new Error('hostParticipation must be host or independent.');
  const title=name?.trim(),state=this.state();let id=this.taskId(agentId,state);
  const previous=state.taskLedger?.tasks?.find(task=>task.id===id);
  if(closed(previous)){
   this.grants.delete(id);
   if(!title)return {task:fullTask(this.root,previous),status:'closed',editingAuthority:false,next:'Use open with text to register the next task in this session.'};
   const next=await this.call('task-new',id,['-TaskName',title,...(hostParticipation?['-HostParticipation',hostParticipation]:[])]);
   id=next.task.id;
  }
  const opened=await this.call('task-open',id,['-TaskName',title||'DSH '+agentId.slice(0,12),'-Adapter','dsh','-Capabilities',this.capabilities().join(',')||'none',...(!previous&&hostParticipation?['-HostParticipation',hostParticipation]:[])]);
  const rename=title&&opened.task.displayName!==title,select=hostParticipation&&(opened.task.hostParticipation||'host')!==hostParticipation;
  if(!rename&&!select)return opened;
  const updated=await this.call('task-stage',opened.task.id,['-TaskRevision',String(opened.task.revision),...(rename?['-TaskName',title]:[]),...(select?['-HostParticipation',hostParticipation]:[])]);
  if(select)this.grants.delete(opened.task.id);
  return updated;
 }
 requireTaskName(agentId){
  const state=this.state(),task=state.taskLedger?.tasks?.find(x=>x.id===this.taskId(agentId,state));
  if(closed(task))throw new Error('The task is closed. Use snow_collaboration action="open", text="<next task goal>" before continuing in this session.');
  if(!task?.displayName?.trim()||task.displayName===task.id||task.displayName==='DSH '+agentId.slice(0,12))throw new Error('Set a specific task name before continuing: snow_collaboration action="open", text="<task goal>". A session ID is not a task name.');
 }
 async verifyWrite(agentId,file){
  const target=canonicalTarget(file);
  if(!inside(this.root,target)){
   if(inside(this.root,path.resolve(file)))throw new Error('Write path escapes the configured checkout through a link.');
   return null;
  }
  const relative=path.relative(this.root,target).replaceAll('\\','/');
  if(!relative)throw new Error('Writing the repository root is not supported');
  const state=this.state(),id=this.taskId(agentId,state),task=state.taskLedger?.tasks?.find(task=>task.id===id);
  if(task?.hostParticipation==='independent')return this.call('edit-verify',id,['-TaskRevision',String(task.revision),'-Files',relative]);
  const grant=this.grant(id,[relative]);
  return this.call('edit-verify',id,['-Batch',grant.batchId,'-Revision',String(grant.revision),'-Files',relative]);
 }
 async progress(agentId,text){
  const state=this.state(),task=state.taskLedger?.tasks?.find(x=>x.id===this.taskId(agentId,state));
  if(!task||closed(task))return {status:task?'closed':'not-registered',task:task||null,progressSaved:false,next:'Use open with text for the next task; include the final summary in close text before closing.'};
  return this.call('task-stage',task.id,['-TaskRevision',String(task.revision),'-TaskPhase',task.phase,'-Progress',text.slice(0,2000)]);
 }
 async heartbeat(agentId){
  const state=this.state(),task=state.taskLedger?.tasks?.find(x=>x.id===this.taskId(agentId,state));if(!task||closed(task))return {status:'inactive'};
  return this.open(agentId);
 }
 async snapshot(){return this.read('/api/status');}
 async read(route){
  const runLog=/^\/api\/runs\/([a-f0-9]{32})\/logs\/(product|tests|execution|stdout|stderr)$/;
  if(typeof route!=='string'||!(/^(?:\/api\/status|\/api\/batches\/[a-f0-9]{32}|\/api\/retries\/[a-f0-9]{32}\/(?:build_dashboard|build_dashboard_browser)\/[23]\/log)$/.test(route)||runLog.test(route)))throw new Error('Unsupported read-only dashboard route');
  const port=dashboardPortAt(this.root,this.port);
  const receiptFile=path.join(this.root,'.build/dashboard/server-'+port+'.json');
  const receipt=JSON.parse(fs.readFileSync(receiptFile,'utf8').replace(/^\uFEFF/,''));
  const base='http://127.0.0.1:'+port;
  const read=async route=>{
   const response=await fetch(base+route,{signal:AbortSignal.timeout(3000),redirect:'error'});
   if(!response.ok)throw new Error('Dashboard HTTP '+response.status);
   const log=runLog.exec(route);
   if(log&&Number(response.headers.get('content-length'))>8*1024*1024){await response.body?.cancel();throw new Error('Log exceeds the overlay 8 MiB download budget; original retained');}
   const bytes=await response.text();if(bytes.length>8*1024*1024||(log&&Buffer.byteLength(bytes,'utf8')>8*1024*1024))throw new Error('Dashboard response exceeds budget');
   return log?{text:bytes,fileName:log[1]+'.'+log[2]+'.log'}:JSON.parse(bytes);
  };
  const health=await read('/api/health');
  if(health.service!=='SnowDesktop build dashboard'||health.instance!==receipt.instance||health.fixture!==false||receipt.fixture!==false)throw new Error('Dashboard listener identity did not match this checkout');
  return read(route);
 }
 async operate(agentId,args,{signal}={}){
  const id=this.taskId(agentId),action=args.action;
  if(action==='status')return this.call('status',id,args.detail==='full'?[]:['-Compact']);
  if(action==='open')return this.open(agentId,args.text,args.hostParticipation);
  if(action==='progress')return this.progress(agentId,args.text||'');
  if(action==='close'){
   const task=this.state().taskLedger?.tasks?.find(task=>task.id===id);
   if(!task)throw new Error('Open a task first.');
   if(closed(task))return {status:'closed',task:fullTask(this.root,task),editingAuthority:false};
   const result=await this.call('task-close',id,['-TaskRevision',String(task.revision),'-TaskPhase','completed','-Progress',args.text||'',...(args.deferBatchResult?['-DeferBatchResult']:[])]);
   this.grants.delete(id);return result;
  }
  if(action==='begin'){
   const registered=await this.call('begin',id,['-WaitSeconds','1']);
   if(registered.hostParticipation==='independent'){this.grants.delete(id);return registered;}
   this.grants.set(id,{batchId:registered.batchId,revision:registered.editRevision});return registered;
  }
  if(action==='messages')return this.call('event-read',id,['-AfterSequence',String(args.afterSequence||0)]);
  if(action==='wait-messages'){
   const seconds=args.waitSeconds??0;
   if(!Number.isInteger(seconds)||seconds<0||seconds>86400)throw new Error('waitSeconds must be 0 (no deadline) or 1..86400');
   return this.call('event-wait',id,['-AfterSequence',String(args.afterSequence||0),'-WaitSeconds',String(seconds)],{timeout:seconds?seconds*1000+5000:0,signal});
  }
  if(action==='acknowledge')return this.call('event-ack',id,['-Sequence',String(args.sequence),'-AckLevel','agent']);
  if(this.state().taskLedger?.tasks?.find(task=>task.id===id)?.hostParticipation==='independent')throw new Error('Independent tasks use progress/close without host claim/plan/ready. Report changed paths, checks and local commits; select host participation only when host/shared work is needed.');
  const grant=this.grant(id),bound=['-Batch',grant.batchId,'-Revision',String(grant.revision)];
  if(action==='ready'){
   const result=await this.call('ready',id,bound,{timeout:35000});
   this.grants.delete(id);return {...result,executionContext:'DSH Host',next:'Observe status/messages; ready explicitly selects background waiting. A start-failed attempt requires begin/claim/plan with the new revision before retry.'};
  }
  if(action==='claim'){
   if(!args.files)throw new Error('Explicit files are required');
   if(args.claimMode!==undefined&&!['add','set'].includes(args.claimMode))throw new Error('claimMode must be add or set');
   return this.call('claim',id,[...bound,'-Files',args.files,...(args.claimMode!=='set'?['-Add']:[]),...(args.adoptExistingChanges?['-AdoptExistingChanges']:[])]);
  }
  if(action==='plan'){
   if(!args.inputs||!args.reason)throw new Error('Inputs and reviewed test mapping are required');
   return this.call('plan',id,[...bound,'-Scope',args.scope||'unknown','-Suites',args.suites||'selected','-Tests',args.tests||'','-Inputs',args.inputs,'-Reason',args.reason]);
  }
  throw new Error('Unknown plugin action');
 }
}
