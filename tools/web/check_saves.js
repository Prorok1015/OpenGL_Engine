// The saves of the sandbox's page in one browser, for check_page.js: the level save_check writes a number into a slot of
// gs::saves with each Space and logs what became of it. Each case has a context of its own, that is an empty storage.
const LEVEL = '?game/start_level=levels/save_check.desc';
const LOAD_MS = 60000;
const FOLDER = '/home/web_user/.local/share/';

async function play(context, url, { init, find = 'save_check: loaded' } = {}) {
	const page = await context.newPage();
	page.lines = [];
	page.on('console', message => page.lines.push(message.text()));
	if (init) await page.addInitScript(init);
	await page.goto(url + LEVEL);
	if (find) await said(page, find);
	return page;
}

async function said(page, text, ms = LOAD_MS) {
	for (const end = Date.now() + ms; Date.now() < end; await page.waitForTimeout(50)) {
		if (page.lines.some(line => line.includes(text))) return;
	}
	throw new Error(`nothing said '${text}'; the last lines: ${page.lines.slice(-3).join(' | ')}`);
}

async function press(page) {
	await page.mouse.click(300, 300);
	await page.keyboard.down('Space');
	await page.waitForTimeout(400);
	await page.keyboard.up('Space');
}

async function save(page, number) {
	await press(page);
	await said(page, `save_check: saved ${number}`);
}

const expect = (truth, text) => { if (!truth) throw new Error(text); };
const asks = page => page.evaluate(() => !dispatchEvent(new Event('beforeunload', { cancelable: true })));
const warned = page => page.locator('#note').isVisible();
const paths = page => page.evaluate(() => new Promise(resolve => {
	const request = playerFiles.db.transaction('files').objectStore('files').getAllKeys();
	request.onsuccess = () => resolve(request.result);
}));
const sizeOf = (page, path) => page.evaluate(path => new Promise(resolve => {
	const request = playerFiles.db.transaction('files').objectStore('files').get(path);
	request.onsuccess = () => resolve(request.result?.length);
}), path);
const put = (page, path, value) => page.evaluate(([path, value]) => new Promise(resolve => {
	const transaction = playerFiles.db.transaction('files', 'readwrite');
	transaction.objectStore('files').put(value ?? new Uint8Array([1, 2, 3]), path);
	transaction.oncomplete = resolve;
}), [path, value]);

