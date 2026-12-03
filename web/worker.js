// Web Worker that hosts the WebAssembly scanning engine, so parsing and scanning never block the page.
// It runs as a module worker (web/worker.js), or as a classic Blob worker in the static export, where
// scripts/export.mjs inlines engine/jscanner.mjs and engine-host.js in place of the import below.
//
// Messages in:  { type: 'init', wasm?, index? }               first message; the export passes the engine binary and
//                                                             JDK index, otherwise they are fetched from ./engine/
//               { id, type: 'request', method, url, body }   body: string or null
//               { id, type: 'upload', url, file }             file: File or Blob, streamed into engine memory
// Messages out: { id, type: 'progress', loaded, total }
//               { id, type: 'response', status, text }
//               { id, type: 'error', message }
import { Engine } from './engine-host.js';

let init = null;
let enginePromise = null;
let runtimePromise = null;

function createEngine(wasm) {
	if (!wasm) return Engine.create();
	return new Promise((resolve, reject) => {
		Engine.create({
			instantiateWasm(imports, receive) {
				WebAssembly.instantiate(wasm, imports).then(({ instance, module }) => receive(instance, module), reject);
				return {};
			},
		}).then(resolve, reject);
	});
}

async function loadIndex() {
	if (init.index) return init.index;
	const response = await fetch(new URL('engine/jdk-index.txt.gz', self.location.href));
	if (!response.ok) throw new Error(`HTTP ${response.status}`);
	return new Uint8Array(await response.arrayBuffer());
}

function start() {
	enginePromise = createEngine(init.wasm);
	// Loading the JDK class index takes a moment; only api/info is answered before it is ready (it reports the progress).
	runtimePromise = enginePromise.then(async (engine) => {
		try {
			engine.loadRuntime(await loadIndex());
		} catch (error) {
			console.error('JScanner: could not load the JDK class index; custom rules and subclass detection are limited.', error);
		}
		return engine;
	});
}

const isInfo = (method, url) => method === 'GET' && /^\/?api\/info(\?|$)/.test(url);

async function upload(engine, id, url, file) {
	const total = file.size;
	const pointer = engine.allocate(total);
	let loaded = 0;
	try {
		const reader = file.stream().getReader();
		let lastReport = 0;
		for (;;) {
			const { done, value } = await reader.read();
			if (done) break;
			if (loaded + value.length > total) throw new Error('The file changed while it was being read');
			engine.write(pointer, loaded, value);
			loaded += value.length;
			const now = performance.now();
			if (now - lastReport > 50) {
				lastReport = now;
				postMessage({ id, type: 'progress', loaded, total });
			}
		}
		if (loaded !== total) throw new Error('The file changed while it was being read');
	} catch (error) {
		if (pointer) engine.module._free(pointer);
		throw error;
	}
	postMessage({ id, type: 'progress', loaded: total, total });
	// The engine takes ownership of the buffer.
	return engine.request('POST', url, { pointer, length: total });
}

self.addEventListener('message', async (event) => {
	const message = event.data;
	if (message.type === 'init') {
		init = message;
		start();
		return;
	}
	const { id } = message;
	try {
		if (!init) throw new Error('The WebAssembly engine was not initialized');
		// Engine calls are synchronous, so requests never interleave; callbacks waiting on the same promise keep their order.
		const early = message.type === 'request' && isInfo(message.method, message.url);
		const engine = await (early ? enginePromise : runtimePromise);
		const { status, text } = message.type === 'upload'
			? await upload(engine, id, message.url, message.file)
			: engine.request(message.method, message.url, message.body ?? null);
		postMessage({ id, type: 'response', status, text });
	} catch (error) {
		if (error instanceof WebAssembly.RuntimeError) {
			// A trap leaves the engine's memory in an unknown state: start a fresh instance (archives are lost).
			console.error('JScanner: the WebAssembly engine crashed and was restarted', error);
			start();
			const text = JSON.stringify({ error: `The WebAssembly engine crashed (${error.message}) and was restarted; open the file again`, status: 500 });
			postMessage({ id, type: 'response', status: 500, text });
			return;
		}
		postMessage({ id, type: 'error', message: error?.message || String(error) });
	}
});
