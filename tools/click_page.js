// Press the tablet page's buttons the way a technician would, in headless
// Microsoft Edge, and save a picture after each answer.
//   node tools/click_page.js <page url> <output folder>
// Needs playwright-core (npm) and Microsoft Edge; no browser download.
// Run it while scripts/page_demo.sh is running on the target.
const { chromium } = require('playwright-core');

const url = process.argv[2] || 'http://127.0.0.1:8080/';
const out = process.argv[3] || '.';
const NAME = 'chen', PIN = '5307', WRONG = '1111';

function log(s) { console.log(new Date().toISOString().slice(11, 23) + ' ' + s); }

(async () => {
  const browser = await chromium.launch({ channel: 'msedge', headless: true });
  const page = await browser.newPage({ viewport: { width: 1280, height: 960 } });
  await page.goto(url);
  await page.waitForSelector('#bannerTitle');
  await page.waitForTimeout(2500);
  log('banner before: ' + await page.textContent('#bannerTitle'));
  await page.screenshot({ path: out + '/click-0-before.png' });

  // Click, then wait for the page's own answer line to change.
  async function answer(click) {
    const before = await page.textContent('#msg');
    await click();
    await page.waitForFunction(b => document.getElementById('msg').textContent !== b, before, { timeout: 10000 });
    const msg = await page.textContent('#msg');
    log('answer: ' + msg);
  }

  await page.fill('#pname', NAME);
  await page.fill('#ppin', PIN);
  await answer(() => page.click('#placeForm button'));
  await page.waitForTimeout(2500);
  log('banner with the lock on: ' + await page.textContent('#bannerTitle'));
  await page.screenshot({ path: out + '/click-1-placed.png' });

  const row = '.lock[data-tech="' + NAME + '"]';
  await page.fill(row + ' input', WRONG);
  await answer(() => page.click(row + ' button'));
  await page.waitForTimeout(1500);
  await page.screenshot({ path: out + '/click-2-wrong-pin.png' });

  await page.fill(row + ' input', PIN);
  await answer(() => page.click(row + ' button'));
  await page.waitForTimeout(3500);
  log('locks left on the page: ' + await page.locator('.lock').count());
  log('banner after: ' + await page.textContent('#bannerTitle'));
  await page.screenshot({ path: out + '/click-3-removed.png' });
  await browser.close();
})().catch(e => { console.error('click_page failed: ' + e.message); process.exit(1); });