const CASES = {
	async 'a save outlives a reload'(context, url) {
		const page = await play(context, url);
		await said(page, 'save_check: loaded 0');
		await save(page, 1);
		expect(!await asks(page), 'the page asks before it closes though all is kept');
		page.lines = [];
		await page.reload();
		await said(page, 'save_check: loaded 1');
	},

	async 'a second tab waits for the first'(context, url) {
		const first = await play(context, url);
		await save(first, 1);
		const second = await play(context, url, { find: '' });
		const again = second.locator('#state button');
		await again.waitFor({ timeout: 10000 });
		await first.close();
		await again.click();
		await said(second, 'save_check: loaded 1');
	},

	async 'files of another project stay'(context, url) {
		const page = await play(context, url);
		await put(page, FOLDER + 'Old name/saves/a.sav');
		await page.reload();
		page.lines = [];
		await said(page, 'save_check: loaded');
		await save(page, 1);
		expect((await paths(page)).includes(FOLDER + 'Old name/saves/a.sav'), 'a save of another project was deleted');
	},

	async 'a record that cannot be read stays, the others load'(context, url) {
		const page = await play(context, url);
		await save(page, 1);
		await put(page, FOLDER + 'Sandbox/saves/bad.sav', { no: 'bytes' });
		page.lines = [];
		await page.reload();
		await said(page, 'save_check: loaded 1');
		await said(page, 'bad.sav');
		await save(page, 2);
		expect((await paths(page)).includes(FOLDER + 'Sandbox/saves/bad.sav'), 'the record was deleted');
	},

	async 'a record that was not put back outlives a storage opened again'(context, url) {
		const page = await play(context, url);
		await save(page, 1);
		// A folder cannot be made where a file is.
		const lost = FOLDER + 'Sandbox/saves/save_check.sav/lost.sav';
		await put(page, lost);
		page.lines = [];
		await page.reload();
		await said(page, 'save_check: loaded 1');
		await said(page, 'was not put back');
		const other = FOLDER + 'Sandbox/saves/of_another_tab.sav';
		await put(page, other);
		await save(page, 2);
		await page.evaluate(() => playerFiles.db.close());
		await save(page, 3);
		const kept = await paths(page);
		expect(kept.includes(lost), 'the record that was not put back was deleted');
		expect(kept.includes(other), 'the record of another tab was deleted');
	},

	async 'a slot another tab wrote stays when the storage is opened again'(context, url) {
		const page = await play(context, url);
		const slot = FOLDER + 'Sandbox/saves/slot.sav';
		await put(page, slot);
		page.lines = [];
		await page.reload();
		await said(page, 'save_check: loaded');
		await put(page, slot, new Uint8Array([9, 9]));
		await page.evaluate(() => playerFiles.db.close());
		await save(page, 1);
		expect((await sizeOf(page, slot)) === 2, 'the page wrote its old slot over that of the other tab');
		await page.evaluate(path => FS.writeFile(path, new Uint8Array(5)), slot);
		await save(page, 2);
		expect((await sizeOf(page, slot)) === 5, 'the slot the page itself wrote was not kept');
	},

	async 'a file the game deletes goes from the storage'(context, url) {
		const page = await play(context, url);
		const file = FOLDER + 'Sandbox/saves/old.sav';
		await put(page, file);
		page.lines = [];
		await page.reload();
		await said(page, 'save_check: loaded');
		await page.evaluate(path => FS.unlink(path), file);
		await save(page, 1);
		expect(!(await paths(page)).includes(file), 'the storage still has it');
	},

	async 'without the lock the game runs without saves'(context, url) {
		const page = await play(context, url, { init: () => {
			LockManager.prototype.request = () => Promise.reject(new DOMException('denied', 'SecurityError'));
		} });
		expect(await warned(page), 'the player is not told');
		await press(page);
		await said(page, 'save_check: 1 is not saved');
		expect(!await asks(page), 'the page asks before it closes though nothing can be kept');
	},

	async 'a storage that does not open in time is not taken'(context, url) {
		const page = await play(context, url, { init: () => {
			const open = IDBFactory.prototype.open;
			IDBFactory.prototype.open = function (...args) {
				const late = {};
				setTimeout(() => {
					const request = open.apply(this, args);
					request.onupgradeneeded = () => { late.result = request.result; late.onupgradeneeded(); };
					request.onsuccess = () => { late.result = request.result; late.onsuccess(); };
				}, 11000);
				return late;
			};
		} });
		expect(await warned(page), 'the player is not told');
		await page.waitForTimeout(3000);
		expect(await page.evaluate(() => playerFiles.db === null), 'the late storage was taken');
	},

	async 'a storage the browser closed is opened again'(context, url) {
		const page = await play(context, url);
		await save(page, 1);
		await page.evaluate(() => playerFiles.db.close());
		await save(page, 2);
		await page.evaluate(() => {
			window.open_storage = IDBFactory.prototype.open;
			IDBFactory.prototype.open = () => { throw new Error('gone'); };
			playerFiles.db.close();
		});
		await press(page);
		await said(page, 'save_check: 3 is not saved');
		expect(await warned(page), 'the player is not told');
		expect(await asks(page), 'the page closes without a question though the last copy failed');
		await page.evaluate(() => { IDBFactory.prototype.open = window.open_storage; });
		await save(page, 4);
		expect(!await warned(page), 'the player is still told that saves do not work');
		expect(!await asks(page), 'the page still asks before it closes');
	},

	async 'a copy that hangs is an error'(context, url) {
		const page = await play(context, url);
		await page.evaluate(() => {
			playerFiles.limits.copy = 700;
			window.transact = IDBDatabase.prototype.transaction;
			IDBDatabase.prototype.transaction = () => ({ objectStore: () => ({ put() {}, delete() {} }) });
		});
		await press(page);
		await said(page, 'save_check: 1 is not saved');
		await page.evaluate(() => { IDBDatabase.prototype.transaction = window.transact; });
		await save(page, 2);
	},
};

module.exports = async function checkSaves(browser, url) {
	const run = async ([name, body]) => {
		const context = await browser.newContext();
		try {
			await body(context, url);
		} catch (error) {
			throw new Error(`${name}: ${error.message}`);
		} finally {
			await context.close();
		}
	};
	// Some wait for a time limit: two at a time.
	const waiting = Object.entries(CASES);
	const lane = async () => {
		while (waiting.length > 0) await run(waiting.shift());
	};
	await Promise.all([lane(), lane()]);
	return Object.keys(CASES).length;
};
