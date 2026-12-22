'use strict';
const $ = id => document.getElementById(id);
const webExperience = document.documentElement.hasAttribute('data-web-experience');
const params = new URLSearchParams(location.search);
const demo = params.get('dev') === '1' || webExperience;
const nativePage = document.documentElement.hasAttribute('data-native');
const desktop = nativePage || (!webExperience && params.get('desktop') === '1');
document.documentElement.classList.toggle('desktop-host',desktop);
document.documentElement.classList.toggle('preview-host', demo && !desktop && !webExperience);
let nextId=10, selectedProfile=1, selectedMacro=1, recording=null, dialogAction=null, dialogRequiresValue=true, toastTimer, saveTimer, showMacroNames=false, profileMenuAction=null, activeTest=null, ready=false, macroEnabled=true;
let defaultHold = 50, defaultGap = 30, showLoopNotice = true;
let recordStartKey = '';
const makeSteps=(text,hold=defaultHold,gap=defaultGap)=>Array.from(text).map(key=>({key,hold,gap}));
const makeMacro=(name='新建宏 1')=>({id:nextId++,name,enabled:true,trigger:'',behavior:'once',text:'',hold:defaultHold,gap:defaultGap,steps:[]});
let profiles=demo?[{id:1,name:'日常使用',program:'',macros:[{...makeMacro('快捷按键'),id:1,text:'e4;.,y',steps:makeSteps('e4;.,y')}]},{id:2,name:'游戏配置',program:'game.exe',macros:[{...makeMacro('连招示例'),id:3,text:"./.FFFS,.464'[]",steps:makeSteps("./.FFFS,.464'[]"),trigger:'Alt + Q'}]}]:[{id:1,name:'默认配置',program:'',macros:[]}];
const profile=()=>profiles.find(p=>p.id===selectedProfile);
const macro=()=>profile().macros.find(m=>m.id===selectedMacro);
// 新建的空宏可在编辑器里操作，写入配置时只保存已有动作的宏。
let newMacroDraft = null;
function isNewEmptyMacro(item) {
  return Boolean(item && newMacroDraft?.item === item && !item.steps.length && !item.recording?.events.length);
}
function savedProfile(item) {
  if (newMacroDraft?.owner !== item || !isNewEmptyMacro(newMacroDraft.item)) return item;
  return {...item, macros:item.macros.filter(m => m !== newMacroDraft.item)};
}
function statePayload() {
  const draftSelected = isNewEmptyMacro(macro());
  return {profiles:profiles.map(savedProfile), selectedProfile,
    selectedMacro:draftSelected ? newMacroDraft.previousId : selectedMacro,
    darkMode:darkMode.checked, showMacroNames, macroEnabled, defaultHold, defaultGap, showLoopNotice, recordStartKey};
}
function discardEmptyMacro() {
  const pending = newMacroDraft;
  const empty = isNewEmptyMacro(pending?.item);
  newMacroDraft = null;
  if (!empty) return;
  const {owner, item, previousId} = pending;
  const index = owner.macros.indexOf(item);
  if (index >= 0) owner.macros.splice(index, 1);
  if (selectedProfile === owner.id && selectedMacro === item.id) {
    selectedMacro = owner.macros.find(m => m.id === previousId)?.id ?? owner.macros[0]?.id;
  }
}
function cancelNewMacro(item) {
  if (!isNewEmptyMacro(item)) return false;
  stopRecording();
  discardEmptyMacro();
  render();
  if (!macro()) queueSave();
  $('add-macro').focus({preventScroll:true});
  return true;
}
function reconcileNewMacro() {
  if (newMacroDraft && (macro() !== newMacroDraft.item || !isNewEmptyMacro(newMacroDraft.item))) discardEmptyMacro();
  const item = macro(), pending = isNewEmptyMacro(item);
  const remove = $('delete-macro');
  remove.hidden = pending && !!item.recording;
  remove.textContent = pending ? '取消添加' : '删除宏';
}
function canEditPlayback(m) {
  return profile().playbackMode === 'quickInput' && (m.behavior === 'once' || m.behavior === 'hold');
}
function usesPlayback(m) { return m && canEditPlayback(m) && m.playback?.length > 0; }
function macroKeySummary(item){
 if(item.recording)return recorder.summary(item.recording);
 if(usesPlayback(item))return item.playback.slice(0,6).map(describeEvent).join(' · ') + (item.playback.length>6?' …':'');return item.steps.length?item.steps.map(step=>sequenceKeyLabel(step.key)).join(' '):'未添加按键';}
const desktopBridge=desktop&&!!window.chrome?.webview;
// 内存页面没有 HTTP 来源。桌面版通过现有 WebView2 消息通道访问本地接口。
const pendingRequests = new Map();
let requestId = 0;
if (nativePage) window.chrome.webview.addEventListener('message', ({data}) => {
  if (data?.type !== 'api-response') return;
  pendingRequests.get(data.id)?.(data);
});
function appRequest(path, options = {}) {
  if (!nativePage) return fetch(path, options);
  const id = ++requestId;
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(Error('本地接口响应超时')), 10000);
    pendingRequests.set(id, ({status, data}) => {
      clearTimeout(timer);
      resolve({ok: status === 200, json: async () => data});
    });
    window.chrome.webview.postMessage(JSON.stringify({
      type: 'api-request', id, path, method: options.method || 'GET', body: options.body || ''
    }));
  }).finally(() => pendingRequests.delete(id));
}
function sendMacroState(){if(!desktopBridge)return;window.chrome.webview.postMessage(JSON.stringify({type:'macro-state',enabled:macroEnabled,showLoopNotice,profile:savedProfile(profile())}));}
const mousePathDemo = demo && !webExperience && params.get('sample') === 'mouse-path';
const previewStateKey = webExperience ? 'key-assistant.bilibili-toy.v1'
  : mousePathDemo ? 'key-assistant.dev.mouse-path' : 'key-assistant.dev.state';
const mousePathSampleId = webExperience ? 2 : 1;
const canRestoreMouseSample = mousePathDemo || webExperience;
function makeMousePathSample() {
  const sample = {...makeMacro('示例 · 鼠标轨迹'), id:mousePathSampleId};
  sample.recording = {preserveStart:true, keyboard:false, mouse:true, events:[
    {at:200, action:'move', x:120, y:210},
    {at:330, action:'move', x:196, y:150},
    {at:460, action:'move', x:290, y:116},
    {at:590, action:'move', x:395, y:112},
    {at:720, action:'move', x:502, y:132},
    {at:850, action:'move', x:590, y:174},
    {at:980, action:'move', x:658, y:232},
    {at:1100, action:'mouseDown', button:0, x:695, y:275},
    {at:1160, action:'mouseUp', button:0, x:695, y:275},
    {at:1400, action:'move', x:654, y:344},
    {at:1530, action:'move', x:574, y:396},
    {at:1660, action:'move', x:480, y:414},
    {at:1790, action:'move', x:375, y:402},
    {at:1920, action:'move', x:273, y:364},
    {at:2050, action:'move', x:196, y:312},
    {at:2180, action:'mouseDown', button:2, x:150, y:258},
    {at:2240, action:'mouseUp', button:2, x:150, y:258}
  ]};
  return sample;
}
const hasMousePathSample = () => profiles.some(p => p.macros.some(item => item.id === mousePathSampleId));
if (webExperience) {
  const keys = {...makeMacro('示例 · 按键序列'), id:1, text:'123', steps:makeSteps('123'), trigger:'G'};
  profiles = [{id:1, name:'体验配置', program:'', macros:[keys, makeMousePathSample()]}];
  macroEnabled = false;
} else if (mousePathDemo) {
  profiles = [{id:1, name:'鼠标轨迹演示', program:'', macros:[makeMousePathSample()]}];
  macroEnabled = false;
}
// 开发页在浏览器私有目录内分文件保存。页面关闭时，待写入内容留到下次打开恢复。
const splitPreview = demo && !webExperience && !mousePathDemo && !!navigator.storage?.getDirectory && !!navigator.locks && !!crypto.randomUUID;
const pendingKey = previewStateKey + '.pending';
let storageBlocked = false;

