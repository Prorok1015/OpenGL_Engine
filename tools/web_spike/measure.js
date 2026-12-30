// measure.js [query] [port]: time to the first picture of the scene, frames a second, memory. A software GPU here: compare, do not quote.
const { chromium } = require('playwright');
(async () => {
	const [query = '', port = '8123'] = process.argv.slice(2);
	const browser = await chromium.launch({ args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'] });
	const page = await browser.newPage({ viewport: { width: 1920, height: 1080 } });
	const marks = {};
	page.on('console', async message => {
		const text = message.text();
		for (const [name, part] of [['engine started', 'opened project'], ['level loaded', 'level loaded'], ['text shader', "'text_sdf{"], ['exit', 'EXIT']]) {
			if (text.includes(part) && !marks[name]) marks[name] = Math.round(await page.evaluate(() => performance.now()));
		}
	});
	page.on('pageerror', error => console.log('PAGEERROR ' + error.message));
	await page.goto(`http://127.0.0.1:${port}/?${query}`);
	await page.waitForTimeout(12000);
	const memory = await page.evaluate(() => ({ wasm_mb: Math.round((typeof wasmMemory !== 'undefined' ? wasmMemory.buffer.byteLength : 0) / 1048576),
		isolated: crossOriginIsolated }));
	memory.workers = page.workers().length;
	console.log(JSON.stringify({ marks, memory }));
	await browser.close();
})();
