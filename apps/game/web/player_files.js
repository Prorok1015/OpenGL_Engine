// The player's files in the storage of the browser (#2281): a library of Emscripten, called by player_files_web.cpp.
// One IndexedDB database a game, one record a file: its path and its bytes. A copy is a snapshot of the files, written
// in one transaction, so the storage holds either all of it or what it held before. Not IDBFS of Emscripten: that tells
// a changed file by the milliseconds of its time and reads it after the copy has begun.
addToLibrary({
	$playerFiles__deps: ['$FS'],
	$playerFiles: {
		store: 'files',
		limits: { open: 10000, copy: 30000 },
		db: null,
		// Why this run keeps nothing, for good. A storage that opens late is not taken: the game has started without the
		// saves in it and would write over them.
		off: '',
		kept: new Map(),
		// What this page last knew to be in the storage of each file it has had, null when it is not certain. Without Web Locks
		// (http) two tabs may play: a page writes and deletes only what it changed itself. Another record is one that was not
		// put back, or of another tab.
		seen: new Map(),
		copying: false,
		failed: false,

		inTime(promise, ms, what) {
			let timer;
			const late = new Promise((_, reject) => { timer = setTimeout(() => reject(new Error(what + ' took too long')), ms); });
			return Promise.race([promise, late]).finally(() => clearTimeout(timer));
		},

		async open() {
			let wanted = true;
			const opened = new Promise((resolve, reject) => {
				const request = indexedDB.open('snk-game:' + Module['gameId'], 1);
				request.onupgradeneeded = () => request.result.createObjectStore(playerFiles.store);
				request.onsuccess = () => {
					if (wanted) resolve(request.result);
					else request.result.close();
				};
				request.onerror = () => reject(request.error);
				request.onblocked = () => reject(new Error('another tab holds the storage'));
			});
			try {
				const db = await playerFiles.inTime(opened, playerFiles.limits.open, 'opening the storage');
				const forget = () => { if (playerFiles.db === db) playerFiles.db = null; };
				db.onclose = forget;
				db.onversionchange = () => {
					forget();
					db.close();
				};
				return db;
			} catch (error) {
				wanted = false;
				throw error;
			}
		},

		// The records that can be read; the others stay where they are.
		async read(db) {
			const store = db.transaction(playerFiles.store, 'readonly').objectStore(playerFiles.store);
			const result = request => new Promise((resolve, reject) => {
				request.onsuccess = () => resolve(request.result);
				request.onerror = event => {
					event.preventDefault();
					reject(request.error);
				};
			});
			const paths = await result(store.getAllKeys());
			const files = new Map();
			await Promise.all(paths.map(async path => {
				try {
					const bytes = await result(store.get(path));
					if (!(bytes instanceof Uint8Array)) throw new Error('it holds no bytes');
					files.set(path, bytes);
				} catch (error) {
					console.warn(`[save] '${path}' in the storage of the browser cannot be read and is left there: ${error}`);
				}
			}));
			return files;
		},

		async connect() {
			const db = await playerFiles.open();
			try {
				playerFiles.kept = await playerFiles.inTime(playerFiles.read(db), playerFiles.limits.copy, 'reading the storage');
			} catch (error) {
				db.close();
				throw error;
			}
			playerFiles.db = db;
		},

		async load() {
			if (Module['savesOff']) throw new Error(Module['savesOff']);
			await playerFiles.connect();
			for (const [path, bytes] of playerFiles.kept) {
				try {
					FS.mkdirTree(path.slice(0, path.lastIndexOf('/')));
					FS.writeFile(path, bytes);
					playerFiles.seen.set(path, bytes);
				} catch (error) {
					console.warn(`[save] '${path}' was not put back and is left in the storage of the browser: ${error}`);
				}
			}
		},

		snapshot(folders) {
			const files = new Map();
			const visit = folder => {
				for (const name of FS.readdir(folder)) {
					if (name === '.' || name === '..') continue;
					const path = folder + '/' + name;
					if (FS.isDir(FS.lstat(path).mode)) visit(path);
					else files.set(path, FS.readFile(path));
				}
			};
			folders.filter(folder => FS.analyzePath(folder).exists).forEach(visit);
			return files;
		},

		same(a, b) {
			return a && b && a.length === b.length && a.every((byte, i) => byte === b[i]);
		},

		// Only what lies in `folders` is written and deleted: the storage may hold files of another name of the project.
		async copy(folders) {
			const files = playerFiles.snapshot(folders);
			const ours = path => folders.some(folder => path.startsWith(folder + '/'));
			const changed = [...files].filter(([path, bytes]) => !playerFiles.kept.has(path)
				|| (!playerFiles.same(bytes, playerFiles.kept.get(path)) && !playerFiles.same(bytes, playerFiles.seen.get(path))));
			const missed = [...playerFiles.seen.keys()].filter(path => ours(path) && !files.has(path));
			const gone = missed.filter(path => playerFiles.kept.has(path));
			if (changed.length > 0 || gone.length > 0) {
				changed.forEach(([path]) => playerFiles.seen.set(path, null));
				// strict: complete comes after the bytes are on the disk, not in a cache of the system.
				const transaction = playerFiles.db.transaction(playerFiles.store, 'readwrite', { durability: 'strict' });
				const done = new Promise((resolve, reject) => {
					transaction.oncomplete = resolve;
					transaction.onabort = () => reject(transaction.error || new Error('the browser stopped the copy'));
				});
				const store = transaction.objectStore(playerFiles.store);
				changed.forEach(([path, bytes]) => store.put(bytes, path));
				gone.forEach(path => store.delete(path));
				await playerFiles.inTime(done, playerFiles.limits.copy, 'the copy');
			}
			gone.forEach(path => playerFiles.kept.delete(path));
			missed.forEach(path => playerFiles.seen.delete(path));
			changed.forEach(([path, bytes]) => playerFiles.kept.set(path, bytes));
			files.forEach((bytes, path) => playerFiles.seen.set(path, bytes));
		},

		// Nobody knows any more what the storage holds: the next copy opens it again and reads it.
		disconnect() {
			const db = playerFiles.db;
			playerFiles.db = null;
			db?.close();
		},

		async reconnect() {
			try {
				await playerFiles.connect();
				Module['onSaves']?.(true);
			} catch (error) {
				Module['onSaves']?.(false);
				throw error;
			}
		},

		async keep(folders) {
			if (playerFiles.off) throw new Error(playerFiles.off);
			if (!playerFiles.db) await playerFiles.reconnect();
			try {
				await playerFiles.copy(folders);
			} catch (error) {
				playerFiles.disconnect();
				// The browser closed the storage without a word.
				if (error.name !== 'InvalidStateError') throw error;
				await playerFiles.reconnect();
				await playerFiles.copy(folders);
			}
		},
	},

	snk_player_files_load__deps: ['$playerFiles', '$callUserCallback', '$withStackSave', '$stringToUTF8OnStack'],
	snk_player_files_load: done => {
		const answer = text => callUserCallback(() => withStackSave(() => {{{ makeDynCall('vp', 'done') }}}(stringToUTF8OnStack(text))));
		addEventListener('beforeunload', event => {
			if (!playerFiles.off && (playerFiles.copying || playerFiles.failed)) event.preventDefault();
		});
		playerFiles.load().then(() => answer(''), error => {
			playerFiles.off = 'the storage of the browser is not open: ' + error;
			Module['onSaves']?.(false);
			answer(playerFiles.off);
		});
	},

	snk_player_files_keep__deps: ['$playerFiles', '$callUserCallback', '$withStackSave', '$stringToUTF8OnStack', '$UTF8ToString'],
	snk_player_files_keep: (folders, done) => {
		const answer = text => callUserCallback(() => {
			playerFiles.copying = false;
			playerFiles.failed = text !== '';
			withStackSave(() => {{{ makeDynCall('vp', 'done') }}}(stringToUTF8OnStack(text)));
		});
		playerFiles.copying = true;
		// The browser may refuse it: the files are then kept all the same, until it needs the room.
		if (playerFiles.db && playerFiles.kept.size === 0) navigator.storage?.persist?.().catch(() => {});
		playerFiles.keep(UTF8ToString(folders).split('\n')).then(() => answer(''),
			error => answer('the browser did not keep the files: ' + (error.name === 'QuotaExceededError' ? 'no room left' : error)));
	},
});