async function previewFolder() {
  const root = await navigator.storage.getDirectory();
  return root.getDirectoryHandle('按键助手配置', {create:true});
}
async function readPreviewFile(folder, filename) {
  if (!/^\d+-[a-f0-9-]+\.json$/.test(filename)) throw Error('配置文件名无效');
  const handle = await folder.getFileHandle(filename);
  return (await handle.getFile()).text();
}
async function readExistingPreview(folder, filename) {
  try {
    return await readPreviewFile(folder, filename);
  } catch (error) {
    if (error.name === 'NotFoundError') return null;
    throw error;
  }
}
async function flushPreview() {
  const pending = localStorage.getItem(pendingKey);
  if (!pending) return;
  const {profiles:items, ...settings} = JSON.parse(pending);
  const previous = JSON.parse(localStorage.getItem(previewStateKey))?.profileFiles || {};
  const folder = await previewFolder();
  const profileFiles = {};
  const created = [];
  try {
    for (const item of items) {
      const content = JSON.stringify(item);
      const old = previous[item.id];
      if (old && await readExistingPreview(folder, old) === content) {
        profileFiles[item.id] = old;
        continue;
      }
      const filename = item.id + '-' + crypto.randomUUID() + '.json';
      const file = await folder.getFileHandle(filename, {create:true});
      created.push(filename);
      const stream = await file.createWritable();
      await stream.write(content);
      await stream.close();
      profileFiles[item.id] = filename;
    }
    const order = items.map(item => item.id);
    // 索引和恢复副本一起更新，浏览器清理私有目录后仍能恢复宏。
    localStorage.setItem(previewStateKey, JSON.stringify({...settings, order, profileFiles, backup:items}));
  } catch (error) {
    await Promise.allSettled(created.map(name => folder.removeEntry(name)));
    throw error;
  }
  if (localStorage.getItem(pendingKey) === pending) localStorage.removeItem(pendingKey);
  const obsolete = Object.keys(previous).filter(id =>
    previous[id] !== profileFiles[id] && /^\d+-[a-f0-9-]+\.json$/.test(previous[id]));
  await Promise.allSettled(obsolete.map(id => folder.removeEntry(previous[id])));
}
async function loadPreview() {
  await flushPreview();
  const saved = JSON.parse(localStorage.getItem(previewStateKey));
  if (!saved) return null;
  if (Array.isArray(saved.profiles)) {
    localStorage.setItem(pendingKey, JSON.stringify(saved));
    await flushPreview();
    return saved;
  }
  const {order, profileFiles, backup, ...settings} = saved;
  const folder = await previewFolder();
  const items = [];
  let missing = 0;
  let repair = false;
  for (const id of order) {
    const content = await readExistingPreview(folder, profileFiles[id]);
    const item = content === null ? backup?.find(entry => entry.id === id) : JSON.parse(content);
    if (content === null) {
      repair = true;
      if (!item) {
        missing++;
        continue;
      }
    }
    if (item.id !== id || !Array.isArray(item.macros)) throw Error('配置文件不匹配');
    items.push(item);
  }
  if (missing) {
    // 保留原索引，避免新配置覆盖仍可找回的文件引用。
    localStorage.setItem(previewStateKey + '.missing.' + Date.now(), JSON.stringify(saved));
    toast(items.length ? '部分配置文件缺失，已加载其余配置。' : '原配置文件缺失，已加载示例配置。');
  }
  const state = {...settings, profiles:items.length ? items : profiles};
  if (repair || !backup) {
    localStorage.setItem(pendingKey, JSON.stringify(state));
    await flushPreview();
  }
  return state;
}
async function persistState(state = statePayload()) {
  if (storageBlocked) throw Error('配置读取失败，已暂停写入。');
  if (splitPreview) {
    localStorage.setItem(pendingKey, JSON.stringify(state));
    return navigator.locks.request(previewStateKey, flushPreview);
  }
  if (demo) {
    localStorage.setItem(previewStateKey, JSON.stringify(state));
    return;
  }
  const response = await appRequest('/api/state', {
    method: 'POST',
    headers: {'Content-Type':'application/json'},
    body: JSON.stringify(state)
  });
  if (!response.ok) throw Error('本地配置写入失败。');
}
function queueSave(publish = true) {
  if (!ready || storageBlocked) return;
  if (publish) sendMacroState();
  clearTimeout(saveTimer);
  saveTimer = setTimeout(async () => {
    saveTimer = null;
    try {
      await persistState();
    } catch {
      toast(demo ? '自动保存失败，请检查浏览器存储空间。' : '自动保存失败，请检查本地服务。');
    }
  }, 120);
}
if (demo) window.addEventListener('pagehide', () => {
  if (ready && saveTimer) {
    clearTimeout(saveTimer);
    saveTimer = null;
    void persistState().catch(() => toast('浏览器存储失败。'));
  }
});
async function readState() {
  if (splitPreview) return navigator.locks.request(previewStateKey, loadPreview);
  if (demo) {
    const saved = JSON.parse(localStorage.getItem(previewStateKey));
    if (saved?.profileFiles) throw Error('浏览器无法访问配置目录');
    return saved;
  }
  const response = await appRequest('/api/state', {cache:'no-store'});
  if (!response.ok) throw Error('配置读取失败');
  return (await response.json()).state;
}
const darkMode = $('dark-mode');
function applyTheme(enabled) {
  darkMode.checked = enabled;
  document.documentElement.classList.toggle('dark', enabled);
}
darkMode.onchange = () => {
  applyTheme(darkMode.checked);
  queueSave(false);
};

async function loadState(){
  try {
    const saved = await readState();
    applyTheme(saved?.darkMode === true);
    if(!saved||!Array.isArray(saved.profiles)||!saved.profiles.length)return;profiles=saved.profiles;profiles.forEach(item=>item.macros?.forEach(entry=>{if(typeof entry.enabled!=='boolean')entry.enabled=true;normalizeStepHolds(entry);}));selectedProfile=profiles.some(item=>item.id===saved.selectedProfile)?saved.selectedProfile:profiles[0].id;const current=profile();selectedMacro=current.macros.some(item=>item.id===saved.selectedMacro)?saved.selectedMacro:current.macros[0]?.id;if(Number.isInteger(saved.defaultHold)&&saved.defaultHold>=1&&saved.defaultHold<=60000)defaultHold=saved.defaultHold;if(Number.isInteger(saved.defaultGap)&&saved.defaultGap>=0&&saved.defaultGap<=60000)defaultGap=saved.defaultGap;for(const item of profiles){item.inputMethod='keybd_event';}recordStartKey=/^F(?:[1-9]|1[0-2])$/.test(saved.recordStartKey) ? saved.recordStartKey : '';showLoopNotice=saved.showLoopNotice!==false;showMacroNames=saved.showMacroNames===true;macroEnabled=saved.macroEnabled!==false;const ids=profiles.flatMap(item=>[item.id,...item.macros.map(entry=>entry.id)]).filter(Number.isFinite);nextId=Math.max(10,...ids)+1;}catch{storageBlocked=true;toast('配置读取失败，已暂停保存。请检查配置文件后重新打开。');}}
