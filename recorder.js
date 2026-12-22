'use strict';

function createMacroRecorder() {
  const panel = $('recorder');
  const pad = $('capture-pad');
  const startKey = $('record-start-key');
  for (let index = 1; index <= 12; index++) startKey.add(new Option('F' + index));
  startKey.onchange = () => {
    recordStartKey = startKey.value;
    $('record-message').textContent = '';
    updateSetup();
    queueSave(false);
  };
  const devices = ['keyboard', 'mouse'];
  const mouseButtons = ['左键', '中键', '右键', '侧键 1', '侧键 2'];
  const maxTime = 300000;
  const maxEvents = 3000;
  let phase = 'idle';
  let target = null;
  let draft = null;
  const pendingEdits = new WeakMap();
  let timeline;
  let startedAt, clock, bridgeTimeout, lastPoint;
  let stopKeyHeld = false;
  let shortcutVersion = 0;
  let events = [];
  let recordedOtherCount = 0, recordedMovement = false;
  const held = new Map();

  const isKey = event => event.action === 'down' || event.action === 'up';
  const device = event => isKey(event) ? 'keyboard' : 'mouse';
  const identity = event => isKey(event) ? 'key:' + (event.vk ?? event.key) : 'button:' + event.button;
  const isPress = event => event.action === 'down' || event.action === 'mouseDown';
  const isRelease = event => event.action === 'up' || event.action === 'mouseUp';
  const enabledEvents = data => data.events.filter(event => data[device(event)]);
  const span = text => {
    const node = document.createElement('span');
    node.textContent = text;
    return node;
  };

  // 保持原始事件顺序，列表只合并成对的按压和连续的移动采样点。
  function actionsOf(source) {
    const actions = [], pending = new Map();
    let movement;
    for (const event of source) {
      if (event.action === 'move') {
        if (!movement || event.at - movement.at(-1).at > 180) {
          movement = [];
          actions.push(movement);
        }
        movement.push(event);
        continue;
      }
      if (isRelease(event)) {
        pending.get(identity(event))?.push(event);
        pending.delete(identity(event));
        continue;
      }
      const action = [event];
      actions.push(action);
      if (isPress(event)) pending.set(identity(event), action);
    }
    return actions;
  }

  function actionLabel(action) {
    const first = action[0], last = action.at(-1);
    if (isKey(first)) return sequenceKeyLabel(recordedKeyName(first));
    if (first.action === 'mouseDown') return mouseButtons[first.button] + '  (' + first.x + ', ' + first.y + ')';
    if (first.action === 'move') return '移动至 (' + last.x + ', ' + last.y + ')';
    const direction = first.action === 'wheel' ? (first.delta > 0 ? '上' : '下') : (first.delta > 0 ? '右' : '左');
    return '滚轮向' + direction + ' ' + Math.abs(first.delta);
  }

  function activeCount(data, actions) {
    return actions.filter(action => data[device(action[0])]).length;
  }

  function summary(data) {
    if (!data.events.length) return '待录制';
    const names = [data.keyboard && '键盘', data.mouse && '鼠标'].filter(Boolean);
    return names.join(' + ') + ' · ' + activeCount(data, actionsOf(data.events)) + ' 项';
  }

  function refreshEditor(data) {
    const reviewing = phase === 'review';
    $('record-save').disabled = !draft;
    speed.value = data.speed ?? 1;
    speed.oninput = () => {
      const value = Number(speed.value);
      if (!speed.validity.valid || value < 1 || value === (data.speed ?? 1)) return;
      data.speed = value;
      markDraft(data);
      $('record-save').disabled = false;
    };
    speed.onblur = () => { speed.value = data.speed ?? 1; };
    const loopGap = $('time-loop-gap');
    loopGap.value = data.loopGapMs ?? 0;
    loopGap.oninput = () => {
      const value = Number(loopGap.value);
      if (!loopGap.validity.valid || value === (data.loopGapMs ?? 0)) return;
      data.loopGapMs = value;
      markDraft(data);
      $('record-save').disabled = false;
    };
    loopGap.onblur = () => { loopGap.value = data.loopGapMs ?? 0; };
    const actions = actionsOf(data.events);
    const seconds = (data.events.at(-1).at - replayOrigin(data, data.events) + (data.tailMs ?? 0)) / 1000;
    const head = data.events[0].at, tail = data.tailMs ?? 0;
    const trimHead = $('time-trim-head'), trimTail = $('time-trim-tail');
    trimHead.disabled = !head;
    trimTail.disabled = !tail;
    trimHead.onclick = () => {
      data.events = data.events.map(event => ({...event, at: event.at - head}));
      edited(data);
    };
    trimTail.onclick = () => {
      delete data.tailMs;
      edited(data);
    };
    const info = seconds.toFixed(2) + ' 秒';
    $('record-summary').textContent = info;
    for (const name of devices) {
      const count = actions.filter(action => device(action[0]) === name).length;
      const input = $('play-' + name);
      input.checked = data[name];
      input.disabled = !count;
      if (name === 'keyboard') $('keyboard-count').textContent = count + ' 项';
      input.onchange = () => {
        if (!$('play-keyboard').checked && !$('play-mouse').checked) {
          input.checked = true;
          const message = '请至少保留一种回放设备。';
          if (reviewing) $('record-message').textContent = message;
          else toast(message);
          return;
        }
        data[name] = input.checked;
        edited(data);
      };
    }
    const mouseMode = $('mouse-position-mode');
    mouseMode.hidden = webExperience || !data.mouse || $('play-mouse').disabled;
    mouseMode.value = data.mouseMode === 'relative' ? 'relative' : 'absolute';
    mouseMode.onchange = () => {
      data.mouseMode = mouseMode.value;
      target.recording.mouseMode = mouseMode.value;
      queueSave();
    };
    timeline?.resetKeys();
    timeline?.clearPath();
    timeline = createTimeline(data, actions, enabledEvents(data));
  }

  function markDraft(data) {
    draft = data;
    if (phase === 'saved') pendingEdits.set(target, draft);
  }

  function edited(data) {
    stopTestRepeat();
    $('record-message').textContent = '';
    markDraft(data);
    refreshEditor(data);
  }

  const motionEditor = $('motion-dialog');
  let motionAnchor, applyMotionEdit;
  function closeMotionEditor() {
    applyMotionEdit = null;
    if (motionEditor.matches(':popover-open')) motionEditor.hidePopover();
  }
  motionEditor.addEventListener('beforetoggle', event => {
    if (event.newState !== 'closed') return;
    motionAnchor?.setAttribute('aria-expanded', 'false');
    if (!applyMotionEdit) return;
    const apply = applyMotionEdit;
    applyMotionEdit = null;
    if (!apply()) toast('动作数值无效，本次修改未应用。');
  });
  motionEditor.addEventListener('keydown', event => {
    if (event.key === 'Escape') {
      event.preventDefault();
      closeMotionEditor();
      motionAnchor?.focus();
    } else if (event.key === 'Enter' && event.target !== $('motion-key') && event.target.tagName !== 'SELECT' && event.target.tagName !== 'BUTTON') {
      event.preventDefault();
      if (applyMotionEdit?.()) closeMotionEditor();
    }
  });
  function positionMotionEditor() {
    if (!motionEditor.matches(':popover-open')) return;
    if (!motionAnchor?.isConnected) return closeMotionEditor();
    const anchor = motionAnchor.getBoundingClientRect();
    const width = motionEditor.offsetWidth, height = motionEditor.offsetHeight;
    const margin = 8, gap = 5;
    const below = anchor.bottom + gap;
    const above = anchor.top - gap - height;
    const top = below + height <= window.innerHeight - margin || above < margin ? below : above;
    motionEditor.style.left = Math.max(margin, Math.min(anchor.left, window.innerWidth - width - margin)) + 'px';
    motionEditor.style.top = Math.max(margin, Math.min(top, window.innerHeight - height - margin)) + 'px';
  }
  window.addEventListener('resize', positionMotionEditor);
  window.addEventListener('scroll', positionMotionEditor, true);

  function editAction(data, action, source) {
    motionAnchor?.setAttribute('aria-expanded', 'false');
    motionAnchor = source;
    const opening = !motionEditor.matches(':popover-open');
    stopTestRepeat();
    const first = action[0], last = action.at(-1);
    const key = isKey(first), move = first.action === 'move';
    const wheel = first.action === 'wheel' || first.action === 'hWheel';
    const position = move ? last : first;
    const form = $('motion-form');
    function field(name, visible, value) {
      const input = $('motion-' + name);
      input.closest('label, .motion-edit-row').hidden = !visible;
      input.disabled = !visible;
      input.value = value ?? '';
      return input;
    }
    $('motion-error').textContent = '';
    const keyInput = field('key', key, sequenceKeyLabel(recordedKeyName(first)));
    const mouseButton = field('button', first.action === 'mouseDown');
    mouseButton.selectedIndex = first.button ?? 0;
    const delta = field('delta', wheel, first.delta);
    $('position-label').textContent = move ? '终点坐标' : '屏幕坐标';
    const x = field('x', !key, position.x), y = field('y', !key, position.y);
    const time = field('time', true, first.at);
    const duration = field('duration', action.length > 1, last.at - first.at);
    let nextKey = null;
    const groups = [
      {button:$('motion-restore'), inputs:[keyInput, mouseButton, delta, x, y], keyGroup:key},
      {button:$('motion-restore-time'), inputs:[time]},
      {button:$('motion-restore-duration'), inputs:[duration]}
    ].map(group => {
      const inputs = group.inputs.filter(input => !input.disabled);
      return {...group, inputs, values:inputs.map(input => input.value)};
    });
    function updateRestore() {
      const keyChanged = nextKey && (nextKey.key !== first.key || nextKey.vk !== first.vk);
      for (const {button, inputs, values, keyGroup} of groups) {
        button.disabled = !(keyGroup && keyChanged) && inputs.every((input, index) => input.value === values[index]);
      }
    }
    form.oninput = form.onchange = updateRestore;
    for (const {button, inputs, values, keyGroup} of groups) {
      button.onclick = () => {
        inputs.forEach((input, index) => { input.value = values[index]; });
        if (keyGroup) nextKey = null;
        $('motion-error').textContent = '';
        inputs[0]?.focus();
        updateRestore();
        positionMotionEditor();
      };
    }
    updateRestore();
    keyInput.onkeydown = event => {
      if (event.key === 'Escape' || event.key === 'Tab') return;
      event.preventDefault();
      const name = physicalKeyName(event);
      if (name && !event.repeat) {
        nextKey = {key: name, vk: virtualKey(event, name)};
        keyInput.value = sequenceKeyLabel(name);
        updateRestore();
      }
    };
    form.onsubmit = event => event.preventDefault();
    applyMotionEdit = () => {
      if (!form.reportValidity()) return false;
      const start = time.valueAsNumber, length = duration.disabled ? 0 : duration.valueAsNumber;
      const fail = message => { $('motion-error').textContent = message; return false; };
      if (start + length > maxTime) return fail('动作结束时间不能超过 300000 毫秒。');
      if (wheel && !delta.valueAsNumber) return fail('滚动量不能为 0，负数表示反方向。');
      const replacements = new Map();
      action.forEach((item, index) => {
        const ratio = last.at > first.at ? (item.at - first.at) / (last.at - first.at) : Number(index > 0);
        const next = {...item, at: start + Math.round(length * ratio)};
        if (key && nextKey) Object.assign(next, nextKey);
        if (!key) {
          next.x += x.valueAsNumber - position.x;
          next.y += y.valueAsNumber - position.y;
          if (first.action === 'mouseDown') next.button = mouseButton.selectedIndex;
          if (wheel) next.delta = delta.valueAsNumber;
        }
        replacements.set(item, next);
      });
      const changed = data.events.map(item => replacements.get(item) ?? item).sort((a,b) => a.at - b.at);
      const down = new Set();
      for (const item of changed) {
        if (!isKey(item) && (![item.x, item.y].every(n => Number.isInteger(n) && Math.abs(n) <= 2147483647))) {
          return fail('坐标超出范围。');
        }
        const id = identity(item);
        if (isPress(item)) {
          if (down.has(id)) return fail('同一个按键的按住时间发生重叠，请调整时间或按键。');
          down.add(id);
        }
        if (isRelease(item)) down.delete(id);
      }
      if (JSON.stringify(changed) !== JSON.stringify(data.events)) {
        data.events = changed;
        edited(data);
      }
      return true;
    };
    if (opening) motionEditor.showPopover();
    source.setAttribute('aria-expanded', 'true');
    positionMotionEditor();
    if (source || opening) form.querySelector('input:enabled,select:enabled').focus();
  }
  function capLabel(event) {
    if (isKey(event)) {
      const name = sequenceKeyLabel(recordedKeyName(event));
      return name.length === 1 ? name.toUpperCase() : name;
    }
    if (event.action === 'move') return '移动';
    if (event.action === 'wheel') return event.delta > 0 ? '滚轮 ↑' : '滚轮 ↓';
    if (event.action === 'hWheel') return event.delta > 0 ? '滚轮 →' : '滚轮 ←';
    return mouseButtons[event.button];
  }

  function capId(event) {
    return isPress(event) || isRelease(event) ? identity(event) : capLabel(event);
  }

  function renderCaps(actions, select) {
    const caps = new Map();
    $('keyboard-caps').replaceChildren();
    $('mouse-caps').replaceChildren();
    const groups = new Map();
    for (const action of actions) {
      const id = capId(action[0]);
      if (!groups.has(id)) groups.set(id, []);
      groups.get(id).push(action);
    }
    for (const [id, group] of groups) {
      const event = group[0][0];
      if (event.action === 'move') continue;
      const singleAction = group.length === 1 ? group[0] : null;
      const cap = button(capLabel(event), e => select(id, singleAction, e.currentTarget), 'motion-cap');
      cap.title = (singleAction ? '调整' : '在时间轴上突出显示') + cap.textContent;
      if (!singleAction) cap.setAttribute('aria-pressed', 'false');
      if (cap.textContent === '空格') cap.classList.add('space-cap');
      if (!isKey(event)) cap.dataset.button = event.button ?? event.action;
      $(device(event) + '-caps').append(cap);
      caps.set(id, cap);
    }
    return caps;
  }

  // 刻度和短按标记按实际时间定位。相邻文字错行，密集处保留精确的起点和时长线。
  function drawTrack(actions, origin, duration, openAction) {
    const live = !openAction;
    const width = live ? $('time-ruler').getBoundingClientRect().width : $('timeline').clientWidth;
    if (!width) return;
    const percent = ms => 100 * ms / (duration || 1) + '%';
    const interval = duration / Math.max(2, Math.floor(width / 80));
    const unit = 10 ** Math.floor(Math.log10(Math.max(1, interval)));
    const step = [1, 2, 5, 10].find(n => n * unit >= interval) * unit;
    const ticks = [];
    const firstTick = live ? Math.max(0, Math.ceil(origin / step) * step) - origin : 0;
    for (let t = firstTick; t <= duration; t += step) {
      if (!live && t && width * (1 - t / duration) < 68) break;
      const tick = span(live ? ((t + origin) / 1000) + ' 秒' : t);
      tick.style.left = percent(t);
      ticks.push(tick);
    }
    if (duration && !live) ticks.push(span(duration + ' ms'));
    $('time-ruler').style.setProperty('--tick', duration ? percent(Math.max(1, step / 10)) : '100%');
    $('time-ruler').replaceChildren(...ticks);

    const movement = actions.filter(action => action[0].action === 'move' && (!live || action.at(-1).at >= origin));
    const other = actions.filter(action => action[0].action !== 'move');
    $('time-movement').hidden = live ? !$('capture-mouse').checked : !movement.length;
    drawMarks($('time-actions'), other);
    const bars = movement.map(action => {
      const first = action[0], last = action.at(-1);
      const start = first.at - origin, end = last.at - origin;
      const bar = button('', event => openAction?.(action, event.currentTarget), 'time-mark mouse time-movement-bar');
      bar.dataset.cap = capId(first);
      bar.style.left = percent(start);
      bar.style.width = percent(end - start);
      bar.title = actionLabel(action) + ' · ' + (live ? first.at : start) + '–' + (live ? last.at : end) + ' 毫秒';
      bar.setAttribute('aria-label', '调整鼠标移动，' + bar.title);
      bar.setAttribute('aria-controls', 'motion-dialog');
      bar.setAttribute('aria-expanded', 'false');
      return bar;
    });
    $('time-movement-marks').replaceChildren(...bars);

    function drawMarks(track, actions) {
      track.hidden = !live && !actions.length;
      const laneLimit = 7;
      const ends = Array(laneLimit).fill(-Infinity);
      let visibleLanes = live ? Number(track.style.getPropertyValue('--action-lanes')) || 2 : 1;
      const marks = document.createDocumentFragment();
      for (const action of actions) {
        const first = action[0], at = first.at - origin;
        const holding = live && action.length === 1 && isPress(first);
        const length = action.at(-1).at - first.at;
        const x = width * at / (duration || 1);
        const name = capLabel(first);
        const textWidth = Array.from(name).reduce((n, c) => n + (c.charCodeAt(0) < 128 ? 7 : 12), 0);
        const size = Math.min(98, Math.max(26, 12 + textWidth));
        // Pack offscreen actions too so their neighbors keep their rows as they scroll.
        const lastPixel = x + Math.max(size, width * length / (duration || 1));
        const lane = ends.findIndex(end => end + 4 <= x);
        if (lane >= 0) ends[lane] = holding ? Infinity : lastPixel;
        if (live && !holding && action.at(-1).at < origin) continue;
        const mark = span('');
        mark.className = 'time-mark ' + device(first);
        mark.dataset.cap = capId(first);
        mark.style.left = percent(at);
        // 按住时右端跟随录制时钟，松开后使用真实事件时长。
        if (holding) mark.style.right = 'calc(100% - var(--live-now))';
        else mark.style.width = percent(length);
        mark.title = actionLabel(action) + ' · ' + (live ? first.at : at) + ' 毫秒';
        if (lane >= 0) {
          const label = button(name, event => openAction?.(action, event.currentTarget), 'time-label');
          label.title = mark.title + '，点击调整';
          label.setAttribute('aria-expanded', 'false');
          label.setAttribute('aria-controls', 'motion-dialog');
          label.setAttribute('aria-label', '调整' + mark.title);
          label.style.width = size + 'px';
          mark.append(label);
          mark.style.setProperty('--action-lane', lane);
          visibleLanes = Math.max(visibleLanes, lane + 1);
        }
        marks.append(mark);
      }
      track.style.setProperty('--action-lanes', visibleLanes);
      track.replaceChildren(marks);
    }
  }

  const seek = $('time-seek'), play = $('time-play'), speed = $('time-speed');
  new ResizeObserver(() => timeline?.draw()).observe($('timeline'));

  const replayOrigin = (data, events) => data.preserveStart ? 0 : events[0].at;

  const pathCanvas = $('motion-path');
  window.addEventListener('resize', () => timeline?.resizePath());
  function dismissMousePath() {
    if (activeTest?.key === 'timeline') stopTestRepeat();
    else timeline?.clearPath();
  }
  document.addEventListener('keydown', event => {
    if (event.defaultPrevented || event.key !== 'Escape' || !timeline?.hasPath() || document.querySelector('dialog[open], #motion-dialog:popover-open')) return;
    dismissMousePath();
  });
  window.addEventListener('blur', dismissMousePath);
  window.addEventListener('pagehide', dismissMousePath);
  document.addEventListener('visibilitychange', () => {
    if (document.hidden) dismissMousePath();
  });

  function createDesktopMousePath(events) {
    const points = events.filter(event => !isKey(event));
    const xs = points.map(event => event.x), ys = points.map(event => event.y);
    const bounds = {left: Math.min(...xs), top: Math.min(...ys),
      right: Math.max(...xs), bottom: Math.max(...ys)};
    let started = false;
    let replace = false;
    let batch = [];
    return {
      visible: () => started,
      resize() {},
      add(event) { batch.push({x:event.x, y:event.y, click:event.action === 'mouseDown'}); },
      rewind() { batch = []; replace = started; },
      flush() {
        if (!batch.length && !replace) return;
        send('mouse-trail-draw', {points:batch, replace, ...(!started && {bounds})});
        batch = [];
        replace = false;
        started = true;
      },
      reset() {
        if (started) send('mouse-trail-clear');
        started = false;
        replace = false;
        batch = [];
      }
    };
  }

  function createMousePath(events) {
    if (desktopBridge) return createDesktopMousePath(events);
    const context = pathCanvas.getContext('2d');
    const points = events.filter(event => !isKey(event));
    const xs = points.map(event => event.x), ys = points.map(event => event.y);
    const minX = Math.min(...xs), minY = Math.min(...ys);
    const width = Math.max(...xs) - minX, height = Math.max(...ys) - minY;
    const shown = [];
    let previous, scale, centerX, centerY;

    function rewind() {
      previous = null;
      shown.length = 0;
      context.clearRect(0, 0, pathCanvas.width, pathCanvas.height);
    }

    function reset() {
      rewind();
      pathCanvas.hidden = true;
    }

    function drawPoint(event) {
      const x = (event.x - minX - width / 2) * scale + centerX;
      const y = (event.y - minY - height / 2) * scale + centerY;
      if (previous && (previous.x !== x || previous.y !== y)) {
        context.beginPath();
        context.moveTo(previous.x, previous.y);
        context.lineTo(x, y);
        stroke();
      }
      if (!previous || event.action === 'mouseDown') {
        context.beginPath();
        context.arc(x, y, event.action === 'mouseDown' ? 8 : 4, 0, Math.PI * 2);
        stroke();
      }
      previous = {x, y};
    }

    function stroke() {
      context.strokeStyle = '#187354';
      context.lineWidth = 3;
      context.stroke();
    }

    function resize() {
      if (pathCanvas.hidden) return;
      const {width: viewWidth, height: viewHeight} = pathCanvas.getBoundingClientRect();
      const density = Math.min(2, window.devicePixelRatio || 1);
      pathCanvas.width = Math.max(1, Math.round(viewWidth * density));
      pathCanvas.height = Math.max(1, Math.round(viewHeight * density));
      context.setTransform(density, 0, 0, density, 0, 0);
      context.lineCap = 'round';
      context.lineJoin = 'round';
      // 将录制点等比放进视口，支持屏幕外或多显示器上的坐标。
      centerX = viewWidth / 2;
      centerY = viewHeight / 2;
      scale = Math.min(1, Math.max(1, viewWidth - 64) / (width || 1),
        Math.max(1, viewHeight - 64) / (height || 1));
      previous = null;
      shown.forEach(drawPoint);
    }

    function add(event) {
      shown.push(event);
      if (pathCanvas.hidden) {
        pathCanvas.hidden = false;
        resize();
      } else {
        drawPoint(event);
      }
    }

    reset();
    return {add, reset, rewind, resize, flush() { if (!shown.length) pathCanvas.hidden = true; }, visible: () => !pathCanvas.hidden};
  }

  function createTimeline(data, actions, events) {
    const starts = new Map(actions.map(action => [action[0], action]));
    // 同一按键快速连按时，两次反馈之间也要留出松开的空隙。
    const nextPress = new Map(), previousPress = new Map();
    for (const [event] of actions) {
      if (!isPress(event)) continue;
      const id = identity(event);
      if (previousPress.has(id)) nextPress.set(previousPress.get(id), event.at);
      previousPress.set(id, event);
    }
    let selectedCap = null;
    const marks = $('time-marks');
    const caps = renderCaps(actions, (id, action, source) => {
      if (action) {
        const mark = Array.from(marks.querySelectorAll('.time-mark')).find(item => item.dataset.cap === id);
        openAction(action, mark?.querySelector('.time-label') ?? source);
      } else {
        selectCap(selectedCap === id ? null : id);
      }
    });
    function selectCap(id) {
      selectedCap = id;
      for (const [key, cap] of caps) {
        if (cap.hasAttribute('aria-pressed')) cap.setAttribute('aria-pressed', String(key === selectedCap));
      }
      highlightMarks();
    }
    function openAction(action, source) {
      selectCap(null);
      editAction(data, action, source);
    }
    function highlightMarks() {
      for (const mark of marks.querySelectorAll('.time-mark')) {
        mark.classList.toggle('selected', mark.dataset.cap === selectedCap);
      }
    }
    const path = createMousePath(events);
    const origin = replayOrigin(data, data.events), duration = data.events.at(-1).at - origin + (data.tailMs ?? 0);
    let drawnWidth;
    function draw() {
      const width = $('timeline').clientWidth;
      if (width && width !== drawnWidth) {
        drawnWidth = width;
        drawTrack(actions, origin, duration, openAction);
        highlightMarks();
      }
    }
    let position = 0, index = 0, frame, pathTimeout;
    const downUntil = new Map(), releases = new Map();
    seek.max = Math.max(1, duration);
    seek.disabled = !duration;
    $('time-total').textContent = duration;

    function setPosition(ms) {
      position = ms;
      seek.value = ms;
      $('time-current').textContent = ms;
      $('timeline').style.setProperty('--progress', 100 * ms / (duration || 1) + '%');
    }

    function resetKeys() {
      releases.forEach(clearTimeout);
      releases.clear();
      downUntil.clear();
      caps.forEach(cap => cap.classList.remove('pressed'));
    }

    function showEvent(event, rate) {
      const cap = caps.get(capId(event));
      if (!cap) return;
      const now = performance.now();
      if (!isRelease(event)) {
        clearTimeout(releases.get(cap));
        cap.classList.add('pressed');
        const gap = (nextPress.get(event) ?? Infinity) - event.at;
        downUntil.set(cap, now + Math.min(95, gap * 0.65 / rate));
        if (isPress(event)) return;
      }
      // 短按可能在一帧内就已松开，只延长键帽反馈，不改变事件或下一步的时间。
      const left = downUntil.get(cap) - now;
      if (left > 0) releases.set(cap, setTimeout(() => cap.classList.remove('pressed'), left));
      else cap.classList.remove('pressed');
    }

    function stop() {
      cancelAnimationFrame(frame);
      play.classList.remove('playing');
      speed.disabled = false;
      play.textContent = position >= duration ? '重播' : position ? '继续' : '播放';
    }

    function clearPath() {
      clearTimeout(pathTimeout);
      path.reset();
    }

    function cancel() {
      resetKeys();
      setPosition(0);
      clearPath();
      stop();
    }

    function jump(ms) {
      clearTimeout(pathTimeout);
      if (activeTest?.cancel === cancel) {
        cancelAnimationFrame(frame);
        activeTest = null;
      } else {
        stopTestRepeat();
      }
      resetKeys();
      setPosition(ms);
      // 拖动时只还原当前位置，避免逐个重放指针之前的动作。
      index = 0;
      path.rewind();
      const down = new Set();
      while (index < events.length && events[index].at - origin <= ms) {
        const event = events[index++];
        if (!isKey(event)) path.add(event);
        if (isPress(event)) down.add(identity(event));
        if (isRelease(event)) down.delete(identity(event));
      }
      path.flush();
      if (path.visible()) pathTimeout = setTimeout(clearPath, 2000);
      for (const id of down) caps.get(id).classList.add('pressed');
      stop();
    }

    function start(key, limit = 1) {
      const loop = limit !== 1;
      const testing = key !== 'timeline';
      const lastPress = key.startsWith('latch:') ? events.findLast(isPress) : null;
      let holdingLast = false;
      stopTestRepeat();
      clearTimeout(pathTimeout);
      if (testing || position >= duration || !position) {
        resetKeys();
        clearPath();
        index = 0;
        setPosition(0);
      }
      speed.disabled = testing;
      play.textContent = '暂停';
      play.classList.add('playing');
      const state = {key, stoppable:limit === 0, cancel};
      activeTest = state;
      let elapsed = position, previous = performance.now(), remaining = limit;
      function tick() {
        if (activeTest !== state) return;
        const now = performance.now();
        const rate = data.speed ?? 1;
        elapsed += (now - previous) * rate;
        previous = now;
        setPosition(Math.min(duration, Math.floor(elapsed)));
        const output = [];
        while (index < events.length && events[index].at - origin <= position) {
          const event = events[index++];
          if (holdingLast && isRelease(event) && identity(event) === identity(lastPress)) continue;
          showEvent(event, rate);
          if (!testing && !isKey(event)) path.add(event);
          if (event === lastPress) holdingLast = true;
          const action = starts.get(event);
          if (testing && action) output.push(isKey(event) ? sequenceKeyLabel(recordedKeyName(event)) : actionLabel(action));
        }
        path.flush();
        if (output.length) appendTestKeys(...output);
        if (position === duration && (!loop || remaining === 1)) {
          if (holdingLast) return;
          clearPath();
          activeTest = null;
          stop();
          return;
        }
        if (loop && elapsed >= Math.max(20, duration)) {
          if (remaining) remaining--;
          elapsed %= Math.max(20, duration);
          index = 0;
        }
        frame = requestAnimationFrame(tick);
      }
      tick();
    }

    draw();
    setPosition(0);
    play.textContent = '播放';
    play.onmousedown = event => {
      // 测试框失焦会结束测试，点暂停时先保留当前位置。
      if (play.classList.contains('playing')) event.preventDefault();
    };
    play.onclick = () => {
      if (play.classList.contains('playing')) jump(position);
      else start('timeline');
    };
    seek.oninput = () => jump(seek.valueAsNumber);
    return {start, draw, resetKeys, resizePath:path.resize, clearPath, hasPath:path.visible};
  }

  function preview(key, limit) {
    if (phase !== 'saved') return;
    timeline.start(key, limit);
  }

  const send = (type, fields = {}) => window.chrome.webview.postMessage(JSON.stringify({type, ...fields}));
  const capturing = () => ['starting', 'live', 'stopping'].includes(phase);

  function renderPage(item) {
    const next = item?.recording ? item : null;
    if (target === next) return;
    if (next && !next.recording.events.length) clearTestKeys();
    if (desktopBridge && capturing()) send('record-cancel');
    target = next;
    draft = pendingEdits.get(next) ?? null;
    events = [];
    held.clear();
    panel.hidden = !target;
    if (!target) {
      showPhase('idle');
      return;
    }
    if (target.recording.events.length) showPhase('saved');
    else setup();
  }

  function showPhase(next, message = '') {
    if (desktopBridge && phase === 'setup' && next !== 'setup' && next !== 'starting') setDesktopShortcut(0);
    stopTestRepeat();
    timeline?.resetKeys();
    timeline?.clearPath();
    timeline = null;
    closeMotionEditor();
    phase = next;
    cancelAnimationFrame(clock);
    clearTimeout(bridgeTimeout);
    const setupPage = next === 'setup', review = next === 'review', saved = next === 'saved';
    const simulate = $('simulate-trigger');
    if (simulate) simulate.hidden = !saved;
    const active = capturing();
    const axis = $('timeline');
    if (active && axis.parentElement !== pad) {
      $('time-ruler').replaceChildren();
      $('time-actions').replaceChildren();
      $('time-actions').style.removeProperty('--action-lanes');
      $('time-movement-marks').replaceChildren();
      $('time-movement').hidden = true;
      pad.append(axis);
    } else if (!active && axis.parentElement === pad) {
      $('motion-preview').insertBefore(axis, document.querySelector('.time-controls'));
    }
    axis.inert = active;
    const locked = active || review;
    // 录制时保留窗口控制，避免切换配置或删除本次录制的目标。
    for (const element of document.querySelectorAll('aside, .profile-picker, .top-actions, #shortcut-settings')) {
      element.inert = locked;
    }
    document.querySelector('.sequence-control-row').hidden = locked;
    const footer = document.querySelector('#editor footer');
    const recorded = next !== 'idle';
    footer.hidden = recorded;
    const deleteButton = $('delete-macro');
    const deleteSlot = recorded ? $('behavior').parentElement : footer.querySelector('.footer-actions');
    if (deleteButton.parentElement !== deleteSlot) deleteSlot.append(deleteButton);
    if (next === 'idle') return;

    const titles = {
      setup:'录制设备', starting:'准备录制', live:'正在录制', stopping:'正在停止',
      review:'调整录制', saved:'录制动作'
    };
    $('record-title').textContent = titles[next];
    $('record-setup').hidden = $('record-start').hidden = !setupPage;
    startKey.hidden = !setupPage || webExperience;
    $('record-stats').hidden = pad.hidden = $('record-stop').hidden = !active;
    $('record-stop').disabled = next !== 'live';
    $('record-again').hidden = $('record-summary').hidden = $('record-playback-devices').hidden = $('record-editor').hidden = !(saved || review);
    $('record-cancel').hidden = saved || (setupPage && !target.recording.events.length && !isNewEmptyMacro(target));
    $('record-help').hidden = saved || review;
    $('record-message').textContent = message;
    if (setupPage) updateSetup();
    if (active) {
      $('record-stop').textContent = recordStartKey ? '停止录制 (' + recordStartKey + ')' : '停止录制';
      $('record-help').textContent = recordStartKey
        ? '点击「停止录制」或按 ' + recordStartKey + ' 停止。'
        : '点击「停止录制」结束本次录制。';
    }
    if (saved || review) {
      refreshEditor(draft ?? structuredClone(target.recording));
    }
  }

  const shortcutNumber = () => Number(recordStartKey.slice(1));

  function setDesktopShortcut(key) {
    send('record-shortcut', {key, version:++shortcutVersion});
  }

  function canStartFromShortcut() {
    return phase === 'setup' && !recording && !document.querySelector('dialog[open]') && !$('record-start').disabled;
  }

  function updateSetup() {
    const keys = $('capture-keyboard').checked, mouse = $('capture-mouse').checked;
    $('record-start').disabled = !keys && !mouse;
    startKey.value = recordStartKey;
    $('record-start').textContent = recordStartKey ? '开始录制 (' + recordStartKey + ')' : '开始录制';
    const canRecord = keys || mouse;
    if (desktopBridge) setDesktopShortcut(canRecord ? shortcutNumber() : 0);
    const locationHint = desktopBridge ? '开始后切到目标窗口操作' : '开始后在网页录制区内操作';
    const help = desktopBridge && recordStartKey
      ? '切到目标窗口后，按 ' + recordStartKey + ' 开始或停止录制。'
      : locationHint + (recordStartKey
        ? '，点击「停止录制」或按 ' + recordStartKey + ' 停止。'
        : '，点击「停止录制」结束。');
    $('record-help').textContent = canRecord ? help : '请至少选择一种录制设备。';
  }

  function setup() {
    stopRecording();
    stopTestRepeat();
    draft = null;
    const data = target.recording;
    for (const name of devices) {
      $('capture-' + name).checked = data.events.length
        ? data.events.some(event => device(event) === name) : data[name];
    }
    showPhase('setup');
  }

  function cancel() {
    if (cancelNewMacro(target)) return;
    if (desktopBridge && capturing()) send('record-cancel');
    draft = pendingEdits.get(target) ?? null;
    events = [];
    held.clear();
    if (target.recording.events.length) showPhase('saved');
    else setup();
  }

  function finish(source, reason = '', endedAt = null) {
    held.clear();
    events = [];
    if (!source.length) {
      showPhase('setup', reason || '没有录到动作，请重新开始。');
      return;
    }
    draft = {preserveStart:true, keyboard:source.some(isKey), mouse:source.some(event => !isKey(event)), events:source};
    if (target.recording.mouseMode === 'relative') draft.mouseMode = 'relative';
    if (target.recording.speed !== undefined) draft.speed = target.recording.speed;
    if (target.recording.loopGapMs !== undefined) draft.loopGapMs = target.recording.loopGapMs;
    if (Number.isFinite(endedAt) && endedAt > source.at(-1).at) {
      draft.tailMs = endedAt - source.at(-1).at;
    }
    if (target.recording.events.length) showPhase('review', reason);
    else save(reason);
  }

  function save(reason = '') {
    const previous = target.recording;
    target.recording = draft;
    if (new Blob([JSON.stringify(statePayload())]).size > 1024 * 1024) {
      target.recording = previous;
      showPhase(previous.events.length && phase === 'saved' ? 'saved' : 'review', '配置容量已满，请减少动作或缩短录制时间。');
      return;
    }
    pendingEdits.delete(target);
    draft = null;
    showPhase('saved', reason);
    render();
  }

  function startClock() {
    showPhase('live');
    startedAt = performance.now();
    recordedOtherCount = 0;
    recordedMovement = false;
    $('record-count').textContent = '0 条记录';
    $('record-clock').textContent = '00:00';
    const keys = $('capture-keyboard').checked, mouse = $('capture-mouse').checked;
    const devicesText = keys && mouse ? '键盘和鼠标' : keys ? '键盘' : '鼠标';
    $('pad-help').textContent = desktopBridge ? '正在录制' + devicesText + '，请切到目标窗口操作。'
      : mouse ? (keys ? '在这里按键、移动、点击或滚动鼠标' : '在这里移动、点击或滚动鼠标') : '请按下要录制的键';
    pad.focus();
    const axis = $('timeline'), readout = $('record-clock');
    const windowMs = 5000, bufferMs = 1000;
    let drawnOrigin, drawnWidth, drawnLast, pixelsPerMs, lastDraw = -Infinity;
    let shownSeconds = 0;
    function updateClock(now) {
      if (phase !== 'live') return;
      const ms = Math.max(0, now - startedAt), elapsed = Math.floor(ms / 1000);
      if (elapsed >= 300) {
        stop('录制已满 5 分钟。');
        return;
      }
      if (elapsed !== shownSeconds) {
        shownSeconds = elapsed;
        readout.textContent = [Math.floor(elapsed / 60), elapsed % 60].map(n => String(n).padStart(2,'0')).join(':');
      }
      const width = axis.clientWidth, lastEvent = events.at(-1);
      // Leave room after the latest action for the left-aligned label.
      const rightMarginMs = Math.min(1000, 96 * windowMs / (width || 1));
      const viewStart = ms - windowMs + rightMarginMs;
      const origin = Math.floor(viewStart / bufferMs) * bufferMs;
      if (origin !== drawnOrigin || width !== drawnWidth ||
          (lastEvent !== drawnLast && now - lastDraw >= 30)) {
        drawTrack(actionsOf(events), origin, windowMs + bufferMs);
        pixelsPerMs = $('time-ruler').getBoundingClientRect().width / (windowMs + bufferMs);
        drawnWidth = width;
        drawnOrigin = origin;
        drawnLast = lastEvent;
        lastDraw = now;
      }
      axis.style.setProperty('--live-now', 100 * (ms - drawnOrigin) / (windowMs + bufferMs) + '%');
      axis.style.setProperty('--live-offset', -(viewStart - drawnOrigin) * pixelsPerMs + 'px');
      clock = requestAnimationFrame(updateClock);
    }
    updateClock(performance.now());
  }

  function requestDesktop(type, fields) {
    bridgeTimeout = setTimeout(() => {
      send('record-cancel');
      showPhase('setup', '桌面录制没有响应，请重新开始。');
    }, 5000);
    send(type, fields);
  }

  function start(version = 0) {
    stopRecording();
    stopTestRepeat();
    events = [];
    held.clear();
    lastPoint = null;
    stopKeyHeld = false;
    if (!desktopBridge) return startClock();
    showPhase('starting');
    requestDesktop('record-start', {
      keyboard:$('capture-keyboard').checked, mouse:$('capture-mouse').checked,
      shortcut:shortcutNumber(), version
    });
  }

  function stop(reason = '') {
    if (phase !== 'live') return;
    if (desktopBridge) {
      showPhase('stopping');
      requestDesktop('record-stop');
      return;
    }
    const end = elapsedTime();
    for (const item of [...held.values()].reverse()) {
      if (isKey(item)) events.push({...item, action:'up', at:end});
      else events.push({...item, ...lastPoint, action:'mouseUp', at:end});
    }
    finish(events, reason, end);
  }

  if (desktopBridge) {
    window.chrome.webview.addEventListener('message', ({data}) => {
      if (data?.type === 'record-shortcut-pressed') {
        if (data.version === shortcutVersion && canStartFromShortcut()) start(data.version);
        return;
      }
      if (data?.type === 'record-shortcut-error') {
        if (phase === 'setup' && data.version === shortcutVersion) $('record-message').textContent = data.message;
        return;
      }
      if (data?.type === 'mouse-trail-error') {
        dismissMousePath();
        toast('无法绘制屏幕轨迹，请查看错误日志。');
        return;
      }
      if (!capturing() || !data) return;
      if (data.type === 'record-started' && phase === 'starting') startClock();
      if (data.type === 'record-progress' && phase === 'live') {
        events.splice(data.offset, events.length - data.offset, ...data.events);
        if (data.count) $('record-count').textContent = data.count + ' 条记录';
      }
      if (data.type === 'record-finished') finish(data.events, data.reason, data.endedAt);
      if (data.type === 'record-error') showPhase('setup', data.message);
    });
  }

  const specialKeyNames = {
    91:'LWin', 92:'RWin', 160:'LShift', 161:'RShift', 162:'LCtrl', 163:'RCtrl',
    164:'LAlt', 165:'RAlt', 106:'NumMultiply', 107:'NumAdd', 109:'NumSubtract',
    110:'NumDecimal', 111:'NumDivide', 256:'NumEnter',
  };
  function recordedKeyName(event) {
    if (event.vk >= 96 && event.vk <= 105) return 'Num' + (event.vk - 96);
    return specialKeyNames[event.vk] ?? event.key;
  }
  function virtualKey(event, name = physicalKeyName(event)) {
    if (/^Num[0-9]$/.test(name)) return 96 + Number(name.slice(3));
    if (/^[a-z0-9]$/i.test(name)) return name.toUpperCase().charCodeAt(0);
    for (const [vk, key] of Object.entries(specialKeyNames)) {
      if (key === name) return Number(vk);
    }
    const vk = event.keyCode;
    return vk >= 8 && vk <= 254 && vk !== 229 ? vk : undefined;
  }
  const elapsedTime = () => Math.min(maxTime, Math.round(performance.now() - startedAt));
  function onSegment(first, middle, last) {
    return middle.x >= Math.min(first.x, last.x) && middle.x <= Math.max(first.x, last.x) &&
      middle.y >= Math.min(first.y, last.y) && middle.y <= Math.max(first.y, last.y) &&
      (middle.x - first.x) * (last.y - first.y) === (middle.y - first.y) * (last.x - first.x);
  }

  function capture(item) {
    item.at = elapsedTime();
    const id = identity(item);
    const full = '已达到录制数量上限。';
    if (isPress(item)) {
      if (held.has(id)) return;
      if (events.length + held.size + 2 > maxEvents) return stop(full);
      held.set(id, item);
    }
    if (isRelease(item) && !held.delete(id)) return;
    const previous = events.at(-2), latest = events.at(-1);
    if (item.action === 'move' && previous?.action === 'move' && latest.action === 'move' &&
        item.at - previous.at <= 20 && onSegment(previous, latest, item)) {
      events[events.length - 1] = item;
    } else events.push(item);
    if (item.action !== 'move' || !recordedMovement) {
      if (item.action === 'move') recordedMovement = true;
      else recordedOtherCount++;
      $('record-count').textContent = (recordedOtherCount + Number(recordedMovement)) + ' 条记录';
    }
    if (events.length + held.size >= maxEvents) stop(full);
  }

  function captureKey(event) {
    const modified = event.ctrlKey || event.altKey || event.shiftKey || event.metaKey;
    const shortcut = !webExperience && recordStartKey && event.key === recordStartKey;
    const down = event.type === 'keydown';
    if (!desktopBridge && shortcut && !event.defaultPrevented && !modified && canStartFromShortcut()) {
      event.preventDefault();
      event.stopPropagation();
      // 等启动键松开再开启录制，避免该键进入录制结果。
      if (!down) start();
      return;
    }
    if (phase !== 'live') return;
    event.preventDefault();
    event.stopPropagation();
    if (!desktopBridge && shortcut && (stopKeyHeld || (down && !event.repeat && !modified))) {
      stopKeyHeld = down;
      if (!down) stop();
      return;
    }
    if (desktopBridge || event.repeat || !$('capture-keyboard').checked) return;
    const key = physicalKeyName(event);
    if (key) capture({action:event.type === 'keydown' ? 'down' : 'up', key, vk:virtualKey(event, key)});
  }

  function captureMouse(event) {
    if (phase !== 'live' || desktopBridge || !$('capture-mouse').checked) return;
    event.preventDefault();
    // Toy 只记录网页内的位置。
    const point = webExperience
      ? {x:Math.round(event.clientX), y:Math.round(event.clientY)}
      : {x:Math.round(event.screenX), y:Math.round(event.screenY)};
    lastPoint = point;
    if (event.type === 'wheel') {
      if (event.deltaY) capture({...point, action:'wheel', delta:-Math.sign(event.deltaY) * 120});
      if (event.deltaX && phase === 'live') capture({...point, action:'hWheel', delta:Math.sign(event.deltaX) * 120});
    } else if (event.type === 'mousemove') {
      capture({...point, action:'move'});
    } else if (event.button >= 0 && event.button <= 4) {
      capture({...point, action:event.type === 'mousedown' ? 'mouseDown' : 'mouseUp', button:event.button});
    }
  }

  document.addEventListener('keydown', captureKey, true);
  document.addEventListener('keyup', captureKey, true);
  pad.oncontextmenu = pad.onauxclick = event => event.preventDefault();
  pad.addEventListener('wheel', captureMouse, {passive:false});
  pad.onmousedown = pad.onmousemove = captureMouse;
  document.addEventListener('mouseup', event => {
    if (held.has('button:' + event.button)) captureMouse(event);
  });
  window.addEventListener('blur', () => {
    if (!desktopBridge && phase === 'live') stop('已离开网页，录制已停止。');
  });
  $('record-again').onclick = setup;
  $('capture-keyboard').onchange = $('capture-mouse').onchange = () => {
    updateSetup();
    if (!target.recording.events.length) {
      target.recording.keyboard = $('capture-keyboard').checked;
      target.recording.mouse = $('capture-mouse').checked;
      queueSave(false);
    }
  };
  $('record-cancel').onclick = cancel;
  $('record-start').onclick = () => start();
  $('record-stop').onclick = () => stop();
  $('record-save').onclick = () => { if (draft) save(); };
  function loopLabels(data) {
    const mouse = new Set(), keyboard = new Set();
    for (const event of data.events) {
      if (data[device(event)] === false) continue;
      if (event.action === 'down') keyboard.add(sequenceKeyLabel(recordedKeyName(event)));
      if (event.action === 'move') mouse.add('鼠标移动');
      if (event.action === 'mouseDown') mouse.add('鼠标' + mouseButtons[event.button]);
      if (event.action === 'wheel') mouse.add('鼠标滚轮');
      if (event.action === 'hWheel') mouse.add('水平滚轮');
    }
    return [...mouse, ...keyboard];
  }
  return {renderPage, summary, preview, loopLabels};
}
