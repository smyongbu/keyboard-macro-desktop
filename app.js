'use strict';
const $ = id => document.getElementById(id);
const params = new URLSearchParams(location.search), demo = params.get('dev') === '1', desktop = params.get('desktop') === '1';
document.documentElement.classList.toggle('desktop-host',desktop);
let nextId=10, selectedProfile=1, selectedMacro=1, sequenceAdvanced=false, recording=null, dialogAction=null, dialogRequiresValue=true, toastTimer, saveTimer, showMacroNames=true, profileMenuAction=null, activeTest=null, ready=false, macroEnabled=true;
let defaultHold = 50, defaultGap = 30;
let triggerDispatch = "immediate";
const makeSteps=(text,hold=defaultHold,gap=defaultGap)=>Array.from(text).map(key=>({key,hold,gap}));
const makeMacro=(name='新建宏 1')=>({id:nextId++,name,enabled:true,trigger:'',behavior:'once',text:'',hold:defaultHold,gap:defaultGap,steps:[]});
let profiles=demo?[{id:1,name:'日常使用',program:'',macros:[{...makeMacro('快捷按键'),id:1,text:'e4;.,y',steps:makeSteps('e4;.,y')}]},{id:2,name:'游戏配置',program:'game.exe',macros:[{...makeMacro('连招示例'),id:3,text:"./.FFFS,.464'[]",steps:makeSteps("./.FFFS,.464'[]"),trigger:'Alt + Q'}]}]:[{id:1,name:'默认配置',program:'',macros:[]}];
const profile=()=>profiles.find(p=>p.id===selectedProfile);
const macro=()=>profile().macros.find(m=>m.id===selectedMacro);
function statePayload(){return{profiles,selectedProfile,selectedMacro,showMacroNames,macroEnabled,defaultHold,defaultGap,triggerDispatch};}
function canEditPlayback(m) {
  return profile().playbackMode === 'quickInput' && (m.behavior === 'once' || m.behavior === 'hold');
}
function usesPlayback(m) { return m && canEditPlayback(m) && m.playback?.length > 0; }
function normalizedInputMethod(value) {
  return value === 'sendInput' ? value : 'keybd_event';
}
function macroKeySummary(item){if(usesPlayback(item))return item.playback.slice(0,6).map(describeEvent).join(' · ') + (item.playback.length>6?' …':'');return item.steps.length?item.steps.map(step=>sequenceKeyLabel(step.key)).join(' '):'未添加按键';}
const desktopBridge=desktop&&!!window.chrome?.webview;
function sendMacroState(){if(!desktopBridge)return;window.chrome.webview.postMessage(JSON.stringify({type:'macro-state',enabled:macroEnabled,profile:profile(),inputMethod:profile().inputMethod || "keybd_event",triggerDispatch}));}
async function persistState(state = statePayload()) {
  const response = await fetch('/api/state', {
    method: 'POST',
    headers: {'Content-Type':'application/json'},
    body: JSON.stringify(state)
  });
  if (!response.ok) throw Error('本地配置写入失败。');
}
function queueSave(publish=true){if(!ready)return;if(publish)sendMacroState();clearTimeout(saveTimer);saveTimer=setTimeout(async()=>{try{await persistState();}catch{toast('自动保存失败，请检查本地服务。');}},120);}
async function loadState(){try{const response=await fetch('/api/state',{cache:'no-store'});if(!response.ok)return;const saved=(await response.json()).state;if(!saved||!Array.isArray(saved.profiles)||!saved.profiles.length)return;profiles=saved.profiles;profiles.forEach(item=>item.macros?.forEach(entry=>{if(typeof entry.enabled!=='boolean')entry.enabled=true;}));selectedProfile=profiles.some(item=>item.id===saved.selectedProfile)?saved.selectedProfile:profiles[0].id;const current=profile();selectedMacro=current.macros.some(item=>item.id===saved.selectedMacro)?saved.selectedMacro:current.macros[0]?.id;if(Number.isInteger(saved.defaultHold)&&saved.defaultHold>=1&&saved.defaultHold<=60000)defaultHold=saved.defaultHold;if(Number.isInteger(saved.defaultGap)&&saved.defaultGap>=0&&saved.defaultGap<=60000)defaultGap=saved.defaultGap;for(const item of profiles){item.inputMethod=normalizedInputMethod(item.inputMethod ?? saved.inputMethod);}triggerDispatch=saved.triggerDispatch==='queued'?'queued':'immediate';showMacroNames=saved.showMacroNames!==false;macroEnabled=saved.macroEnabled!==false;const ids=profiles.flatMap(item=>[item.id,...item.macros.map(entry=>entry.id)]).filter(Number.isFinite);nextId=Math.max(10,...ids)+1;}catch{toast('本地配置读取失败，已使用默认内容。');}}
function toast(message){$('toast').textContent=message;$('toast').hidden=false;clearTimeout(toastTimer);toastTimer=setTimeout(()=>$('toast').hidden=true,2800);}
function button(text,fn,cls=''){const b=document.createElement('button');b.type='button';b.textContent=text;b.className=cls;b.onclick=fn;return b;}
function profileMenuEditor(){
 if(!profileMenuAction)return null;const form=document.createElement('form');form.className='profile-menu-editor';const input=document.createElement('input');input.type='text';input.setAttribute('aria-label','新配置名称');input.value='新配置';input.required=true;const confirm=button('确定',null,'profile-menu-confirm');confirm.type='submit';form.append(input,confirm);form.onsubmit=e=>{e.preventDefault();const name=input.value.trim();if(!name){input.focus();return;}const p={id:nextId++,name,program:'',macros:[]};profiles.push(p);selectedProfile=p.id;selectedMacro=null;profileMenuAction=null;closeProfileMenu();render();};queueMicrotask(()=>{input.focus();input.select();});return form;
}
function renderList(){
 $('profile-label').textContent=profile().name;const menuItems=profiles.map(p=>{const row=document.createElement('div');row.className='profile-option-row';row.setAttribute('role','none');const item=button(p.name,()=>selectProfile(p.id),'profile-option');item.setAttribute('role','menuitemradio');item.setAttribute('aria-checked',String(p.id===selectedProfile));const remove=button('×',e=>{e.stopPropagation();deleteProfile(p.id);},'profile-remove');remove.setAttribute('role','menuitem');remove.setAttribute('aria-label','删除配置 '+p.name);remove.title='删除配置 '+p.name;row.append(item,remove);return row;});if(profileMenuAction)menuItems.push(profileMenuEditor());else{
 const actions=document.createElement('div');actions.className='profile-menu-actions';
 for(const [id,label,action,cls] of [['add-profile','＋ 添加配置',addProfile,'profile-add'],['rename-profile','重命名当前配置',renameProfile,'']]){const item=button(label,e=>{e.stopPropagation();action();},'profile-option '+cls);item.id=id;item.setAttribute('role','menuitem');actions.append(item);}
 menuItems.push(actions);
 }$('profile-menu').replaceChildren(...menuItems);$('profile-program').textContent=profile().program?(profile().programTitle?profile().programTitle+' · ':'')+profile().program:'未指定 · 全局生效';$('profile-program').title=profile().program?'点击更换当前配置的生效程序':'点击为当前配置选择生效程序';
 $('macro-count').textContent=profile().macros.length;$('macro-list').classList.toggle('compact-list',!showMacroNames);
 $('macro-list').replaceChildren(...profile().macros.map(m=>{const item=document.createElement('div');item.className=showMacroNames?'macro-item':'macro-item compact';item.setAttribute('aria-current',String(m.id===selectedMacro));const select=()=>{stopRecording();selectedMacro=m.id;render();};item.onclick=select;const label=document.createElement('span');label.className='label';if(showMacroNames){const name=document.createElement('input');name.className='macro-name-input';name.value=m.name;name.setAttribute('aria-label','宏名称');name.onclick=e=>e.stopPropagation();name.onkeydown=e=>{e.stopPropagation();if(e.key==='Enter'){e.preventDefault();name.blur();}};name.oninput=()=>{m.name=name.value;queueSave();};name.onblur=()=>{const value=name.value.trim();if(value){m.name=value;name.value=value;}else{name.value=m.name||'未命名宏';m.name=name.value;}queueSave();};label.append(name);}const source=macroKeySummary(m),choose=button(source,select,'macro-select');choose.title=source;choose.onclick=e=>{e.stopPropagation();select();};label.append(choose);const trigger=document.createElement('span');trigger.className='macro-trigger';trigger.textContent=m.behavior==='repeat'?'连发':m.trigger||'未设置';trigger.title=m.behavior==='repeat'?'单键连发':m.trigger||'未设置触发键';trigger.setAttribute('aria-label','触发键 '+trigger.textContent);choose.setAttribute('aria-label','选择宏，已设置按键 '+source+'，触发键 '+trigger.textContent);item.append(label,trigger);return item;}));
}
function render(){stopTestRepeat();renderList();const m=macro();$('editor').hidden=!m;$('empty').hidden=!!m;if(!m)return;
 const repeat=m.behavior==='repeat';$('trigger').value=m.trigger;$('trigger').hidden=repeat;$('repeat-source').hidden=!repeat;$('trigger-label').textContent=repeat?'连发方式':'触发按键';$('trigger-label').htmlFor=repeat?'behavior':'trigger';$('sequence-label').textContent=repeat?'添加连发键':'添加按键';$('sequence').placeholder=repeat?'按下要连发的按键':'按下要添加的按键';$('sequence').value='';$('hold').value=m.hold;$('gap').value=m.gap;$('gap').closest('.field').hidden=false;$('macro-enabled').checked=m.enabled!==false;renderSequenceKeys();document.querySelectorAll('[data-behavior]').forEach(b=>{const active=b.dataset.behavior===m.behavior;b.setAttribute('aria-pressed',String(active));b.tabIndex=active?0:-1;});
 $('form-error').textContent='';queueSave();
}
function insertTestText(text,notify=false){const input=$('test-output'),start=input.selectionStart??input.value.length,end=input.selectionEnd??start;input.setRangeText(text,start,end,'end');input.focus();if(notify)toast('已在软件内完成一次测试。');}
function runCurrentTest(){const m=macro();if(!m)return;if(usesPlayback(m)){startPlaybackPreview('button',m,false);return;}startTestRepeat('button',m.steps,false,false,true);toast('正在按设定时间运行一次测试。');}
function shortcutFromEvent(event){return[event.ctrlKey?'Ctrl':null,event.altKey?'Alt':null,event.shiftKey?'Shift':null,event.metaKey?'Win':null,keyName(event)].filter(Boolean).join(' + ');}
function clearTestStep(){document.querySelectorAll('.sequence-step.test-active').forEach(item=>item.classList.remove('test-active'));}
function stopTestRepeat(){if(!activeTest)return;clearTimeout(activeTest.timer);activeTest.timers?.forEach(clearTimeout);activeTest=null;clearTestStep();}
function startTestRepeat(key,steps,loop=true,stoppable=true,restart=false){if(!steps.length||activeTest?.key===key&&!restart)return;stopTestRepeat();const state={key,timer:null,index:0,stoppable,deadline:performance.now()};activeTest=state;const press=()=>{if(activeTest!==state)return;const step=steps[state.index],last=state.index===steps.length-1,element=$('sequence-keys').querySelectorAll('.sequence-step')[state.index],hold=Math.max(1,step.hold),gap=Math.max(0,step.gap),scheduledPress=state.deadline,releaseAt=performance.now()+hold,nextPress=scheduledPress+hold+gap;clearTestStep();element?.classList.add('test-active');state.timer=setTimeout(()=>{if(activeTest!==state)return;insertTestText(encodeCapturedKey(step.key));clearTestStep();if(last&&!loop){activeTest=null;return;}state.index=(state.index+1)%steps.length;state.deadline=nextPress;state.timer=setTimeout(press,Math.max(0,state.deadline-performance.now()));},Math.max(0,releaseAt-performance.now()));};press();}
function startTestHoldLast(key,steps){if(!steps.length||activeTest?.key===key)return;stopTestRepeat();const state={key,timer:null,index:0,stoppable:true};activeTest=state;const press=()=>{if(activeTest!==state)return;const step=steps[state.index],last=state.index===steps.length-1,element=$('sequence-keys').querySelectorAll('.sequence-step')[state.index];clearTestStep();element?.classList.add('test-active');if(last){insertTestText(encodeCapturedKey(step.key));return;}state.timer=setTimeout(()=>{if(activeTest!==state)return;insertTestText(encodeCapturedKey(step.key));clearTestStep();state.index++;state.timer=setTimeout(press,Math.max(0,step.gap));},Math.max(1,step.hold));};press();}
const directionSymbols = new Map([['Up','↑'], ['Left','←'], ['Down','↓'], ['Right','→']]);
const directionNames = new Map([...directionSymbols].map(([name, symbol]) => [symbol, name]));