function toast(message){$('toast').textContent=message;$('toast').hidden=false;clearTimeout(toastTimer);toastTimer=setTimeout(()=>$('toast').hidden=true,2800);}
function button(text,fn,cls=''){const b=document.createElement('button');b.type='button';b.textContent=text;b.className=cls;b.onclick=fn;return b;}
function profileMenuEditor(){
 if(!profileMenuAction)return null;const form=document.createElement('form');form.className='profile-menu-editor';const input=document.createElement('input');input.type='text';input.setAttribute('aria-label','新配置名称');input.value='新配置';input.required=true;const confirm=button('确定',null,'profile-menu-confirm');confirm.type='submit';form.append(input,confirm);form.onsubmit=e=>{e.preventDefault();const name=input.value.trim();if(!name){input.focus();return;}const p={id:nextId++,name,program:'',macros:[]};profiles.push(p);selectedProfile=p.id;selectedMacro=null;profileMenuAction=null;closeProfileMenu();render();};queueMicrotask(()=>{input.focus();input.select();});return form;
}
function renderList(){
 $('restore-mouse-sample').hidden = !canRestoreMouseSample || hasMousePathSample();
 $('profile-label').textContent=profile().name;const menuItems=profiles.map(p=>{const row=document.createElement('div');row.className='profile-option-row';row.setAttribute('role','none');const item=button(p.name,()=>selectProfile(p.id),'profile-option');item.setAttribute('role','menuitemradio');item.setAttribute('aria-checked',String(p.id===selectedProfile));const remove=button('×',e=>{e.stopPropagation();deleteProfile(p.id);},'profile-remove');remove.setAttribute('role','menuitem');remove.setAttribute('aria-label','删除配置 '+p.name);remove.title='删除配置 '+p.name;row.append(item,remove);return row;});if(profileMenuAction)menuItems.push(profileMenuEditor());else{
 const actions=document.createElement('div');actions.className='profile-menu-actions';
 const profileActions = [['add-profile','＋ 添加配置',addProfile,'profile-add']];
 if (!webExperience) profileActions.push(['rename-profile','重命名当前配置',renameProfile,'']);
 for(const [id,label,action,cls] of profileActions){const item=button(label,e=>{e.stopPropagation();action();},'profile-option '+cls);item.id=id;item.setAttribute('role','menuitem');actions.append(item);}
 menuItems.push(actions);
 }$('profile-menu').replaceChildren(...menuItems);$('profile-program').textContent=profile().program?(profile().programTitle?profile().programTitle+' · ':'')+profile().program:'未指定 · 全局生效';$('profile-program').title=profile().program?'点击更换当前配置的生效程序':'点击为当前配置选择生效程序';
 $('macro-count').textContent=profile().macros.length;$('macro-list').classList.toggle('compact-list',!showMacroNames);
 $('macro-list').replaceChildren(...profile().macros.map(m=>{const item=document.createElement('div');item.className=showMacroNames?'macro-item':'macro-item compact';item.setAttribute('aria-current',String(m.id===selectedMacro));const select=()=>{stopRecording();selectedMacro=m.id;render();};item.onclick=select;const label=document.createElement('span');label.className='label';if(showMacroNames && webExperience){
 const name=document.createElement('span');
 name.className='macro-name-input';
 name.textContent=m.name;
 label.append(name);
 }else if(showMacroNames){const name=document.createElement('input');name.className='macro-name-input';name.value=m.name;name.setAttribute('aria-label','宏名称');name.onclick=e=>e.stopPropagation();name.onkeydown=e=>{e.stopPropagation();if(e.key==='Enter'){e.preventDefault();name.blur();}};name.oninput=()=>{m.name=name.value;queueSave();};name.onblur=()=>{const value=name.value.trim();if(value){m.name=value;name.value=value;}else{name.value=m.name||'未命名宏';m.name=name.value;}queueSave();};label.append(name);}const source=macroKeySummary(m),choose=button(source,select,'macro-select');choose.onclick=e=>{e.stopPropagation();select();};label.append(choose);const trigger=document.createElement('span');trigger.className='macro-trigger';trigger.textContent=m.behavior==='repeat'?'连发':m.trigger ? sequenceKeyLabel(m.trigger) : '未设置';trigger.title=m.behavior==='repeat'?'单键连发':m.trigger ? sequenceKeyLabel(m.trigger) : '未设置触发键';trigger.setAttribute('aria-label','触发键 '+trigger.textContent);
   const enabled = m.enabled !== false;
   item.dataset.enabled = String(enabled);
   item.title = enabled ? '此宏已启用' : '此宏已停用';
   choose.title = source + ' · ' + item.title;
   choose.setAttribute('aria-label', '选择宏，已设置按键 '+source+'，触发键 '+trigger.textContent+'，'+item.title);
   item.append(label, trigger);
   return item;
 }));
}
// 旧的单次宏可能保留着上次循环的次数，仍按一次显示和执行。
function executionCount(m) {
  if (m.behavior !== 'hold') return 1;
  return m.repeatCount ?? 0;
}
function setExecutionCount(m, count) {
  m.behavior = count === 1 ? 'once' : 'hold';
  m.repeatCount = count;
}
function behaviorOption(m) {
  return m.behavior === 'hold' ? 'once' : m.behavior;
}
const behaviorButtons = [...document.querySelectorAll('[data-behavior]')];
const repeatCountInput = $('hold-repeat-count');
const comboTriggerMode = $('combo-trigger-mode');
function updateComboMode(m) {
  comboTriggerMode.hidden = behaviorOption(m) !== 'once';
  comboTriggerMode.value = m.stopOnRelease ? 'hold' : 'toggle';
  $('combo-help').hidden = comboTriggerMode.hidden;
}
comboTriggerMode.onchange = () => {
  const m = macro();
  stopTestRepeat();
  m.stopOnRelease = comboTriggerMode.value === 'hold';
  updateComboMode(m);
  queueSave();
};
function updateExecutionUnit() {
  $('execution-unit').hidden = repeatCountInput.valueAsNumber === 0;
}
const executionHint = $('execution-hint');
repeatCountInput.onpointerenter = () => { executionHint.hidden = false; };
repeatCountInput.onpointerleave = () => { executionHint.hidden = true; };
repeatCountInput.onfocus = () => {
  repeatCountInput.select();
  executionHint.hidden = false;
};
document.addEventListener('keydown', event => {
  if (event.key === 'Escape') executionHint.hidden = true;
});
repeatCountInput.oninput = () => {
  updateExecutionUnit();
  repeatCountInput.setAttribute('aria-invalid', String(!repeatCountInput.validity.valid));
};
repeatCountInput.onchange = () => {
  if (!repeatCountInput.validity.valid) return;
  const m = macro();
  if (!m || behaviorOption(m) !== 'once') return;
  const count = repeatCountInput.value === '' ? 1 : repeatCountInput.valueAsNumber;
  repeatCountInput.value = count;
  setExecutionCount(m, count);
  renderSequenceKeys();
  queueSave();
};
repeatCountInput.onblur = () => {
  executionHint.hidden = true;
  if (repeatCountInput.validity.valid) return;
  repeatCountInput.value = executionCount(macro());
  updateExecutionUnit();
  repeatCountInput.removeAttribute('aria-invalid');
  toast('连招次数请输入 0～9999 的整数，填 0 表示不限次数。');
};
repeatCountInput.onkeydown = event => {
  if (event.key === 'Enter') repeatCountInput.blur();
};
function render(){stopTestRepeat();reconcileNewMacro();renderList();const m=macro();$('editor').hidden=!m;$('empty').hidden=!!m;
 recorder.renderPage(m);
 if(!m){queueSave();return;}
 $('hold-repeat-settings').hidden = behaviorOption(m) !== 'once';
 updateComboMode(m);
 repeatCountInput.value = executionCount(m);
 updateExecutionUnit();
 repeatCountInput.removeAttribute('aria-invalid');
 const repeat=m.behavior==='repeat';showTriggerKey(m.trigger);$('trigger').hidden=repeat;$('repeat-source').hidden=!repeat;$('trigger-label').textContent=repeat?'连发方式':'触发按键';$('trigger-label').htmlFor=repeat?'behavior':'trigger';$('sequence-label').textContent=repeat?'添加连发键':'添加按键';$('sequence').placeholder=repeat?'按下要连发的按键':'按下要添加的按键';clearPendingKeys();$('macro-enabled').checked=m.enabled!==false;renderSequenceKeys();
 for (const option of behaviorButtons) {
   option.setAttribute('aria-pressed', String(option.dataset.behavior === behaviorOption(m)));
 }
 $('form-error').textContent='';queueSave();
}
const testKeyLabels = [];

function renderTestKeys() {
 const input = $('test-output');
 input.value = testKeyLabels.join(' ');
 renderKeycaps($('test-keys'), testKeyLabels.slice(-100));
}

function appendTestKeys(...labels) {
 testKeyLabels.push(...labels);
 renderTestKeys();
 $('test-output').focus({preventScroll:true});
}

function clearTestKeys() {
 testKeyLabels.length = 0;
 renderTestKeys();
}
const mouseMenu = $('add-mouse');
const mouseKeys = new Set([...mouseMenu.options].slice(1).map(option => option.value));
const isWheelStep = step => step?.key === '滚轮向上' || step?.key === '滚轮向下';
function holdsLastUntilStopped(m) {
  return behaviorOption(m) === 'once' && !m.recording && !usesPlayback(m) &&
    !isWheelStep(m.steps.at(-1)) && m.steps.at(-1)?.hold === 0;
}
function runCurrentTest() {
  const m = macro();
  if (!m) return;
  const count = demo && !webExperience ? executionCount(m) : executionCount(m) || 1;
  if (holdsLastUntilStopped(m) || count === 0) {
    const key = m.trigger ? m.behavior + ':' + m.trigger.toLowerCase() : 'button';
    $('test-output').focus();
    if (activeTest?.key === key) stopTestRepeat();
    else if (holdsLastUntilStopped(m)) startTestHoldLast(key, m.steps, m);
    else startUnlimitedPreview(m, key);
    return;
  }
  if (m.recording) return recorder.preview('button', count);
  if (usesPlayback(m)) return startPlaybackPreview('button', m, count);
  startTestRepeat('button', m.steps, count);
  toast('正在按设定时间测试 ' + count + ' 次。');
}
function triggerParts(event, key) {
  const modifiers = [];
  for (const [flag, name] of modifierGroups) {
    if (!event[flag]) continue;
    const sides = [...heldModifiers].filter(side => modifierGroup(side) === name);
    if (key === name && !sides.length) continue;
    modifiers.push(...(sides.length ? sides.filter(side => side !== key) : [name]));
  }
  return [...modifiers, key];
}
function matchesKey(binding, physical) {
  const expected = binding.toLowerCase().replace(/^numsub$/, 'numsubtract');
  return expected === physical.toLowerCase() || expected === modifierGroup(physical)?.toLowerCase();
}
function matchesTrigger(binding, event, key) {
  const parts = binding.split('+').map(part => part.trim());
  const terminal = parts.pop();
  return matchesKey(terminal, key) &&
    parts.every(part => triggerParts(event, key).slice(0, -1).some(side => matchesKey(part, side)));
}
function startUnlimitedPreview(m, key) {
  if (m.recording) recorder.preview(key, 0);
  else if (usesPlayback(m)) startPlaybackPreview(key, m, 0);
  else startTestRepeat(key, m.steps, 0);
  if (activeTest?.key === key) showRunNotice(m);
}
function showRunNotice(m, heldKey) {
  if (!showLoopNotice || !demo || webExperience) return;
  if (heldKey && m.stopOnRelease) return;
  const action = heldKey ? '松开' : '停止';
  const presses = usesPlayback(m) ? m.playback.filter(event => event.action === 'down') : m.steps;
  const keys = m.recording ? recorder.loopLabels(m.recording)
    : [...new Set(presses.map(step => sequenceKeyLabel(step.key)))];
  const summary = keys.slice(0, 8).join('、') + (keys.length > 8 ? ` 等 ${keys.length} 项` : '');
  $('loop-notice-title').textContent = heldKey
    ? `正在按住 ${sequenceKeyLabel(heldKey)}`
    : `正在循环 ${summary || '鼠标动作'}`;
  $('loop-notice-action').textContent = heldKey ? '松开' : '停止循环';
  $('loop-notice-stop').textContent = m.trigger
    ? `再按 ${m.trigger} ${action}，或按 ${previewShortcut} 关闭模拟宏`
    : `按 ${previewShortcut} ${action}`;
  $('loop-notice').hidden = false;
}
function clearTestStep(){document.querySelectorAll('.sequence-step.test-active').forEach(item=>item.classList.remove('test-active'));}
function stopTestRepeat(){$('loop-notice').hidden=true;if(!activeTest)return;activeTest.cancel?.();clearTimeout(activeTest.timer);activeTest.timers?.forEach(clearTimeout);activeTest=null;clearTestStep();}
function startTestRepeat(key, steps, limit = 0, firstIndex = 0) {
  if (!steps.length || (activeTest?.key === key && key !== 'button')) return;
  stopTestRepeat();
  const state = {key, timer: null, index: 0, stoppable: limit === 0, deadline: performance.now()};
  activeTest = state;
  let completed = 0;
  function press() {
    if (activeTest !== state) return;
    const step = steps[state.index], last = state.index === steps.length - 1;
    const element = $('sequence-keys').querySelectorAll('.sequence-step')[firstIndex + state.index];
    const hold = isWheelStep(step) ? 0 : Math.max(0, step.hold), gap = Math.max(0, step.gap);
    const releaseAt = performance.now() + hold, nextPress = state.deadline + hold + gap;
    clearTestStep();
    element?.classList.add('test-active');
    state.timer = setTimeout(() => {
      if (activeTest !== state) return;
      appendTestKeys(sequenceKeyLabel(step.key));
      clearTestStep();
      if (last && ++completed === limit) {
        activeTest = null;
        return;
      }
      state.index = (state.index + 1) % steps.length;
      state.deadline = nextPress;
      state.timer = setTimeout(press, Math.max(0, nextPress - performance.now()));
    }, Math.max(0, releaseAt - performance.now()));
  }
  press();
}
function startTestHoldLast(key,steps,m=null){
  if (isWheelStep(steps.at(-1))) return startTestRepeat(key, steps, 1);
  if(!steps.length||activeTest?.key===key)return;stopTestRepeat();const state={key,timer:null,index:0,stoppable:true};activeTest=state;const press=()=>{if(activeTest!==state)return;const step=steps[state.index],last=state.index===steps.length-1,element=$('sequence-keys').querySelectorAll('.sequence-step')[state.index];clearTestStep();element?.classList.add('test-active');if(last){appendTestKeys(sequenceKeyLabel(step.key));if(m)showRunNotice(m,step.key);return;}state.timer=setTimeout(()=>{if(activeTest!==state)return;appendTestKeys(sequenceKeyLabel(step.key));clearTestStep();state.index++;state.timer=setTimeout(press,Math.max(0,step.gap));},isWheelStep(step) ? 0 : Math.max(0,step.hold));};press();}
