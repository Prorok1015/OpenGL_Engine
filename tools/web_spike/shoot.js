// shoot.js <picture.png> <seconds> [query] [port]: opens the page, prints its console and takes the canvas.
const { chromium } = require('playwright');
(async () => {
	const [out, seconds, query = '', port = '8123'] = process.argv.slice(2);
	const browser = await chromium.launch({ args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'] });
	const page = await browser.newPage({ viewport: { width: 1920, height: 1080 } });
	page.on('console', message => console.log(message.text()));
	page.on('pageerror', error => console.log('PAGEERROR ' + error.stack));
	await page.goto(`http://127.0.0.1:${port}/?${query}`);
	await page.waitForTimeout(seconds * 1000);
	await page.screenshot({ path: out });
	await browser.close();
})();
