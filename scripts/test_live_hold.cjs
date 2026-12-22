// 在源码目录用 Node + Playwright 无头运行，只向隔离页面发送按键。
const {chromium} = require('playwright');
const assert = require('node:assert/strict');

(async () => {
  const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH});
  try {
    const page = await browser.newPage();
    page.setDefaultTimeout(3000);
    await page.route('https://test.invalid/**', route => {
      const path = new URL(route.request().url()).pathname.slice(1) || 'index.html';
      return route.fulfill({path});
    });
    await page.clock.install({time:new Date('2026-01-01T00:00:00Z')});
    await page.goto('https://test.invalid/?dev=1');
    await page.click('#add-macro');
    await page.click('#add-recorded-macro');
    await page.clock.pauseAt(new Date('2026-01-01T00:00:10Z'));
    await page.locator('#record-start').evaluate(button => button.click());
    const marks = page.locator('#time-actions .time-mark.keyboard');
    const widths = () => marks.evaluateAll(nodes => nodes.map(n => n.getBoundingClientRect().width));
    await page.keyboard.down('s');
    await page.clock.runFor(100);
    const [short] = await widths();
    await page.clock.runFor(500);
    const [long] = await widths();
    console.log('按住 100 和 600 毫秒时的条宽', short, long);
    assert.ok(long > short + 20, '未松键时，时长条应持续增长');
    await page.keyboard.down('d');
    await page.clock.runFor(150);
    const rows = await marks.evaluateAll(nodes => nodes.map(n => n.getBoundingClientRect().top));
    assert.equal(new Set(rows).size, 2, '同时按住的键应分行');
    await page.keyboard.up('s');
    await page.clock.runFor(100);
    const [released, held] = await widths();
    await page.clock.runFor(500);
    const [fixed, growing] = await widths();
    assert.equal(fixed, released);
    assert.ok(growing > held + 20);
    await page.clock.fastForward(6500);
    await page.clock.runFor(50);
    assert.deepEqual(await marks.allTextContents(), ['D'], '跨过时间窗后应保留仍按住的键');
    await page.keyboard.up('d');
    await page.clock.runFor(100);
    await page.locator('#record-stop').evaluate(button => button.click());
    await page.clock.runFor(100);
    assert.equal(await marks.count(), 2, '停止后应只有两个动作');
  } finally {
    await browser.close();
  }
})();