const directionSymbols = new Map([['Up','↑'], ['Left','←'], ['Down','↓'], ['Right','→']]);
const directionNames = new Map([...directionSymbols].map(([name, symbol]) => [symbol, name]));

function sequenceKeyLabel(key) {
    if (key === ' ' || key === 'Space') return '空格';
    return key.split('+').map(part => {
      const name = part.trim();
      if (modifierGroup(name) && /^[LR]/.test(name)) {
        return (name[0] === 'L' ? '左 ' : '右 ') + name.slice(1);
      }
      if (/^Num[0-9]$/.test(name)) return '小键盘 ' + name.slice(3);
      return keypadLabels[name] ?? directionSymbols.get(name) ?? name;
    }).join(' + ');
}

function canHoldIndefinitely(m, index) {
  return behaviorOption(m) === 'once' && index === m.steps.length - 1;
}
function newKeyTiming(m) {
  return {
    hold: Number.isInteger(m.hold) && m.hold >= 1 && m.hold <= 60000 ? m.hold : defaultHold,
    gap: Number.isInteger(m.gap) && m.gap >= 0 && m.gap <= 60000 ? m.gap : defaultGap
  };
}
function normalizeStepHolds(m) {
  const fallback = newKeyTiming(m).hold;
  m.steps?.forEach((step, index) => {
    if (step.hold === 0 && !canHoldIndefinitely(m, index)) step.hold = fallback;
  });
}
function renderBasicSteps(){const target=$('sequence-keys'),m=macro(),repeat=m.behavior==='repeat',steps=m.steps,nodes=[];target.classList.toggle('repeat-keys',repeat);
 const timing = (step, property, label, min, inputClass) => {
   const input = document.createElement('input');
   input.className = 'sequence-time-input ' + inputClass;
   input.type = 'number';
   input.min = min;
   input.max = 60000;
   input.value = step[property];
   input.title = label + '时间（毫秒），点击修改';
   input.setAttribute('aria-label', sequenceKeyLabel(step.key) + ' 的' + label + '，毫秒');
   input.onfocus = () => input.select();
   input.oninput = () => validateNumber(input);
   input.onchange = () => {
     if (!validateNumber(input)) return;
     step[property] = input.valueAsNumber;
     queueSave();
   };
   input.onblur = () => restoreTiming(input, step[property]);
   input.onkeydown = event => {
     if (event.key === 'Enter') input.blur();
   };
   return input;
 };
 steps.forEach((step,index)=>{const label=sequenceKeyLabel(step.key),segment=document.createElement('span'),group=document.createElement('span'),key=button(label,()=>startRecording('sequence-edit',index),'sequence-key'),remove=button('×',e=>{e.stopPropagation();stopRecording();macro().steps.splice(index,1);syncText();},'sequence-key-remove'),hold=timing(step,'hold','按住',canHoldIndefinitely(m,index)?0:1,'sequence-hold-input');segment.className='sequence-step';group.className='sequence-key-group';key.id='sequence-key-'+index;
  const last = index === steps.length - 1;
  const loopGap = last && behaviorOption(m) === 'once';
  const gapLabel = loopGap ? '循环间隔' : '间隔';
  const showGap = repeat || !last || loopGap;
  const gapText = showGap ? `，${repeat ? '连发间隔' : gapLabel} ${step.gap} 毫秒` : '';
  key.setAttribute('aria-label', `修改第 ${index+1} 个按键 ${label}，按住 ${step.hold} 毫秒${gapText}`);
  if (isWheelStep(step)) {
    const wheel = document.createElement('span');
    wheel.className = 'sequence-hold';
    wheel.textContent = '一格';
    key.setAttribute('aria-label', '修改第 ' + (index+1) + ' 个动作 ' + label + '一格' + gapText);
    group.append(key, remove, wheel);
  } else {
    group.append(key, remove, hold);
  }
  remove.setAttribute('aria-label',`删除第 ${index+1} 个按键 ${label}`);segment.append(group);
  if (repeat) {
    group.append(timing(step, 'gap', '间隔', 0, 'sequence-repeat-gap-input'));
  } else if (showGap) {
    const gap = timing(step, 'gap', gapLabel, 0, 'sequence-gap-input');
    if (loopGap) gap.title = '循环间隔：松开末键后等待的毫秒数，仅在还有下一轮时生效';
    segment.append(gap);
  }
  nodes.push(segment);
});target.replaceChildren(...nodes);}
function renderStandardSequence(){renderBasicSteps();const m=macro();if(m?.behavior!=='latch'||!m.steps.length||isWheelStep(m.steps.at(-1)))return;const final=$('sequence-keys').querySelector('.sequence-step:last-of-type'),timing=final?.querySelector('.sequence-hold,.sequence-hold-input');if(!timing)return;const held=document.createElement('span');held.className='sequence-hold';held.textContent='保持';held.setAttribute('aria-label','保持到松开触发键');timing.replaceWith(held);final.querySelector('.sequence-key')?.setAttribute('aria-description','保持到松开触发键');}
function renderSequenceKeys() {
  const m = macro(), custom = usesPlayback(m);
  normalizeStepHolds(m);
  const recorded = !!m.recording;
  mouseMenu.title = m.behavior === 'repeat' ? '添加后按住对应鼠标键连发，松开停止' : '在光标当前位置执行鼠标动作';
  $('test-output').placeholder = m.behavior === 'repeat' ? '在此按住已添加的键盘键或鼠标键测试' : '按键或按触发键测试';
  const entry = $('sequence').closest('.sequence-entry');
  entry.hidden = recorded || !!custom;
  const enabledControl = $('macro-enabled-control');
  if (entry.hidden) {
    if (enabledControl.previousElementSibling !== $('behavior')) $('behavior').after(enabledControl);
  } else if (enabledControl.parentElement !== entry) {
    entry.append(enabledControl);
  }
  const target = $('sequence-keys');
  target.hidden = recorded;
  $('behavior').classList.toggle('recorded', recorded);
  for (const option of document.querySelectorAll('[data-behavior="repeat"]')) {
    option.hidden = recorded;
  }
  if (recorded) return;
  if (custom) {
    const label = document.createElement('span');
    label.className = 'playback-summary';
    label.textContent = m.playback.slice(0,6).map(describeEvent).join(' → ') + (m.playback.length>6?' …':'');
    target.replaceChildren(label);
  } else renderStandardSequence();
}
function describeEvent(event) {
  if (event.action === 'wait') return '等待 ' + event.ms;
  return (event.action === 'down' ? '按下 ' : '松开 ') + sequenceKeyLabel(event.key);
}
function startPlaybackPreview(key,m,limit) {
  stopTestRepeat();
  const state={key,stoppable:limit===0,timer:null};
  activeTest=state;
  let index=0, completed=0;
  const advance=()=>{
    while(activeTest===state && index<m.playback.length) {
      const event=m.playback[index++];
      if(event.action==='wait' && event.ms>0) {
        state.timer=setTimeout(advance,event.ms);
        return;
      }
      if(event.action!=='wait') appendTestKeys(describeEvent(event));
    }
    if(activeTest===state && ++completed!==limit) { index=0; state.timer=setTimeout(advance,1); }
    else if(activeTest===state) activeTest=null;
  };
  advance();
}
function syncText(){reconcileNewMacro();normalizeStepHolds(macro());macro().text=macro().steps.map(k=>k.key.length===1?k.key:'{'+k.key+'}').join('');renderSequenceKeys();renderList();queueSave();}
const pendingKeys = [];
function renderPendingKeys() {
 const labels = pendingKeys.map(sequenceKeyLabel);
 $('sequence').value = labels.join(' ');
 renderKeycaps($('pending-keys'), labels);
}
function renderKeycaps(row, labels) {
 row.replaceChildren(...labels.map(label => {
   const cap = document.createElement('kbd');
   cap.textContent = label;
   return cap;
 }));
 row.scrollLeft = row.scrollWidth;
}
function clearPendingKeys() {
 pendingKeys.length = 0;
 renderPendingKeys();
}
mouseMenu.onchange = () => {
 const key = mouseMenu.value;
 mouseMenu.value = '';
 if (!mouseKeys.has(key)) return;
 pendingKeys.push(key);
 appendSequence();
 $('sequence').focus();
};
function appendSequence() {
 if (!pendingKeys.length) return;
 const m = macro();
 const timing = newKeyTiming(m);
 for (const key of pendingKeys) m.steps.push({key, ...timing});
 syncText();
 clearPendingKeys();
}
function restoreTiming(input, savedValue) {
  if (input.value === '' || !input.validity.valid) input.value = savedValue;
  validateNumber(input);
}
function validateNumber(input) {
  const valid = input.validity.valid && input.value !== '';
  input.setAttribute('aria-invalid', String(!valid));
  $('form-error').textContent = valid ? '' : `时间必须是 ${input.min}～60000 的整数毫秒。`;
  return valid;
}
function showDialog(title,description,value,action,label='名称'){stopRecording();dialogAction=action;dialogRequiresValue=true;$('dialog-title').textContent=title;$('dialog-description').textContent=description;$('dialog-description').hidden=!description;$('dialog-label').textContent=label;$('dialog-input').value=value;$('dialog-name-row').hidden=false;$('dialog-input').required=true;$('dialog-confirm').textContent='确定';$('dialog-error').textContent='';$('dialog').showModal();$('dialog-input').focus();$('dialog-input').select();}
function showConfirm(title,action){stopRecording();dialogAction=action;dialogRequiresValue=false;$('dialog-title').textContent=title;$('dialog-description').hidden=true;$('dialog-name-row').hidden=true;$('dialog-input').required=false;$('dialog-confirm').textContent='删除';$('dialog-error').textContent='';$('dialog').showModal();$('dialog-cancel').focus();}
async function loadProgramWindows(){const list=$('program-list');list.setAttribute('aria-busy','true');list.replaceChildren();try{const response=await appRequest('/api/windows',{cache:'no-store'});const data=await response.json();if(!response.ok)throw Error(data.error||'读取失败');const nodes=data.windows.map(item=>{const displayName=item.name||item.executable;const choice=button('',()=>{profile().program=item.executable;profile().programTitle=displayName;renderList();queueSave();$('program-dialog').close();},'program-option');const title=document.createElement('span');title.className='program-window-title';title.textContent=displayName;const details=document.createElement('span');details.className='program-window-details';details.textContent=item.executable;choice.append(title,details);choice.setAttribute('aria-label',`选择 ${displayName}，程序 ${item.executable}`);return choice;});if(nodes.length)list.replaceChildren(...nodes);else{const empty=document.createElement('p');empty.className='program-empty';empty.textContent='没有可选择的程序';list.replaceChildren(empty);}}catch(error){const failed=document.createElement('p');failed.className='program-empty error';failed.textContent=error.message||'无法读取已打开的程序';list.replaceChildren(failed);}finally{list.setAttribute('aria-busy','false');}}
function openProgramPicker(){stopRecording();$('program-dialog').showModal();loadProgramWindows();}
function nextMacroName(prefix) {
  const names = new Set(profile().macros.map(item => item.name));
  let number = 1;
  while (names.has(prefix + number)) number++;
  return prefix + number;
}

