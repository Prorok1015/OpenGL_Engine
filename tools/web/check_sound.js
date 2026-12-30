// The sound of the sandbox's page in one browser, for check_page.js: the level sound_check plays a tune and a loop. It is
// silent until the player clicks or presses a key, then the blocks of the engine follow each other without a hole, but
// for frames longer than what is made ahead: a busy machine of the CI has those.
const LEVEL = '?game/start_level=levels/sound_check.desc';
const LOAD_MS = 60000;
const LISTEN_MS = 3000;
// Of the 80 ms made ahead 10 may be gone when a frame begins.
const LATE_FRAME_MS = 70;

const expect = (truth, text) => { if (!truth) throw new Error(text); };

// Said by the page itself: a script of Playwright counts as a click, so nothing may be asked before the player's.
const REPORT = () => {
	let last;
	setInterval(() => {
		const state = window.Module?.pageSound?.context.state;
		if (state && state !== last) console.log(`sound: ${last = state}`);
	}, 50);
};

async function said(page, text, ms, otherwise) {
	for (const end = Date.now() + ms; Date.now() < end; await page.waitForTimeout(50)) {
		if (page.lines.includes(text)) return;
	}
	throw new Error(otherwise);
}

async function open(context, url) {
	const page = await context.newPage();
	page.lines = [];
	page.on('console', message => page.lines.push(message.text()));
	await page.addInitScript(REPORT);
	// Small: a software renderer draws it in time.
	await page.setViewportSize({ width: 480, height: 270 });
	await page.goto(url + LEVEL);
	await said(page, 'sound: suspended', LOAD_MS, 'the game opened no silent sound');
	return page;
}

// The loudest sample of LISTEN_MS, and the places where a block did not start at the end of the one before it.
const listen = page => page.evaluate(async ([ms, lateMs]) => {
	const { context, out } = Module.pageSound;
	const analyser = context.createAnalyser();
	out.connect(analyser);
	const heard = { peak: 0, blocks: 0, holes: 0, lateFrames: 0, seconds: context.currentTime };
	const create = context.createBufferSource;
	let end = 0;
	context.createBufferSource = () => {
		const source = create.call(context);
		const start = source.start;
		source.start = at => {
			++heard.blocks;
			if (end !== 0 && Math.abs(at - end) * context.sampleRate > 0.01) ++heard.holes;
			end = at + source.buffer.duration;
			start.call(source, at);
		};
		return source;
	};
	const samples = new Float32Array(analyser.fftSize);
	let before = performance.now();
	for (const stop = before + ms; performance.now() < stop; await new Promise(requestAnimationFrame)) {
		const now = performance.now();
		if (now - before > lateMs) ++heard.lateFrames;
		before = now;
		analyser.getFloatTimeDomainData(samples);
		heard.peak = samples.reduce((most, sample) => Math.max(most, Math.abs(sample)), heard.peak);
	}
	delete context.createBufferSource;
	heard.seconds = context.currentTime - heard.seconds;
	return heard;
}, [LISTEN_MS, LATE_FRAME_MS]);

async function heardAfter(context, url, act) {
	const page = await open(context, url);
	await page.waitForTimeout(1000);
	expect(!page.lines.includes('sound: running'), 'the page sounds before the player did anything');
	await act(page);
	await said(page, 'sound: running', 5000, 'the page does not sound');
	const heard = await listen(page);
	expect(heard.seconds > 0.8 * LISTEN_MS / 1000, `the clock of the sound went ${heard.seconds.toFixed(2)} s in ${LISTEN_MS} ms`);
	expect(heard.blocks > 10 && heard.peak > 0.005, `nothing is heard: ${JSON.stringify(heard)}`);
	expect(heard.holes <= heard.lateFrames, `the sound has holes: ${JSON.stringify(heard)}`);
}

const CASES = {
	'a click': page => page.mouse.click(100, 100),
	'a key': page => page.keyboard.press('KeyA', { delay: 50 }),
};

module.exports = async (browser, url) => {
	for (const [name, act] of Object.entries(CASES)) {
		const context = await browser.newContext();
		try {
			await heardAfter(context, url, act);
		} catch (error) {
			throw new Error(`sound after ${name}: ${error.message}`);
		} finally {
			await context.close();
		}
	}
	return Object.keys(CASES).length;
};
