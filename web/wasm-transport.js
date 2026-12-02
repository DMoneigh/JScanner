// Serves the JScanner REST API inside the browser: requests from app.js are answered by the WebAssembly engine
// running in a Web Worker (web/worker.js) instead of a server. Must be loaded before app.js.
const STATUS_TEXT = {
	200: 'OK', 201: 'Created', 204: 'No Content', 400: 'Bad Request', 404: 'Not Found', 405: 'Method Not Allowed',
	409: 'Conflict', 413: 'Payload Too Large', 422: 'Unprocessable Content', 500: 'Internal Server Error', 503: 'Service Unavailable',
};

let worker = null;
let startupError = null;
try {
	worker = new Worker(new URL('./worker.js', import.meta.url), { type: 'module', name: 'jscanner-engine' });
} catch (error) {
	startupError = error;
}

const pending = new Map();
let nextId = 1;

function fail(error) {
	for (const { reject } of pending.values()) reject(error);
	pending.clear();
}

if (worker) {
	worker.addEventListener('message', (event) => {
		const message = event.data;
		const entry = pending.get(message.id);
		if (!entry) return;
		if (message.type === 'progress') {
			entry.onProgress?.(message.loaded, message.total);
			return;
		}
		pending.delete(message.id);
		if (message.type === 'response') entry.resolve({ status: message.status, text: message.text });
		else entry.reject(new Error(message.message));
	});
	worker.addEventListener('error', (event) => {
		event.preventDefault?.();
		startupError = new Error(event.message || 'The WebAssembly engine could not be started');
		fail(startupError);
	});
	worker.addEventListener('messageerror', () => fail(new Error('The WebAssembly engine sent an unreadable message')));
}

function call(message, onProgress) {
	if (startupError || !worker) {
		return Promise.reject(startupError || new Error('Web Workers are not supported by this browser'));
	}
	return new Promise((resolve, reject) => {
		const id = nextId++;
		pending.set(id, { resolve, reject, onProgress });
		worker.postMessage({ ...message, id });
	});
}

/** Converts an absolute or page-relative URL into the engine's "api/..." form (keeping the query string). */
function apiUrl(path) {
	const url = new URL(path, location.href);
	const base = new URL('.', location.href).pathname;
	const relative = url.pathname.startsWith(base) ? url.pathname.slice(base.length) : url.pathname.replace(/^\//, '');
	return relative + url.search;
}

globalThis.JScannerTransport = {
	engine: 'webassembly',

	/** A fetch() replacement for API calls. Resolves to a real Response. */
	async fetch(path, init = {}) {
		const method = (init.method || 'GET').toUpperCase();
		const body = init.body == null ? null : String(init.body);
		const { status, text } = await call({ type: 'request', method, url: apiUrl(path), body });
		const nullBody = status === 204 || status === 205 || status === 304;
		return new Response(nullBody ? null : text, {
			status,
			statusText: STATUS_TEXT[status] || '',
			headers: { 'Content-Type': 'application/json; charset=utf-8' },
		});
	},

	/** Loads a File into the engine (POST api/archives). onProgress(loaded, total) reports how much was read. */
	upload(path, file, onProgress) {
		return call({ type: 'upload', url: apiUrl(path), file }, onProgress);
	},
};