const macroList = $('macro-list');
const macroContextMenu = document.createElement('div');
macroContextMenu.id = 'macro-context-menu';
macroContextMenu.setAttribute('popover', 'auto');
macroContextMenu.setAttribute('aria-label', '宏操作');
let copiedMacro = null;

const copyMacroButton = button('复制', () => {});
const pasteMacroButton = button('粘贴', () => {
  macroContextMenu.hidePopover();
  if (!copiedMacro) return;
  const owner = profile();
  if (owner.macros.length >= 1000) return toast('当前配置的宏数量已达上限。');
  stopRecording();
  discardEmptyMacro();
  const item = structuredClone(copiedMacro);
  item.id = nextId++;
  item.name = nextMacroName(item.name + ' 副本 ');
  item.trigger = '';
  if (item.behavior === 'repeat') item.enabled = false;
  owner.macros.push(item);
  selectedMacro = item.id;
  render();
  macroList.querySelector('[aria-current="true"]')?.scrollIntoView({block:'nearest'});
  toast('已粘贴宏');
});
macroContextMenu.append(copyMacroButton, pasteMacroButton);
document.body.append(macroContextMenu);

macroList.closest('aside').addEventListener('contextmenu', event => {
  const row = event.target.closest('.macro-item');
  if (!ready || event.target.closest('input') ||
      (!macroList.contains(event.target) && event.target !== event.currentTarget)) return;
  event.preventDefault();
  const index = Array.prototype.indexOf.call(macroList.children, row);
  const source = profile().macros[index];
  copyMacroButton.disabled = !source || isNewEmptyMacro(source);
  pasteMacroButton.disabled = !copiedMacro;
  copyMacroButton.onclick = () => {
    copiedMacro = structuredClone(source);
    pasteMacroButton.disabled = false;
    macroContextMenu.hidePopover();
    toast('已复制宏');
  };
  if (!macroContextMenu.matches(':popover-open')) macroContextMenu.showPopover();
  const bounds = row?.getBoundingClientRect();
  const keyboard = event.clientX === 0 && event.clientY === 0 && bounds;
  const x = keyboard ? bounds.left : event.clientX;
  const y = keyboard ? bounds.bottom : event.clientY;
  macroContextMenu.style.left = Math.max(0, Math.min(x, innerWidth - macroContextMenu.offsetWidth)) + 'px';
  macroContextMenu.style.top = Math.max(0, Math.min(y, innerHeight - macroContextMenu.offsetHeight)) + 'px';
  macroContextMenu.querySelector('button:enabled')?.focus({preventScroll:true});
});

function addMacro(recorded = false) {
  if (!ready) return;
  closeAddMacroMenu();
  stopRecording();
  discardEmptyMacro();
  const owner = profile();
  if (owner.macros.length >= 1000) return toast('当前配置的宏数量已达上限。');
  closeProfileMenu();
  const item = makeMacro(nextMacroName(recorded ? '录制宏 ' : '新建宏 '));
  if (recorded) item.recording = {keyboard:true, mouse:true, events:[]};
  newMacroDraft = {owner, item, previousId:selectedMacro};
  owner.macros.push(item);
  selectedMacro = item.id;
  render();
  $('macro-list').querySelector('[aria-current="true"]')?.scrollIntoView({block:'nearest'});
  $(recorded ? 'record-start' : 'sequence').focus({preventScroll:true});
}
function showTriggerKey(binding, pending = false) {
  const input = $('trigger');
  input.title = sequenceKeyLabel(binding || '');
  const simulate = $('simulate-trigger');
  if (simulate && !pending) {
    simulate.disabled = !binding;
    simulate.textContent = binding ? '模拟触发 · ' + input.title : '请先设置触发按键';
  }
  input.value = input.title + (pending ? ' …' : '');
}
function positionKeyCaptureHint() {
  if (recording?.type !== 'sequence-edit') return;
  const hint = $('sequence-key-hint');
  const anchor = recording?.anchor;
  if (!anchor?.isConnected || !anchor.getClientRects().length) return;
  const rect = anchor.getBoundingClientRect();
  const {width, height} = hint.getBoundingClientRect();
  const edge = 8;
  const top = rect.bottom + edge + height <= innerHeight - edge
    ? rect.bottom + edge : Math.max(edge, rect.top - height - edge);
  hint.style.left = Math.max(edge, Math.min(rect.left, innerWidth - width - edge)) + 'px';
  hint.style.top = top + 'px';
}

function stopRecording() {
  recording?.anchor?.removeAttribute('aria-describedby');
  recording = null;
  $('sequence-key-hint').hidePopover();
  document.querySelectorAll('.recording').forEach(el => el.classList.remove('recording'));
  if (macro()) showTriggerKey(macro().trigger);
}

function startRecording(type, index = null) {
  stopRecording();
  const anchor = $(type === 'trigger' ? 'trigger' : 'sequence-key-' + index);
  recording = {type, index, anchor};
  anchor.classList.add('recording');
  if (type === 'trigger') {
    anchor.value = '按下触发键';
    return;
  }
  const hint = $('sequence-key-hint');
  anchor.setAttribute('aria-describedby', hint.id);
  hint.showPopover();
  positionKeyCaptureHint();
}

document.addEventListener('pointerdown', event => {
  if (recording?.type !== 'sequence-edit') return;
  if (!recording.anchor.contains(event.target) && !event.target.closest('#simulated-keypad')) stopRecording();
}, true);
window.addEventListener('resize', positionKeyCaptureHint);
window.addEventListener('scroll', positionKeyCaptureHint, true);
const keyName=e=>({ ' ':'Space',ArrowUp:'Up',ArrowDown:'Down',ArrowLeft:'Left',ArrowRight:'Right',Control:'Ctrl',Meta:'Win',Escape:'Esc' }[e.key]|| (e.key.length===1?e.key.toUpperCase():e.key));
const modifierKeys = {
  ControlLeft:'LCtrl', ControlRight:'RCtrl', AltLeft:'LAlt', AltRight:'RAlt',
  ShiftLeft:'LShift', ShiftRight:'RShift', MetaLeft:'LWin', MetaRight:'RWin',
};
const modifierGroups = [['ctrlKey','Ctrl'], ['altKey','Alt'], ['shiftKey','Shift'], ['metaKey','Win']];
const modifierGroup = key => modifierGroups.find(([, name]) => key === 'L'+name || key === 'R'+name)?.[1];
const heldModifiers = new Set();
const keypadKeys = {
  NumpadEnter:'NumEnter', NumpadAdd:'NumAdd', NumpadSubtract:'NumSubtract',
  NumpadMultiply:'NumMultiply', NumpadDivide:'NumDivide', NumpadDecimal:'NumDecimal',
};
const keypadLabels = {
  NumEnter:'小键盘 Enter', NumAdd:'小键盘 +', NumSubtract:'小键盘 −', NumSub:'小键盘 −',
  NumMultiply:'小键盘 ×', NumDivide:'小键盘 /', NumDecimal:'小键盘 .',
};
const physicalSymbols = {
  Space:'Space', Semicolon:';', Period:'.', Comma:',', Quote:"'", Slash:'/', Backslash:'\\',
  BracketLeft:'[', BracketRight:']', Minus:'-', Equal:'=', Backquote:'`',
};
function physicalKeyName(event) {
  if (webExperience && event.isComposing) return '';
  const {code, key} = event;
  if (/^Key[A-Z]$/.test(code)) return code.slice(3).toLowerCase();
  if (/^Digit[0-9]$/.test(code)) return code.slice(5);
  if (/^Numpad[0-9]$/.test(code)) return 'Num' + code.slice(6);
  const name = modifierKeys[code] ?? keypadKeys[code] ?? physicalSymbols[code];
  if (name) return name;
  if (webExperience && !/^(F([1-9]|1[0-9]|2[0-4])|Arrow(Up|Down|Left|Right)|Enter|Tab|Escape|Backspace|Delete|Insert|Home|End|PageUp|PageDown|CapsLock|NumLock|ScrollLock|Pause|PrintScreen|ContextMenu)$/.test(code)) return '';
  if (['Process','Unidentified','Dead'].includes(key)) return '';
  return keyName(event);
}
function trackModifiers(event) {
  for (const [flag, group] of modifierGroups) {
    if (!event[flag]) {
      for (const side of heldModifiers) {
        if (modifierGroup(side) === group) heldModifiers.delete(side);
      }
    }
  }
  const side = modifierKeys[event.code];
  if (!side) return;
  if (event.type === 'keydown') heldModifiers.add(side);
  else heldModifiers.delete(side);
}
document.addEventListener('keydown', trackModifiers, true);
document.addEventListener('keyup', trackModifiers, true);
window.addEventListener('blur', () => heldModifiers.clear());