function sequenceKeyLabel(key) {
    if (key === ' ' || key === 'Space') return '空格';
    return key.split('+').map(part => directionSymbols.get(part.trim()) ?? part).join('+');
}

function renderBasicSteps(){const target=$('sequence-keys'),m=macro(),repeat=m.behavior==='repeat',loop=m.behavior==='hold',steps=m.steps,nodes=[];target.classList.toggle('repeat-keys',repeat);target.classList.toggle('advanced-editing',sequenceAdvanced);const timing=(step,property,label,min,displayClass,inputClass)=>{if(!sequenceAdvanced){const value=document.createElement('span');value.className=displayClass;value.textContent=step[property];value.setAttribute('aria-label',`${label} ${step[property]} 毫秒`);return value;}const input=document.createElement('input');input.className='sequence-time-input '+inputClass;input.type='number';input.min=min;input.max=60000;input.value=step[property];input.setAttribute('aria-label',`${step.key} 的${label}，毫秒`);input.oninput=()=>{if(validateNumber(input)){step[property]=Number(input.value);queueSave();}};input.onblur=()=>{if(!validateNumber(input))input.value=step[property];};return input;};steps.forEach((step,index)=>{const label=sequenceKeyLabel(step.key),segment=document.createElement('span'),group=document.createElement('span'),key=button(label,()=>startRecording('sequence-edit',index),'sequence-key'),remove=button('×',e=>{e.stopPropagation();stopRecording();macro().steps.splice(index,1);syncText();},'sequence-key-remove'),hold=timing(step,'hold','按住',1,'sequence-hold','sequence-hold-input');segment.className='sequence-step';group.className='sequence-key-group';key.id='sequence-key-'+index;key.setAttribute('aria-label',`修改第 ${index+1} 个按键 ${label}，按住 ${step.hold} 毫秒，连发间隔 ${step.gap} 毫秒`);remove.setAttribute('aria-label',`删除第 ${index+1} 个按键 ${label}`);group.append(key,remove,hold);segment.append(group);if(repeat){group.append(timing(step,'gap','间隔',0,'sequence-repeat-gap','sequence-repeat-gap-input'));}else if(index<steps.length-1||loop){segment.append(timing(step,'gap',loop&&index===steps.length-1?'循环间隔':'间隔',0,'sequence-gap','sequence-gap-input'));}nodes.push(segment);});const advanced=button(sequenceAdvanced?'完成编辑':'高级编辑',()=>{sequenceAdvanced=!sequenceAdvanced;renderSequenceKeys();},'sequence-advanced');advanced.disabled=!steps.length;advanced.setAttribute('aria-pressed',String(sequenceAdvanced));advanced.setAttribute('aria-label',sequenceAdvanced?'完成逐键时间编辑':'打开高级编辑，将按键旁的按住和间隔数值改为输入框');target.replaceChildren(...nodes,advanced);}
function renderStandardSequence(){renderBasicSteps();const m=macro();if(m?.behavior!=='latch'||!m.steps.length)return;const final=$('sequence-keys').querySelector('.sequence-step:last-of-type'),timing=final?.querySelector('.sequence-hold,.sequence-hold-input');if(!timing)return;const held=document.createElement('span');held.className='sequence-hold';held.textContent='保持';held.setAttribute('aria-label','保持到松开触发键');timing.replaceWith(held);final.querySelector('.sequence-key')?.setAttribute('aria-description','保持到松开触发键');}
function renderSequenceKeys() {
  const m = macro(), custom = usesPlayback(m);
  $('sequence').closest('.sequence-entry').hidden = !!custom;
  const target = $('sequence-keys');
  if (custom) {
    const label = document.createElement('span');
    label.className = 'playback-summary';
    label.textContent = m.playback.slice(0,6).map(describeEvent).join(' → ') + (m.playback.length>6?' …':'');
    target.replaceChildren(label);
  } else renderStandardSequence();
}
function describeEvent(event) {
  if (event.action === 'wait') return '等待 ' + event.ms;
  return (event.action === 'down' ? '按下 ' : '松开 ') + event.key;
}
function startPlaybackPreview(key,m,loop) {
  stopTestRepeat();
  const state={key,stoppable:loop,timer:null};
  activeTest=state;
  let index=0;
  const advance=()=>{
    while(activeTest===state && index<m.playback.length) {
      const event=m.playback[index++];
      if(event.action==='wait' && event.ms>0) {
        state.timer=setTimeout(advance,event.ms);
        return;
      }
      if(event.action!=='wait') insertTestText(describeEvent(event)+' ');
    }
    if(loop && activeTest===state) { index=0; state.timer=setTimeout(advance,1); }
    else if(activeTest===state) activeTest=null;
  };
  advance();
}
function syncText(){macro().text=macro().steps.map(k=>k.key.length===1?k.key:'{'+k.key+'}').join('');renderSequenceKeys();renderList();queueSave();}
function appendSequence(){const value=$('sequence').value,tokens=value.match(/\{[^{}]+\}|[\s\S]/gu)||[];if(!tokens.length)return;const m=macro();m.steps.push(...tokens.map(token=>({key:token.startsWith('{')&&token.endsWith('}')?token.slice(1,-1):(directionNames.get(token) ?? token),hold:m.hold,gap:m.gap})));syncText();$('sequence').value='';}
function validateNumber(input){const valid=input.validity.valid&&input.value!=='';input.setAttribute('aria-invalid',String(!valid));$('form-error').textContent=valid?'':`时间必须是 ${input.min}～60000 的整数毫秒。`;return valid;}
function showDialog(title,description,value,action,label='名称'){stopRecording();dialogAction=action;dialogRequiresValue=true;$('dialog-title').textContent=title;$('dialog-description').textContent=description;$('dialog-description').hidden=!description;$('dialog-label').textContent=label;$('dialog-input').value=value;$('dialog-name-row').hidden=false;$('dialog-input').required=true;$('dialog-confirm').textContent='确定';$('dialog-error').textContent='';$('dialog').showModal();$('dialog-input').focus();$('dialog-input').select();}
function showConfirm(title,action){stopRecording();dialogAction=action;dialogRequiresValue=false;$('dialog-title').textContent=title;$('dialog-description').hidden=true;$('dialog-name-row').hidden=true;$('dialog-input').required=false;$('dialog-confirm').textContent='删除';$('dialog-error').textContent='';$('dialog').showModal();$('dialog-confirm').focus();}
async function loadProgramWindows(){const list=$('program-list');list.setAttribute('aria-busy','true');list.replaceChildren();try{const response=await fetch('/api/windows',{cache:'no-store'});const data=await response.json();if(!response.ok)throw Error(data.error||'读取失败');const nodes=data.windows.map(item=>{const displayName=item.name||item.executable;const choice=button('',()=>{profile().program=item.executable;profile().programTitle=displayName;renderList();queueSave();$('program-dialog').close();},'program-option');const title=document.createElement('span');title.className='program-window-title';title.textContent=displayName;const details=document.createElement('span');details.className='program-window-details';details.textContent=item.executable;choice.append(title,details);choice.setAttribute('aria-label',`选择 ${displayName}，程序 ${item.executable}`);return choice;});if(nodes.length)list.replaceChildren(...nodes);else{const empty=document.createElement('p');empty.className='program-empty';empty.textContent='没有可选择的程序';list.replaceChildren(empty);}}catch(error){const failed=document.createElement('p');failed.className='program-empty error';failed.textContent=error.message||'无法读取已打开的程序';list.replaceChildren(failed);}finally{list.setAttribute('aria-busy','false');}}
const inputMethodSelect = $('input-method');
const playbackDescriptions = {
  keybd_event: '按设置好的顺序自动按键。',
  sendInput: '换一种方式发送按键，按键顺序和间隔照原设置执行。',
  quickInput: '用键盘回收方式回放当前宏。'
};

