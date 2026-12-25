// 在源码目录使用 Node + Playwright 无头运行。测试数据只写入隔离的浏览器会话。
const assert = require('node:assert/strict');
const {chromium} = require('playwright');

function child(id, key) {
  return {
    id, parentId:1, name:'222', program:'',
    macros:[{
      id:id + 10, name:'按键' + key, enabled:true, trigger:'', behavior:'once',
      text:key, steps:[{key, hold:50, gap:30}]
    }]
  };
}

(async () => {
  const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH});
  try {
    const page = await browser.newPage();
    page.setDefaultTimeout(5000);
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    await page.route('https://test.invalid/**', route => {
      const path = new URL(route.request().url()).pathname.slice(1) || 'index.html';
      return route.fulfill({path});
    });
    await page.addInitScript(state => {
      const key = 'key-assistant.dev.state';
      if (!localStorage.getItem(key)) localStorage.setItem(key, JSON.stringify(state));
    }, {
      selectedProfile:3, selectedMacro:13,
      profiles:[
        {id:1, name:'日常使用', program:'', macros:[]}, child(2, '4'),
        {id:4, name:'游戏配置', program:'', macros:[]}, child(3, '8')
      ]
    });

    await page.goto('https://test.invalid/?dev=1');
    const row = id => page.locator('[data-profile-id="' + id + '"]');
    const edit = async id => {
      await row(id).hover();
      await row(id).locator('.profile-edit').click();
    };
    await page.waitForSelector('#profile-label:not(:empty)');
    await page.click('#profile');
    await row(1).hover();
    await row(2).waitFor();
    assert.deepEqual(await page.locator('#profile-children .profile-name').allTextContents(), ['222（2）', '222']);
    assert.equal(await page.locator('#profile-number, #profile-children small').count(), 0);
    const option = id => row(id).locator('.profile-option');
    const order = (panel = 'children') => page.locator('#profile-' + panel + ' [data-profile-id]').evaluateAll(
      rows => rows.map(item => item.dataset.profileId)
    );
    // 拖动未选中的同名项。松手前只预览位移，Esc 取消且不能触发点击。
    const box = await option(2).boundingBox();
    const next = await option(3).boundingBox();
    await page.mouse.move(box.x + 30, box.y + 12);
    await page.mouse.down();
    await page.mouse.move(box.x + 30, next.y + 9, {steps:4});
    assert.ok(await row(2).evaluate(el => el.classList.contains('dragging')));
    assert.ok(await row(3).evaluate(el => el.style.transform.includes('translateY')));
    assert.deepEqual(await order(), ['2', '3']);
    await page.keyboard.press('Escape');
    await page.mouse.up();
    assert.deepEqual(await order(), ['2', '3']);
    assert.equal(await option(3).getAttribute('aria-checked'), 'true');

    // 等回位完成再按两行的中心定位，避免在动画途中取到重叠的坐标。
    await page.waitForFunction(() => !document.querySelector('#profile-children')
      .getAnimations({subtree:true}).some(animation => animation.playState === 'running'));
    await option(2).dragTo(option(3));
    assert.deepEqual(await order(), ['3', '2']);
    await option(1).dragTo(option(4));
    assert.deepEqual(await order('roots'), ['4', '1']);
    assert.equal(await option(3).getAttribute('aria-checked'), 'true');
    assert.match(await page.innerText('#macro-list'), /8/);
    // 在菜单仍然打开时检查自动保存，同时覆盖父子数据交错存放的情况。
    await page.waitForFunction(() => {
      const state = JSON.parse(localStorage.getItem('key-assistant.dev.state'));
      return (state.order || state.profiles.map(item => item.id)).join() === '4,3,1,2';
    });
    await page.reload();
    await page.waitForSelector('#profile-label:not(:empty)');
    await page.click('#profile');
    await row(1).hover();
    await row(2).waitFor();
    assert.deepEqual(await order('roots'), ['4', '1']);
    assert.deepEqual(await order(), ['3', '2']);
    assert.match(await page.innerText('#macro-list'), /8/);
    await edit(2);
    assert.equal(await page.inputValue('#profile-rename-input'), '222（2）');
    await page.fill('#profile-rename-input', ' 222 ');
    await page.click('.profile-menu-confirm');
    assert.match(await page.innerText('.profile-menu-editor .error'), /同级/);
    await page.fill('#profile-rename-input', '四号');
    await page.click('.profile-menu-confirm');
    assert.equal(await page.innerText('#profile-label'), '222');
    assert.match(await page.innerText('#macro-list'), /8/);
    await row(2).locator('.profile-option').click();
    assert.match(await page.innerText('#macro-list'), /4/);

    // 删除初始编号 1 后，恢复宏时不能再依赖这个编号。
    await page.click('#profile');
    await edit(1);
    await page.click('.profile-remove');
    await page.click('#dialog-confirm');
    await page.reload();
    await page.waitForSelector('#profile-label:not(:empty)');
    assert.equal(await page.innerText('#profile-label'), '四号');
    assert.match(await page.innerText('#macro-list'), /4/);
    await page.click('#profile');
    assert.equal(await page.locator('#profile-roots .profile-option-row').count(), 3);
    await row(3).locator('.profile-option').click();
    assert.match(await page.innerText('#macro-list'), /8/);
    assert.deepEqual(errors, []);
    console.log('父子配置拖动与取消、松手保存、同名项编辑、父配置删除及重载通过');
  } finally {
    await browser.close();
  }
})();
