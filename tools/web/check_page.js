// check_page.js <folder of the build> <page.html> <output folder> <browser>...
// Opens the sandbox's page in each browser (chromium, firefox, webkit of Playwright), waits for its UI scene, takes a
// picture, makes the page smaller and clicks a button. Fails on an error of the engine or of WebGL, on a page that does
// not load its level, on a picture without content and on a click without an answer. The pictures and the consoles stay
// in the output folder.
const fs = require('fs');
const http = require('http');
const path = require('path');
const playwright = require('playwright');

const LEVEL_MS = 90000;
const SETTLE_MS = 5000;
const QUERY = 'game/start_level=levels/ui_scene.desc';
const TYPES = { '.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm' };
const BAD = [/\[(error|critical)\]/, /GL_INVALID/, /WebGL: INVALID/, /^page: (?!exit 0)/];

function serve(root) {
	const server = http.createServer((request, response) => {
		const file = path.join(root, path.normalize(decodeURIComponent(request.url.split('?')[0])));
		if (!file.startsWith(root + path.sep) || !fs.existsSync(file)) {
			response.writeHead(404).end();
			return;
		}
		response.writeHead(200, { 'Content-Type': TYPES[path.extname(file)] || 'application/octet-stream' });
		fs.createReadStream(file).pipe(response);
	});
	return new Promise(resolve => server.listen(0, '127.0.0.1', () => resolve(server)));
}

// How many colours a coarse grid over the canvas shows.
async function colours(page, picture) {
	return page.evaluate(async data => {
		const image = new Image();
		image.src = 'data:image/png;base64,' + data;
		await image.decode();
		const canvas = document.createElement('canvas');
		canvas.width = 64;
		canvas.height = 36;
		const context = canvas.getContext('2d');
		context.imageSmoothingEnabled = false;
		context.drawImage(image, 0, 0, 64, 36);
		return new Set(new Uint32Array(context.getImageData(0, 0, 64, 36).data.buffer)).size;
	}, picture.toString('base64'));
}

async function check(name, url, out) {
	const args = name === 'chromium' ? ['--use-angle=swiftshader', '--enable-unsafe-swiftshader', '--ignore-gpu-blocklist'] : [];
	const browser = await playwright[name].launch({ args });
	const lines = [];
	try {
		const page = await browser.newPage({ viewport: { width: 1920, height: 1080 } });
		const started = Date.now();
		const loaded = new Promise((resolve, reject) => {
			setTimeout(() => reject(new Error(`no level in ${LEVEL_MS / 1000} s`)), LEVEL_MS).unref();
			page.on('console', message => {
				lines.push(message.text());
				if (message.text().includes('level loaded:')) resolve();
				if (/^page: /.test(message.text())) reject(new Error(message.text()));
			});
			page.on('pageerror', error => {
				lines.push('page: ' + error.stack);
				reject(error);
			});
		});
		// It may fail while the page still opens; the error is taken below.
		loaded.catch(() => {});
		await page.goto(url);
		await loaded;
		const seconds = (Date.now() - started) / 1000;
		await page.waitForTimeout(SETTLE_MS);
		const picture = await page.screenshot({ path: path.join(out, name + '.png') });
		await page.setViewportSize({ width: 1280, height: 720 });
		await page.waitForTimeout(1000);
		// The button that opens the dialog, in the scene's 1920 x 1080.
		await page.mouse.click(510 * 2 / 3, 40 * 2 / 3);
		await page.waitForTimeout(3000);
		await page.screenshot({ path: path.join(out, name + '_dialog.png') });
		const errors = lines.filter(line => BAD.some(bad => bad.test(line)));
		if (errors.length > 0) throw new Error(`${errors.length} error lines, the first: ${errors[0]}`);
		if (!lines.some(line => line.includes('ui/dialog.prefab.desc'))) throw new Error('a click on the button opened no dialog');
		const found = await colours(page, picture);
		if (found < 16) throw new Error(`the picture shows ${found} colours`);
		console.log(`${name} ${browser.version()}: the level loaded in ${seconds.toFixed(1)} s, ${found} colours`);
	} finally {
		fs.writeFileSync(path.join(out, name + '.log'), lines.join('\n') + '\n');
		await browser.close();
	}
}

(async () => {
	const [build, pageName, out, ...browsers] = process.argv.slice(2);
	if (browsers.length === 0) throw new Error('usage: check_page.js <build> <page.html> <output> <browser>...');
	fs.mkdirSync(out, { recursive: true });
	const server = await serve(path.resolve(build));
	const url = `http://127.0.0.1:${server.address().port}/${pageName}?${QUERY}`;
	let failures = 0;
	for (const name of browsers) {
		try {
			await check(name, url, out);
		} catch (error) {
			++failures;
			console.log(`::error title=${name}::${error.message.split('\n')[0]}`);
		}
	}
	server.close();
	process.exitCode = failures > 0 ? 1 : 0;
})();