function refreshPlaybackSettings() {
  inputMethodSelect.value = profile().playbackMode === 'quickInput'
    ? 'quickInput'
    : normalizedInputMethod(profile().inputMethod);
  $('playback-hint').textContent = playbackDescriptions[inputMethodSelect.value];
}

$('program-other-settings').onclick = () => {
  refreshPlaybackSettings();
  $('program-settings-dialog').showModal();
};
inputMethodSelect.onchange = () => {
  const method = inputMethodSelect.value;
  profile().playbackMode = method === 'quickInput' ? 'quickInput' : 'standard';
  if (method !== 'quickInput') profile().inputMethod = method;
  refreshPlaybackSettings();
  render();
  if (!macro()) queueSave();
};
function openProgramPicker(){stopRecording();$('program-dialog').showModal();loadProgramWindows();}
function nextMacroName(){const names=new Set(profile().macros.map(item=>item.name));let number=1;while(names.has('新建宏 '+number))number++;return '新建宏 '+number;}
function addMacro(){stopRecording();const m=makeMacro(nextMacroName());profile().macros.push(m);selectedMacro=m.id;render();}
function stopRecording(){const previous=recording;recording=null;document.querySelectorAll('.recording').forEach(e=>e.classList.remove('recording'));if(macro()){$('trigger').value=macro().trigger;if(previous?.type==='sequence-edit')renderSequenceKeys();}}
function startRecording(type,index=null){stopRecording();recording={type,index};const el=$(type==='trigger'?'trigger':'sequence-key-'+index);el.classList.add('recording');if(type==='trigger')el.value='按下触发键';else el.textContent='请按键…';}
const keyName=e=>({ ' ':'Space',ArrowUp:'Up',ArrowDown:'Down',ArrowLeft:'Left',ArrowRight:'Right',Control:'Ctrl',Meta:'Win',Escape:'Esc' }[e.key]|| (e.key.length===1?e.key.toUpperCase():e.key));
const physicalKeyName=e=>{if(/^Key[A-Z]$/.test(e.code))return e.code.slice(3).toLowerCase();if(/^Digit\d$/.test(e.code))return e.code.slice(5);if(/^Numpad\d$/.test(e.code))return 'Num'+e.code.slice(6);const byCode={Space:'Space',Semicolon:';',Period:'.',Comma:',',Quote:"'",Slash:'/',Backslash:'\\',BracketLeft:'[',BracketRight:']',Minus:'-',Equal:'=',Backquote:'`'}[e.code];if(byCode)return byCode;if(['Process','Unidentified','Dead'].includes(e.key))return '';return keyName(e);};
document.addEventListener('keydown',e=>{if(!recording)return;e.preventDefault();e.stopPropagation();if(e.key==='Escape'){stopRecording();return;}if(['Control','Alt','Shift','Meta'].includes(e.key))return;const {type,index}=recording,key=keyName(e);if(type==='trigger')macro().trigger=[e.ctrlKey?'Ctrl':null,e.altKey?'Alt':null,e.shiftKey?'Shift':null,e.metaKey?'Win':null,key].filter(Boolean).join(' + ');else{macro().steps[index].key=e.key.length===1?e.key:key;syncText();}stopRecording();render();},true);
window.addEventListener('blur',()=>{if(recording)stopRecording();});
function closeProfileMenu(){$('profile-menu').hidden=true;$('profile-toggle').setAttribute('aria-expanded','false');profileMenuAction=null;}
function selectProfile(id){stopRecording();selectedProfile=id;selectedMacro=profile().macros[0]?.id;closeProfileMenu();render();if(!macro())queueSave();}
function editProfileInMenu(action){profileMenuAction=action;$('profile-menu').hidden=false;$('profile-toggle').setAttribute('aria-expanded','true');renderList();}
function addProfile(){editProfileInMenu('add');}
function closeInlineRename(){$('profile-rename-form').hidden=true;$('profile-current').hidden=false;}
function renameProfile(){closeProfileMenu();$('profile-current').hidden=true;$('profile-rename-form').hidden=false;$('profile-rename-input').value=profile().name;$('profile-rename-input').focus();$('profile-rename-input').select();}
function deleteProfile(id=selectedProfile){const target=profiles.find(p=>p.id===id);if(!target)return;closeInlineRename();closeProfileMenu();if(profiles.length===1){toast('至少保留一个配置。');return;}showConfirm('删除配置“'+target.name+'”？',()=>{const index=profiles.findIndex(p=>p.id===id);if(index<0||profiles.length===1)return;profiles.splice(index,1);if(selectedProfile===id){selectedProfile=profiles[0].id;selectedMacro=profile().macros[0]?.id;}render();});}
$('profile-toggle').onclick=()=>{const opening=$('profile-menu').hidden;if(!opening)profileMenuAction=null;$('profile-menu').hidden=!opening;$('profile-toggle').setAttribute('aria-expanded',String(opening));if(opening){renderList();$('profile-menu').querySelector('[aria-checked="true"]')?.focus();}};
$('profile').onclick=()=>$('profile-toggle').click();
document.addEventListener('click',e=>{if(!e.target.closest('.profile-picker'))closeProfileMenu();});
document.addEventListener('keydown',e=>{if(e.key==='Escape'&&!$('profile-menu').hidden){e.preventDefault();closeProfileMenu();$('profile').focus();}});
$('profile-rename-form').onsubmit=e=>{e.preventDefault();const name=$('profile-rename-input').value.trim();if(!name){$('profile-rename-input').focus();return;}profile().name=name;closeInlineRename();renderList();queueSave();$('profile').focus();};
$('profile-rename-input').onkeydown=e=>{if(e.key==='Escape'){e.preventDefault();closeInlineRename();$('profile').focus();}};
$('add-macro').onclick=addMacro;$('empty-add').onclick=addMacro;
$('delete-macro').onclick=()=>{stopRecording();const list=profile().macros,index=list.indexOf(macro());if(index<0)return;list.splice(index,1);selectedMacro=list[Math.min(index,list.length-1)]?.id;render();queueSave();};
$('profile-program').onclick=openProgramPicker;$('program-refresh').onclick=loadProgramWindows;$('program-global').onclick=()=>{profile().program='';profile().programTitle='';renderList();queueSave();$('program-dialog').close();};$('program-close').onclick=()=>$('program-dialog').close();
$('trigger').onfocus=()=>startRecording('trigger');document.querySelectorAll('[data-behavior]').forEach((b,_,buttons)=>{b.onclick=()=>{macro().behavior=b.dataset.behavior;render();b.focus();};b.onkeydown=e=>{if(!['ArrowLeft','ArrowRight','Home','End'].includes(e.key))return;e.preventDefault();const list=[...buttons],i=list.indexOf(b),next=e.key==='Home'?0:e.key==='End'?list.length-1:(i+(e.key==='ArrowRight'?1:list.length-1))%list.length;list[next].click();};});
$('show-macro-names').onchange=e=>{showMacroNames=e.target.checked;render();queueSave();};
$('macro-enabled').onchange=e=>{const m=macro();if(!m)return;m.enabled=e.target.checked;render();toast(m.enabled?'当前宏已启用。':'当前宏已停用，仍可在下方测试。');};
$('enable-macros').onchange=e=>{if(!desktopBridge){e.target.checked=macroEnabled;toast('全局宏只能在桌面软件中启用。');return;}macroEnabled=e.target.checked;queueSave();toast(macroEnabled?'正在启用全局宏…':'宏已关闭。');};
function encodeCapturedKey(key) {
 return directionSymbols.get(key) ?? (key.length === 1 ? key : '{'+key+'}');
}