function finishKeyRecording(key, modifiers = []) {
  if (recording.type === 'trigger') macro().trigger = [...modifiers, key].join(' + ');
  else {
    macro().steps[recording.index].key = key;
    syncText();
  }
  stopRecording();
  render();
}
document.addEventListener('keydown', event => {
  if (!recording) return;
  event.preventDefault();
  event.stopPropagation();
  if (event.repeat) return;
  const key = physicalKeyName(event);
  if (!key) return;
  if (recording.type === 'trigger') {
    const parts = triggerParts(event, key);
    if (modifierGroup(key) || modifierGroups.some(([, name]) => name === key)) {
      recording.pending = parts;
      showTriggerKey(parts.join(' + '), true);
      return;
    }
    return finishKeyRecording(key, parts.slice(0, -1));
  }
  finishKeyRecording(key);
}, true);
document.addEventListener('keyup', event => {
  const parts = recording?.pending;
  if (!parts || parts.at(-1) !== physicalKeyName(event)) return;
  event.preventDefault();
  event.stopPropagation();
  finishKeyRecording(parts.at(-1), parts.slice(0, -1));
}, true);
window.addEventListener('blur',()=>{if(recording)stopRecording();});
function closeProfileMenu(){$('profile-menu').hidden=true;$('profile-toggle').setAttribute('aria-expanded','false');profileMenuAction=null;}
function selectProfile(id){stopRecording();selectedProfile=id;selectedMacro=profile().macros[0]?.id;closeProfileMenu();render();if(!macro())queueSave();}
function editProfileInMenu(action){profileMenuAction=action;$('profile-menu').hidden=false;$('profile-toggle').setAttribute('aria-expanded','true');renderList();}
function addProfile() {
  if (!webExperience) return editProfileInMenu('add');
  const id = nextId++;
  profiles.push({id, name:'配置 ' + id, program:'', macros:[]});
  selectProfile(id);
}
function closeInlineRename(){$('profile-rename-form').hidden=true;$('profile-current').hidden=false;}
function renameProfile(){closeProfileMenu();$('profile-current').hidden=true;$('profile-rename-form').hidden=false;$('profile-rename-input').value=profile().name;$('profile-rename-input').focus();$('profile-rename-input').select();}
function deleteProfile(id=selectedProfile){const target=profiles.find(p=>p.id===id);if(!target)return;closeInlineRename();closeProfileMenu();if(profiles.length===1){toast('至少保留一个配置。');return;}showConfirm('删除配置“'+target.name+'”？',()=>{const index=profiles.findIndex(p=>p.id===id);if(index<0||profiles.length===1)return;profiles.splice(index,1);if(selectedProfile===id){selectedProfile=profiles[0].id;selectedMacro=profile().macros[0]?.id;}render();});}
$('profile-toggle').onclick=()=>{const opening=$('profile-menu').hidden;if(!opening)profileMenuAction=null;$('profile-menu').hidden=!opening;$('profile-toggle').setAttribute('aria-expanded',String(opening));if(opening){renderList();$('profile-menu').querySelector('[aria-checked="true"]')?.focus();}};
$('profile').onclick=()=>$('profile-toggle').click();
document.addEventListener('click',e=>{if(!e.target.closest('.profile-picker'))closeProfileMenu();});
document.addEventListener('keydown',e=>{if(e.key==='Escape'&&!$('profile-menu').hidden){e.preventDefault();closeProfileMenu();$('profile').focus();}});
$('profile-rename-form').onsubmit=e=>{e.preventDefault();const name=$('profile-rename-input').value.trim();if(!name){$('profile-rename-input').focus();return;}profile().name=name;closeInlineRename();renderList();queueSave();$('profile').focus();};
$('profile-rename-input').onkeydown=e=>{if(e.key==='Escape'){e.preventDefault();closeInlineRename();$('profile').focus();}};
const addMacroMenu = $('add-macro-menu');
const addMacroChoices = [$('add-manual-macro'), $('add-recorded-macro')];
let addMacroAnchor = null;
function closeAddMacroMenu(restoreFocus = false) {
  if (!addMacroAnchor) return;
  const anchor = addMacroAnchor;
  addMacroAnchor = null;
  anchor.setAttribute('aria-expanded', 'false');
  addMacroMenu.hidePopover();
  if (restoreFocus) anchor.focus();
}
function positionAddMacroMenu() {
  if (!addMacroAnchor) return;
  const rect = addMacroAnchor.getBoundingClientRect();
  const width = addMacroMenu.offsetWidth, height = addMacroMenu.offsetHeight;
  const below = rect.bottom + 4;
  const top = below + height <= innerHeight - 8 ? below : rect.top - height - 4;
  addMacroMenu.style.left = Math.max(8, Math.min(rect.left, innerWidth - width - 8)) + 'px';
  addMacroMenu.style.top = Math.max(8, top) + 'px';
}
for (const opener of [$('add-macro'), $('empty-add')]) {
  opener.onclick = () => {
    if (!ready) return;
    if (addMacroAnchor === opener) return closeAddMacroMenu();
    closeAddMacroMenu();
    closeProfileMenu();
    stopRecording();
    addMacroAnchor = opener;
    opener.setAttribute('aria-expanded', 'true');
    addMacroMenu.showPopover();
    positionAddMacroMenu();
    addMacroChoices[0].focus();
  };
  opener.oncontextmenu = event => {
    event.preventDefault();
    addMacro(true);
  };
}
addMacroChoices[0].onclick = () => addMacro();
addMacroChoices[1].onclick = () => addMacro(true);
addMacroMenu.onkeydown = event => {
  if (event.key === 'Escape') {
    event.preventDefault();
    closeAddMacroMenu(true);
  } else if (['ArrowDown', 'ArrowUp', 'Home', 'End'].includes(event.key)) {
    event.preventDefault();
    const next = event.key === 'Home' ? 0 : event.key === 'End' ? 1 : Number(event.target === addMacroChoices[0]);
    addMacroChoices[next].focus();
  }
};
document.addEventListener('click', event => {
  if (addMacroAnchor && !addMacroMenu.contains(event.target) && !addMacroAnchor.contains(event.target)) closeAddMacroMenu();
});
document.addEventListener('focusin', event => {
  if (addMacroAnchor && !addMacroMenu.contains(event.target) && event.target !== addMacroAnchor) closeAddMacroMenu();
});
window.addEventListener('resize', positionAddMacroMenu);
window.addEventListener('scroll', positionAddMacroMenu, true);
$('restore-mouse-sample').onclick = () => {
  if (!canRestoreMouseSample || !ready || hasMousePathSample()) return;
  const sample = makeMousePathSample();
  profile().macros.push(sample);
  selectedMacro = sample.id;
  render();
};
$('delete-macro').onclick = () => {
  const item = macro();
  if (!item || cancelNewMacro(item)) return;
  const list = profile().macros;
  showConfirm('删除宏“' + item.name + '”？', () => {
    const index = list.indexOf(item);
    if (index < 0) return;
    list.splice(index, 1);
    selectedMacro = list[Math.min(index, list.length - 1)]?.id;
    render();
    if (!macro()) queueSave();
  });
};
$('profile-program').onclick=openProgramPicker;$('program-refresh').onclick=loadProgramWindows;$('program-global').onclick=()=>{profile().program='';profile().programTitle='';renderList();queueSave();$('program-dialog').close();};$('program-close').onclick=()=>$('program-dialog').close();
$('trigger').onfocus=()=>startRecording('trigger');
$('trigger').onblur=()=>{if(recording?.type==='trigger')stopRecording();};
$('trigger').onclick=()=>{if(!recording)startRecording('trigger');};
for (const option of behaviorButtons) {
  option.onclick = () => {
    const m = macro();
    const mode = option.dataset.behavior;
    if (mode === behaviorOption(m)) return;
    if (mode === 'repeat' && m.steps.some(isWheelStep)) {
      toast('滚轮滚动无法按住连发，按下滚轮请选「鼠标中键」。');
      return;
    }
    if (mode === 'once') {
      setExecutionCount(m, m.repeatCount ?? 1);
    } else {
      if (behaviorOption(m) === 'once') m.repeatCount = executionCount(m);
      m.behavior = mode;
    }
    render();
  };
}
$('behavior').addEventListener('keydown', event => {
  if (event.target === repeatCountInput || event.target === comboTriggerMode || event.altKey || event.ctrlKey || event.metaKey) return;
  if (!['ArrowLeft', 'ArrowRight', 'Home', 'End'].includes(event.key)) return;
  event.preventDefault();
  const choices = behaviorButtons.filter(button => !button.hidden);
  const index = choices.indexOf(event.target);
  const direction = event.key === 'ArrowRight' ? 1 : -1;
  let next = (index + direction + choices.length) % choices.length;
  if (event.key === 'Home') next = 0;
  if (event.key === 'End') next = choices.length - 1;
  choices[next].click();
  choices[next].focus();
});
$('macro-enabled').onchange=e=>{const m=macro();if(!m)return;m.enabled=e.target.checked;render();toast(m.enabled?'当前宏已启用。':'当前宏已停用，仍可在下方测试。');};
$('enable-macros').onchange=e=>{if(!desktopBridge){e.target.checked=macroEnabled;toast('全局宏只能在桌面软件中启用。');return;}macroEnabled=e.target.checked;queueSave();toast(macroEnabled?'正在启用全局宏…':'宏已关闭。');};
function encodeCapturedKey(key) {
 return directionSymbols.get(key) ?? (key.length === 1 ? key : '{'+key+'}');
}

