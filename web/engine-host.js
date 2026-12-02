// A thin wrapper around the Emscripten module (web/engine/jscanner.mjs). Used by the Web Worker and by the tests.
import createJScanner from './engine/jscanner.mjs';

const encoder = new TextEncoder();

export class Engine {
	/** Instantiates the WebAssembly module. */
	static async create(options = {}) {
		return new Engine(await createJScanner(options));
	}

	constructor(module) {
		this.module = module;
	}

	/** Copies bytes into a new engine-owned buffer. Returns the pointer (0 for an empty buffer). */
	allocate(size) {
		if (size === 0) return 0;
		const pointer = this.module._malloc(size);
		if (!pointer) throw new Error('The browser ran out of WebAssembly memory');
		return pointer;
	}

	/** Writes a chunk into a buffer from allocate(). */
	write(pointer, offset, chunk) {
		this.module.HEAPU8.set(chunk, pointer + offset);
	}

	/** Loads the gzip-compressed JDK class index. Throws on failure. */
	loadRuntime(bytes) {
		const pointer = this.allocate(bytes.length);
		this.write(pointer, 0, bytes);
		const error = this.module._jsc_load_runtime(pointer, bytes.length);
		if (error) {
			const message = this.module.UTF8ToString(error);
			this.module._free(error);
			throw new Error(message);
		}
	}

	/**
	 * Performs an API request. body is null, a string, a Uint8Array or { pointer, length } from allocate()/write()
	 * (the engine takes ownership of the buffer). Returns { status, text }.
	 */
	request(method, url, body = null, fileName = null) {
		const module = this.module;
		let pointer = 0;
		let length = 0;
		if (body && typeof body === 'object' && 'pointer' in body) {
			({ pointer, length } = body);
		} else if (body != null) {
			const bytes = typeof body === 'string' ? encoder.encode(body) : body;
			length = bytes.length;
			pointer = this.allocate(length);
			if (length) this.write(pointer, 0, bytes);
		}
		const methodPointer = module.stringToNewUTF8(method);
		const urlPointer = module.stringToNewUTF8(url);
		const namePointer = fileName ? module.stringToNewUTF8(fileName) : 0;
		let result = 0;
		try {
			result = module._jsc_request(methodPointer, urlPointer, pointer, length, namePointer);
		} finally {
			module._free(methodPointer);
			module._free(urlPointer);
			if (namePointer) module._free(namePointer);
		}
		if (!result) throw new Error('The browser ran out of WebAssembly memory');
		const response = module.UTF8ToString(result);
		module._free(result);
		return { status: Number(response.slice(0, 3)), text: response.slice(3) };
	}
}