function captureSequenceKey(event, key) {
 const input = event.currentTarget;
 if (event.repeat) return;
 if (key === 'Backspace') {
   const tokens = input.value.match(/\{[^{}]+\}|[\s\S]/gu) ?? [];
   tokens.pop();
   input.value = tokens.join('');
 } else if (key === 'Delete') {
   input.value = '';
 } else if (key) {
   const encoded = encodeCapturedKey(key);
   if (input.maxLength < 0 || input.value.length + encoded.length <= input.maxLength) {
     input.value += encoded;
   }
 }
}

$('sequence').onkeydown = event => {
 event.preventDefault();
 event.stopPropagation();
 captureSequenceKey(event, physicalKeyName(event));
};
$('sequence').onpaste = event => event.preventDefault();
$('sequence').ondrop = event => event.preventDefault();
$('add-sequence').onclick = appendSequence;

$('test-output').onkeydown = event => {
 if (recording) return;
 const m = macro();
 const pressed = physicalKeyName(event).toLowerCase();
 const step = m?.behavior === 'repeat' && m.steps.find(item => item.key.toLowerCase() === pressed);
 const trigger = m?.behavior !== 'repeat' && m?.trigger && shortcutFromEvent(event).toLowerCase() === m.trigger.toLowerCase();
 if (!step && !trigger && event.key === 'Tab' && !event.ctrlKey && !event.altKey && !event.metaKey) return;
 event.preventDefault();
 event.stopPropagation();
 if (step) {
   startTestRepeat('repeat:'+pressed, [step]);
 } else if (trigger) {
   const key = m.trigger.toLowerCase();
   if (usesPlayback(m)) {
     if (!event.repeat) startPlaybackPreview((m.behavior === 'hold' ? 'hold:' : 'once:') + key,m,m.behavior === 'hold');
   } else if (m.behavior === 'hold') startTestRepeat('hold:'+key, m.steps);
   else if (m.behavior === 'latch') startTestHoldLast('latch:'+key, m.steps);
   else if (!event.repeat) startTestRepeat('once:'+key, m.steps, false, false);
 } else {
   captureSequenceKey(event, physicalKeyName(event));
 }
};
$('test-output').addEventListener('keyup',e=>{if(!activeTest?.key.startsWith('latch:'))return;const expected=activeTest.key.slice(6).split(' + ').at(-1),released=keyName(e).toLowerCase(),pressed=physicalKeyName(e).toLowerCase();if(expected===released||expected===pressed)stopTestRepeat();});
$('test-output').onkeyup=e=>{if(!activeTest?.stoppable)return;const released=keyName(e).toLowerCase(),pressed=physicalKeyName(e).toLowerCase();if(activeTest.key.startsWith('hold:')||activeTest.key===`repeat:${pressed}`||activeTest.key===`repeat:${released}`)stopTestRepeat();};
$('test-output').addEventListener('blur',stopTestRepeat);
for(const [id,property,stepProperty]of [['hold','hold','hold'],['gap','gap','gap']]){$(id).oninput=e=>{if(!validateNumber(e.target))return;macro()[property]=Number(e.target.value);if(stepProperty)macro().steps.forEach(k=>k[stepProperty]=macro()[property]);renderSequenceKeys();queueSave();};}
$('run-test').onclick=runCurrentTest;
$('clear-test').onclick = () => {
 stopTestRepeat();
 const input = $('test-output');
 input.value = '';
 input.focus();
};
$('dialog-close').onclick=$('dialog-cancel').onclick=()=>$('dialog').close();
$('dialog-form').onsubmit=e=>{e.preventDefault();const value=$('dialog-input').value.trim();if(dialogRequiresValue&&!value){$('dialog-error').textContent='请填写内容。';return;}try{dialogAction(dialogRequiresValue?value:undefined);$('dialog').close();}catch(error){$('dialog-error').textContent=error.message;}};
const sendWindowCommand=command=>window.chrome?.webview?.postMessage(command),topBar=document.querySelector('.top');
$('window-minimize').onclick=()=>sendWindowCommand('minimize');$('window-close').onclick=()=>sendWindowCommand('close');
topBar.addEventListener('mousedown',event=>{if(event.button===0&&!event.target.closest('button,input,label,.profile-picker'))sendWindowCommand('drag');});
if(desktopBridge)window.chrome.webview.addEventListener('message',event=>{const data=event.data;
 if(data?.type==='macro-toggle-result'&&ready){
   macroEnabled=!!data.enabled;
   $('enable-macros').checked=macroEnabled;
   queueSave(false);
   if(!macroEnabled)toast('宏已关闭。');
   return;
 }
 if(data?.type==='toggle-macros'&&ready){
   const enabled=$('enable-macros');
   enabled.checked=!enabled.checked;
   enabled.dispatchEvent(new Event('change'));
   return;
 }
 if(!data||data.type!=='macro-status')return;macroEnabled=!!data.enabled;$('enable-macros').checked=macroEnabled;if(data.message)toast(data.message);});
