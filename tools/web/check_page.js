// check_page.js <folder of the build> <page.html> <output folder> <browser>...
// Opens the sandbox's page in each browser (chromium, firefox, webkit of Playwright), waits for its UI scene, takes a
// picture, makes the page smaller and clicks a button. Then changes a setting with a key, reloads the page and finds it
// again; a second tab must not start the game. Fails on an error of the engine or of WebGL, on a page that does not load
// its level, on a picture without the texts and the pictures of the scene and on a click without an answer. The pictures
// and the consoles stay in the output folder.
const fs = require('fs');
const http = require('http');
const path = require('path');
const playwright = require('playwright');

const LEVEL_MS = 90000;
const SETTLE_MS = 5000;
const level = name => `?game/start_level=levels/${name}.desc`;
const SETTINGS = '/home/web_user/.local/share/Sandbox/settings/user_settings.json';
const TYPES = { '.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm' };
const BAD = [/\[(error|critical)\]/, /GL_INVALID/, /WebGL: INVALID/, /WebGL warning/, /WebGL2 has no/, /Error (compiling|Linking)/, /is not loaded/,
	/^page: /];
// Parts of the UI scene at 1920 x 1080, and how many pixels of them must be bright or differ from the most frequent one.
const PARTS = [
	{ name: 'the title', box: [24, 24, 246, 36], bright: 600 },
	{ name: 'the text of the panel', box: [1524, 400, 346, 136], bright: 1500 },
	{ name: 'the picture of the first card', box: [60, 116, 152, 128], other: 5000 },
	{ name: 'the picture of the sixth card', box: [1140, 116, 152, 128], other: 5000 },
];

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

const settings = page => page.evaluate(file => FS.analyzePath(file).exists ? FS.readFile(file, { encoding: 'utf8' }) : '', SETTINGS);

// `browser` must have no other page of the game open: only one may run.
async function checkSaves(browser, url) {
	const context = await browser.newContext();
	const started = page => page.waitForEvent('console', { predicate: message => message.text().includes('level loaded:'), timeout: LEVEL_MS });
	const page = await context.newPage();
	await Promise.all([started(page), page.goto(url + level('sound_desk'))]);
	await page.mouse.click(300, 300);
	// "Music quieter": the sandbox writes it into the player's settings.
	await page.keyboard.down('ArrowDown');
	await page.waitForTimeout(500);
	await page.keyboard.up('ArrowDown');
	await page.waitForTimeout(3000);
	const written = await settings(page);
	if (!written.includes('game/audio/music')) throw new Error('a key changed no setting');
	await Promise.all([started(page), page.reload()]);
	if (await settings(page) !== written) throw new Error('the settings did not outlive a reload');
	const second = await context.newPage();
	await second.goto(url + level('sound_desk'));
	await second.locator('#state button').waitFor({ timeout: 10000 });
	await page.close();
	await Promise.all([started(second), second.locator('#state button').click()]);
	if (await settings(second) !== written) throw new Error('the second tab lost the settings');
	await context.close();
}

// What is missing in the picture of the scene; empty when nothing is.
async function missing(page, picture) {
	return page.evaluate(async ({ data, parts }) => {
		const image = new Image();
		image.src = 'data:image/png;base64,' + data;
		await image.decode();
		const canvas = document.createElement('canvas');
		canvas.width = image.width;
		canvas.height = image.height;
		const context = canvas.getContext('2d');
		context.drawImage(image, 0, 0);
		return parts.filter(({ box, bright = 0, other = 0 }) => {
			const pixels = context.getImageData(...box).data;
			const counts = new Map();
			let lit = 0;
			for (let i = 0; i < pixels.length; i += 4) {
				if (Math.min(pixels[i], pixels[i + 1], pixels[i + 2]) > 160) ++lit;
				const colour = (pixels[i] >> 4) << 8 | (pixels[i + 1] >> 4) << 4 | pixels[i + 2] >> 4;
				counts.set(colour, (counts.get(colour) ?? 0) + 1);
			}
			return lit < bright || pixels.length / 4 - Math.max(...counts.values()) < other;
		}).map(part => part.name);
	}, { data: picture.toString('base64'), parts: PARTS });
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
		await page.goto(url + level('ui_scene'));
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
		const absent = await missing(page, picture);
		if (absent.length > 0) throw new Error(`the picture lacks ${absent.join(', ')}`);
		await page.close();
		await checkSaves(browser, url);
		console.log(`${name} ${browser.version()}: the level loaded in ${seconds.toFixed(1)} s, the settings outlive a reload`);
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
	const url = `http://localhost:${server.address().port}/${pageName}`;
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