function captureTestKey(event, key) {
 if (event.repeat) return;
 if (key === 'Backspace') {
   testKeyLabels.pop();
   renderTestKeys();
 } else if (key === 'Delete') {
   clearTestKeys();
 } else if (key) {
   appendTestKeys(sequenceKeyLabel(key));
 }
}

$('sequence').onkeydown = event => {
 event.preventDefault();
 event.stopPropagation();
 if (event.repeat) return;
 const key = physicalKeyName(event);
 if (key === 'Backspace') pendingKeys.pop();
 else if (key === 'Delete') pendingKeys.length = 0;
 else if (key && pendingKeys.map(encodeCapturedKey).join('').length + encodeCapturedKey(key).length <= event.currentTarget.maxLength) pendingKeys.push(key);
 renderPendingKeys();
};
$('sequence').onpaste = event => event.preventDefault();
$('sequence').ondrop = event => event.preventDefault();
$('add-sequence').onclick = appendSequence;

const mouseButtonNames = ['鼠标左键', '鼠标中键', '鼠标右键', '鼠标侧键 1', '鼠标侧键 2'];
function mouseRepeatStep(button) {
  const m = macro();
  if (m?.behavior !== 'repeat') return;
  return m.steps.find(step => step.key === mouseButtonNames[button]);
}
const testOutput = $('test-output');
testOutput.addEventListener('pointerdown', event => {
  const step = mouseRepeatStep(event.button);
  if (event.pointerType !== 'mouse' || !step) return;
  event.preventDefault();
  testOutput.focus({preventScroll:true});
  testOutput.setPointerCapture(event.pointerId);
  startTestRepeat('repeat:' + step.key, [step], 0, macro().steps.indexOf(step));
  activeTest.mouseButton = event.button;
});
function stopMouseTest() {
  if (activeTest?.mouseButton !== undefined) stopTestRepeat();
}
// 同时按住多个鼠标键时，浏览器只在最后一个键松开时发送 pointerup。
testOutput.addEventListener('pointermove', event => {
  if (activeTest?.mouseButton === event.button && !(event.buttons & [1, 4, 2, 8, 16][event.button]))
    stopMouseTest();
});
testOutput.addEventListener('pointerup', stopMouseTest);
testOutput.addEventListener('pointercancel', stopMouseTest);
testOutput.addEventListener('lostpointercapture', stopMouseTest);
window.addEventListener('blur', stopMouseTest);
for (const type of ['contextmenu', 'auxclick']) {
  testOutput.addEventListener(type, event => {
    if (mouseRepeatStep(event.button)) event.preventDefault();
  });
}
function previewTrigger(m, pressed, physical) {
  const key = m.behavior + ':' + m.trigger.toLowerCase();
  const count = executionCount(m);
  if (behaviorOption(m) === 'once' && activeTest?.key === key) {
    if (!m.stopOnRelease || !activeTest.triggerKey) stopTestRepeat();
    return;
  }
  if (holdsLastUntilStopped(m)) startTestHoldLast(key, m.steps, m);
  else if (count === 0) startUnlimitedPreview(m, key);
  else if (m.recording) recorder.preview(key, count);
  else if (usesPlayback(m)) startPlaybackPreview(key, m, count);
  else if (m.behavior === 'latch') startTestHoldLast(key, m.steps);
  else startTestRepeat(key, m.steps, count);
  if (activeTest?.key === key && (m.behavior === 'latch' || m.stopOnRelease)) {
    activeTest.triggerKey = pressed;
    if (!$('loop-notice').hidden) $('loop-notice-stop').textContent = '松开 ' + sequenceKeyLabel(physical) + ' 停止';
  }
}
$('test-output').onkeydown = event => {
 if (recording) return;

 const m = macro();
 const physical = physicalKeyName(event);
 const pressed = physical.toLowerCase();
 const step = m?.behavior === 'repeat' && m.steps.find(item => matchesKey(item.key, physical));
 const trigger = m?.behavior !== 'repeat' && m?.trigger && matchesTrigger(m.trigger, event, physical);
 if (!step && !trigger && event.key === 'Tab' && !event.ctrlKey && !event.altKey && !event.metaKey) return;
 event.preventDefault();
 event.stopPropagation();
 if (step) {
   startTestRepeat('repeat:'+pressed, [{...step, key:physical}], 0, m.steps.indexOf(step));
 } else if (trigger) {
   if (event.repeat) return;
   previewTrigger(m, pressed, physical);
 } else if (!webExperience || pressed === 'backspace' || pressed === 'delete') {
   captureTestKey(event, physical);
 }
};
window.addEventListener('blur', () => {
 if (activeTest?.triggerKey) stopTestRepeat();
});
$('test-output').onkeyup = event => {
 const pressed = physicalKeyName(event).toLowerCase();
 if (activeTest?.triggerKey === pressed || activeTest?.key === 'repeat:' + pressed) stopTestRepeat();
};
$('test-output').addEventListener('blur', event => {
  if (event.relatedTarget !== $('loop-notice-action')) stopTestRepeat();
});
$('loop-notice-action').onclick = () => {
  stopTestRepeat();
  $('test-output').focus();
};
function installTriggerSimulator(button) {
  // 模拟已匹配的触发键，松开时只结束这次按住触发的预览。
  const source = Symbol('模拟触发');
  let held = null;
  function press(id) {
    const m = macro();
    if (held !== null || !m?.recording || !m.trigger || button.hidden) return;
    held = id;
    button.classList.add('simulated-key-down');
    previewTrigger(m, source, m.trigger);
  }
  function release() {
    held = null;
    button.classList.remove('simulated-key-down');
    if (activeTest?.triggerKey === source) stopTestRepeat();
  }
  button.onpointerdown = event => {
    if (event.button !== 0 || held !== null) return;
    button.setPointerCapture(event.pointerId);
    press(event.pointerId);
  };
  for (const type of ['pointerup', 'pointercancel', 'lostpointercapture']) {
    button.addEventListener(type, event => {
      if (held === event.pointerId) release();
    });
  }
  button.onkeydown = event => {
    if (event.key !== ' ' && event.key !== 'Enter') return;
    event.preventDefault();
    if (!event.repeat) press(event.key);
  };
  button.onkeyup = event => {
    if (held === event.key) release();
  };
  button.onblur = release;
  window.addEventListener('blur', release);
}
function installSimulatedKeypad() {
  const template = $('preview-keypad-template');
  template.replaceWith(template.content);
  installTriggerSimulator($('simulate-trigger'));
  const panel = $('simulated-keypad');
  const keys = panel.querySelector('.simulated-keypad-keys');
  const output = $('test-output');
  let held = null;

  function targetForKey() {
    const focused = document.activeElement;
    if (recording || focused === $('sequence') || focused === $('motion-key')) return focused;
    if (!output.closest('[hidden]')) output.focus({preventScroll:true});
    return output;
  }

  function sendKey(type, target, button, modifiers = {}) {
    const {altKey, ctrlKey, metaKey, shiftKey} = modifiers;
    target.dispatchEvent(new KeyboardEvent(type, {
      code:button.dataset.code, key:button.dataset.key, location:KeyboardEvent.DOM_KEY_LOCATION_NUMPAD,
      bubbles:true, cancelable:true, altKey, ctrlKey, metaKey, shiftKey,
    }));
  }

  function releaseKey() {
    if (!held) return;
    const {button, target} = held;
    held = null;
    button.classList.remove('simulated-key-down');
    sendKey('keyup', target, button);
  }

  keys.addEventListener('pointerdown', event => {
    const button = event.target.closest('button[data-code]');
    if (!button || event.button !== 0) return;
    // 保留录入框的焦点，避免触发键在点键帽前退出录入。
    event.preventDefault();
    if (held || !ready || !macro()) return;
    held = {button, target:targetForKey(), pointerId:event.pointerId};
    button.setPointerCapture(event.pointerId);
    button.classList.add('simulated-key-down');
    sendKey('keydown', held.target, button, event);
  });
  for (const type of ['pointerup', 'pointercancel', 'lostpointercapture']) {
    keys.addEventListener(type, event => {
      if (held?.pointerId === event.pointerId) releaseKey();
    });
  }
  keys.addEventListener('click', event => {
    const button = event.target.closest('button[data-code]');
    // 指针事件已经发过键，保留键盘或辅助技术触发的点击。
    if (!button || event.detail !== 0 || held || !ready || !macro()) return;
    const target = targetForKey();
    sendKey('keydown', target, button, event);
    sendKey('keyup', target, button);
  });
  panel.addEventListener('toggle', () => { if (!panel.open) releaseKey(); });
  window.addEventListener('blur', releaseKey);
}
if (demo && !desktop && !desktopBridge && !webExperience) installSimulatedKeypad();