loadState().finally(()=>{ready=true;$('show-macro-names').checked=showMacroNames;$('enable-macros').checked=macroEnabled;$('enable-macros').disabled=false;$('enable-macros-control').title=desktopBridge?'在设置中查看宏总开关快捷键':'仅桌面软件可用；点击可查看说明';render();sendMacroState();});

const shortcutDialog = $('shortcut-dialog');
const shortcutSelect = $('shortcut-key');
const shortcutSave = $('shortcut-save');
const defaultHoldInput = $('default-hold');
const defaultGapInput = $('default-gap');
const triggerDispatchSelect = $('trigger-dispatch');
const shortcutCancel = $('shortcut-cancel');
let pendingSettings;

async function saveSettings(settings) {
  try {
    clearTimeout(saveTimer);
    await persistState({...statePayload(), ...settings});
    const processingChanged = triggerDispatch !== settings.triggerDispatch;
    ({defaultHold, defaultGap, triggerDispatch} = settings);
    if (processingChanged) sendMacroState();
    shortcutDialog.close();
    toast('设置已保存。');
  } catch {
    $('shortcut-error').textContent = '保存按键设置失败，请重试。';
  } finally {
    shortcutSave.disabled = false;
    shortcutCancel.disabled = false;
  }
}
for (let key = 1; key <= 12; key++) shortcutSelect.add(new Option('F' + key, String(key)));
let previewShortcut = Number(localStorage.getItem('macro-toggle-preview')) || 8;

