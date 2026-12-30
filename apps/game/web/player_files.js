// The player's files in the storage of the browser (#2281): a library of Emscripten, called by player_files_web.cpp.
// One IndexedDB database a game, one record a file: its path and its bytes. A copy is a snapshot of the files, written
// in one transaction, so the storage holds either all of it or what it held before. Not IDBFS of Emscripten: that tells
// a changed file by the milliseconds of its time and reads it after the copy has begun.
addToLibrary({
	$playerFiles__deps: ['$FS'],
	$playerFiles: {
		store: 'files',
		db: null,
		problem: 'the storage of the browser is not open',
		kept: new Map(),
		copying: false,

		open(name) {
			return new Promise((resolve, reject) => {
				const request = indexedDB.open(name, 1);
				request.onupgradeneeded = () => request.result.createObjectStore(playerFiles.store);
				request.onsuccess = () => resolve(request.result);
				request.onerror = () => reject(request.error);
				request.onblocked = () => reject(new Error('another tab holds the storage'));
			});
		},

		async load(name) {
			playerFiles.db = await playerFiles.open(name);
			const store = playerFiles.db.transaction(playerFiles.store, 'readonly').objectStore(playerFiles.store);
			const all = request => new Promise((resolve, reject) => {
				request.onsuccess = () => resolve(request.result);
				request.onerror = () => reject(request.error);
			});
			const [paths, files] = await Promise.all([all(store.getAllKeys()), all(store.getAll())]);
			paths.forEach((path, i) => {
				FS.mkdirTree(path.slice(0, path.lastIndexOf('/')));
				FS.writeFile(path, files[i]);
				playerFiles.kept.set(path, files[i]);
			});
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

		keep(folders) {
			return new Promise((resolve, reject) => {
				if (!playerFiles.db) throw new Error(playerFiles.problem);
				const files = playerFiles.snapshot(folders);
				const changed = [...files].filter(([path, bytes]) => !playerFiles.same(bytes, playerFiles.kept.get(path)));
				const gone = [...playerFiles.kept.keys()].filter(path => !files.has(path));
				if (changed.length === 0 && gone.length === 0) {
					resolve();
					return;
				}
				// strict: complete comes after the bytes are on the disk, not in a cache of the system.
				const transaction = playerFiles.db.transaction(playerFiles.store, 'readwrite', { durability: 'strict' });
				transaction.oncomplete = () => {
					playerFiles.kept = files;
					resolve();
				};
				transaction.onabort = () => reject(transaction.error || new Error('the browser stopped the copy'));
				const store = transaction.objectStore(playerFiles.store);
				changed.forEach(([path, bytes]) => store.put(bytes, path));
				gone.forEach(path => store.delete(path));
			});
		},
	},

	snk_player_files_load__deps: ['$playerFiles', '$callUserCallback', '$withStackSave', '$stringToUTF8OnStack'],
	snk_player_files_load: done => {
		const answer = text => callUserCallback(() => withStackSave(() => {{{ makeDynCall('vp', 'done') }}}(stringToUTF8OnStack(text))));
		addEventListener('beforeunload', event => {
			if (playerFiles.copying) event.preventDefault();
		});
		playerFiles.load('snk-game:' + (Module['gameName'] || 'game')).then(() => answer(''), error => {
			playerFiles.db = null;
			playerFiles.problem = 'the storage of the browser is not open: ' + error;
			Module['onSavesUnavailable']?.(String(error));
			answer(playerFiles.problem);
		});
	},

	snk_player_files_keep__deps: ['$playerFiles', '$callUserCallback', '$withStackSave', '$stringToUTF8OnStack', '$UTF8ToString'],
	snk_player_files_keep: (folders, done) => {
		const answer = text => callUserCallback(() => {
			playerFiles.copying = false;
			withStackSave(() => {{{ makeDynCall('vp', 'done') }}}(stringToUTF8OnStack(text)));
		});
		playerFiles.copying = true;
		// The browser may refuse it: the files are then kept all the same, until it needs the room.
		if (playerFiles.db && playerFiles.kept.size === 0) navigator.storage?.persist?.().catch(() => {});
		playerFiles.keep(UTF8ToString(folders).split('\n')).then(() => answer(''),
			error => answer('the browser did not keep the files: ' + (error.name === 'QuotaExceededError' ? 'no room left' : error)));
	},
});