const timingDialog = $('sequence-timings');
$('sequence-advanced').onclick = () => {
  stopRecording();
  const timing = newKeyTiming(macro());
  $('hold').value = timing.hold;
  $('gap').value = timing.gap;
  timingDialog.showModal();
  $('hold').select();
};
$('timing-cancel').onclick = () => timingDialog.close();
$('timing-form').onsubmit = event => {
  event.preventDefault();
  const m = macro();
  m.hold = $('hold').valueAsNumber;
  m.gap = $('gap').valueAsNumber;
  timingDialog.close();
  queueSave();
};
$('run-test').onclick=runCurrentTest;
$('clear-test').onclick = () => {
 stopTestRepeat();
 clearTestKeys();
 $('test-output').focus();
};
$('dialog-close').onclick=$('dialog-cancel').onclick=()=>$('dialog').close();
$('dialog-form').onsubmit=e=>{e.preventDefault();const value=$('dialog-input').value.trim();if(dialogRequiresValue&&!value){$('dialog-error').textContent='请填写内容。';return;}try{dialogAction(dialogRequiresValue?value:undefined);$('dialog').close();}catch(error){$('dialog-error').textContent=error.message;}};
const sendWindowCommand=command=>{if(desktopBridge) window.chrome.webview.postMessage(command);},topBar=document.querySelector('.top');
$('window-minimize').onclick=()=>sendWindowCommand('minimize');$('window-close').onclick=()=>sendWindowCommand('close');
topBar.addEventListener('mousedown',event=>{if(event.button===0&&!event.target.closest('button,input,label,.profile-picker'))sendWindowCommand('drag');});
if (desktopBridge) {
  const root = document.documentElement;
  const edgeWidth = parseFloat(getComputedStyle(root).getPropertyValue('--resize-edge')) || 6;
  let activeResizeDirection = '';
  const resizeDirection = ({clientX:x, clientY:y}) => {
    const horizontal = x < edgeWidth ? 'w' : x >= innerWidth - edgeWidth ? 'e' : '';
    const vertical = y < edgeWidth ? 'n' : y >= innerHeight - edgeWidth ? 's' : '';
    return vertical + horizontal;
  };
  const showResizeCursor = direction => {
    if (direction === activeResizeDirection) return;
    activeResizeDirection = direction;
    root.classList.toggle('over-resize-edge', Boolean(direction));
    root.style.setProperty('--window-resize-cursor', direction ? direction + '-resize' : '');
  };
  window.addEventListener('mousemove', event => showResizeCursor(resizeDirection(event)), true);
  document.addEventListener('mouseleave', () => showResizeCursor(''));
  window.addEventListener('mousedown', event => {
    if (event.button !== 0) return;
    const direction = resizeDirection(event);
    if (!direction) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    sendWindowCommand('resize:' + direction);
  }, true);
}
if(desktopBridge)window.chrome.webview.addEventListener('message',event=>{const data=event.data;
 if (data === 'macro-ping') {
   window.chrome.webview.postMessage('macro-alive');
   return;
 }
 if(data?.type==='macro-toggle-result'&&ready){
   macroEnabled=!!data.enabled;
   $('enable-macros').checked=macroEnabled;
   queueSave(false);
   if (!macroEnabled) { stopTestRepeat(); toast('宏已关闭。'); }
   return;
 }
 if(data?.type==='toggle-macros'&&ready){
   const enabled=$('enable-macros');
   enabled.checked=!enabled.checked;
   enabled.dispatchEvent(new Event('change'));
   return;
 }
 if(!data||data.type!=='macro-status')return;macroEnabled=!!data.enabled;$('enable-macros').checked=macroEnabled;if(data.message)toast(data.message);});
const recorder = createMacroRecorder();
loadState().finally(() => {
  ready = true;
  darkMode.disabled = false;
  if (storageBlocked) macroEnabled = false;
  $('enable-macros').checked = macroEnabled;
  $('enable-macros').disabled = storageBlocked;
  $('enable-macros-control').title = storageBlocked ? '配置读取失败，请检查配置文件后重新打开。' :
    desktopBridge ? '在设置中查看宏总开关快捷键' : '仅桌面软件可用；点击可查看说明';
  render();
  if (nativePage) {
    document.documentElement.classList.remove('starting');
    // 等到浏览器报告首屏内容已经绘制，避免只做完布局时就露出空窗口。
    let observer;
    const notify = () => {
      observer?.disconnect();
      clearTimeout(fallback);
      sendWindowCommand('desktop-ready');
    };
    // 窗口不可见时部分运行环境会暂停绘制通知。
    const fallback = setTimeout(notify, 1500);
    if (window.PerformanceObserver?.supportedEntryTypes?.includes('paint')) {
      observer = new PerformanceObserver(list => {
        if (list.getEntriesByName('first-contentful-paint').length) notify();
      });
      observer.observe({type: 'paint', buffered: true});
    } else {
      requestAnimationFrame(() => requestAnimationFrame(notify));
    }
  }
});

const shortcutDialog = $('shortcut-dialog');
const shortcutInput = $('shortcut-key');
const shortcutSave = $('shortcut-save');
const defaultHoldInput = $('default-hold');
const defaultGapInput = $('default-gap');
const macroNamesSetting = $('show-macro-names');
const loopNoticeSetting = $('show-loop-notice');
const shortcutCancel = $('shortcut-cancel');
let pendingSettings;

async function saveSettings(settings) {
  try {
    clearTimeout(saveTimer);
    saveTimer = null;
    await persistState({...statePayload(), ...settings});
    ({defaultHold, defaultGap, showMacroNames, showLoopNotice} = settings);
    renderList();
    sendMacroState();
    shortcutDialog.close();
    toast('设置已保存。');
  } catch {
    $('settings-error').textContent = '保存按键设置失败，请重试。';
  } finally {
    shortcutSave.disabled = false;
    shortcutCancel.disabled = false;
  }
}
function toggleBinding(event) {
  const key = physicalKeyName(event);
  if (modifierGroup(key) || modifierGroups.some(([, name]) => name === key)) return '';
  const modifiers = modifierGroups.filter(([flag]) => event[flag]).map(([, name]) => name);
  const standalone = /^F([1-9]|1[0-2])$/.test(key);
  const mainKey = /^(?:[a-zA-Z0-9]|Num[0-9]|Space|Enter|Insert|Delete|Home|End|PageUp|PageDown|Up|Down|Left|Right)$/.test(key);
  if (!standalone && !(mainKey && modifiers.length)) return '';
  return [...modifiers, key.length === 1 ? key.toUpperCase() : key].join(' + ');
}
const savedShortcut = desktopBridge || webExperience ? null : localStorage.getItem('macro-toggle-preview');
let previewShortcut = /^(?:[1-9]|1[0-2])$/.test(savedShortcut) ? 'F' + savedShortcut : savedShortcut || 'F8';

if (demo && !desktopBridge && !webExperience) {
  document.addEventListener('keydown', event => {
    if (!activeTest || recording || document.querySelector('dialog[open]')) return;
    if (toggleBinding(event) !== previewShortcut) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    stopTestRepeat();
  }, true);
}

shortcutInput.onkeydown = event => {
  if (event.key === 'Tab' || event.key === 'Escape') return;
  event.preventDefault();
  if (event.repeat || shortcutSave.disabled) return;
  const binding = toggleBinding(event);
  if (!binding && modifierGroup(physicalKeyName(event))) return;
  $('shortcut-error').textContent = binding ? '' : '请按 F1～F12，或按组合键，例如 Ctrl + Shift + K。';
  if (binding) {
    shortcutInput.value = binding;
    shortcutInput.scrollLeft = 0;
  }
};

$('shortcut-settings').onclick = () => {
  stopRecording();
  $('settings-error').textContent = '';
  $('shortcut-error').textContent = '';
  defaultHoldInput.value = defaultHold;
  defaultGapInput.value = defaultGap;
  macroNamesSetting.checked = showMacroNames;
  loopNoticeSetting.checked = showLoopNotice;
  pendingSettings = null;
  shortcutInput.value = previewShortcut;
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
  const key = shortcutInput.value;
  if (!defaultHoldInput.reportValidity() || !defaultGapInput.reportValidity()) return;
  const settings = {
    defaultHold: defaultHoldInput.valueAsNumber,
    defaultGap: defaultGapInput.valueAsNumber,
    showMacroNames: macroNamesSetting.checked,
    showLoopNotice: loopNoticeSetting.checked
  };
  shortcutSave.disabled = true;
  shortcutCancel.disabled = true;
  $('settings-error').textContent = '';
  $('shortcut-error').textContent = '';
  if (desktopBridge) {
    pendingSettings = settings;
    window.chrome.webview.postMessage(JSON.stringify({type:'shortcut-set', key}));
    return;
  }
  if (!webExperience) {
    previewShortcut = key;
    localStorage.setItem('macro-toggle-preview', String(key));
  }
  void saveSettings(settings);
};
if (desktopBridge) window.chrome.webview.addEventListener('message', ({data}) => {
  if (data?.type !== 'shortcut-result' || !shortcutDialog.open) return;
  shortcutInput.value = data.key;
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
