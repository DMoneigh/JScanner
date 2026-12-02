// Module Web Worker that hosts the WebAssembly scanning engine, so parsing and scanning never block the page.
// Messages in:  { id, type: 'request', method, url, body }   body: string or null
//               { id, type: 'upload', url, file }             file: File or Blob, streamed into engine memory
// Messages out: { id, type: 'progress', loaded, total }
//               { id, type: 'response', status, text }
//               { id, type: 'error', message }
import { Engine } from './engine-host.js';

let enginePromise;
let runtimePromise;

function start() {
	enginePromise = Engine.create();
	// Loading the JDK class index takes a moment; only api/info is answered before it is ready (it reports the progress).
	runtimePromise = enginePromise.then(async (engine) => {
		try {
			const response = await fetch(new URL('./engine/jdk-index.txt.gz', import.meta.url));
			if (!response.ok) throw new Error(`HTTP ${response.status}`);
			engine.loadRuntime(new Uint8Array(await response.arrayBuffer()));
		} catch (error) {
			console.error('JScanner: could not load the JDK class index; custom rules and subclass detection are limited.', error);
		}
		return engine;
	});
}

start();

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
	const { id } = message;
	try {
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