$('shortcut-settings').onclick = () => {
  stopRecording();
  $('shortcut-error').textContent = '';
  defaultHoldInput.value = defaultHold;
  defaultGapInput.value = defaultGap;
  triggerDispatchSelect.value = triggerDispatch;
  pendingSettings = null;
  shortcutSelect.value = String(desktopBridge ? 8 : previewShortcut);
  if (!desktopBridge) {
    $('trigger-dispatch-row').hidden = false;
  }
  shortcutSave.disabled = desktopBridge;
  shortcutDialog.showModal();
  if (desktopBridge) window.chrome.webview.postMessage(JSON.stringify({type:'shortcut-get'}));
};
shortcutCancel.onclick = () => shortcutDialog.close();
shortcutDialog.addEventListener('cancel', event => {
  if (shortcutCancel.disabled) event.preventDefault();
});
$('shortcut-form').onsubmit = event => {
  event.preventDefault();
  if (shortcutSave.disabled) return;
  const key = Number(shortcutSelect.value);
  if (!defaultHoldInput.reportValidity() || !defaultGapInput.reportValidity()) return;
  const settings = {
    defaultHold: defaultHoldInput.valueAsNumber,
    defaultGap: defaultGapInput.valueAsNumber,
    triggerDispatch: triggerDispatchSelect.value
  };
  shortcutSave.disabled = true;
  shortcutCancel.disabled = true;
  $('shortcut-error').textContent = '';
  if (desktopBridge) {
    pendingSettings = settings;
    window.chrome.webview.postMessage(JSON.stringify({type:'shortcut-set', key}));
    return;
  }
  previewShortcut = key;
  localStorage.setItem('macro-toggle-preview', String(key));
  void saveSettings(settings);
};
if (desktopBridge) window.chrome.webview.addEventListener('message', ({data}) => {
  if (data?.type !== 'shortcut-result' || !shortcutDialog.open) return;
  $('trigger-dispatch-row').hidden = data.triggerDispatchSupported !== true;
  shortcutSelect.value = String(data.key);
  if (data.saved && pendingSettings) {
    const settings = pendingSettings;
    pendingSettings = null;
    void saveSettings(settings);
    return;
  }
  pendingSettings = null;
  shortcutSave.disabled = false;
  shortcutCancel.disabled = false;
  if (data.error) $('shortcut-error').textContent = data.error;
});
