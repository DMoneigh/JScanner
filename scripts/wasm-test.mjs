#!/usr/bin/env node
// Parity test: runs the same API requests against the Java server (target/jscanner.jar) and the WebAssembly engine
// and compares the JSON responses.
//
//   npm run test:wasm                       samples, target/jscanner.jar and the Maven libraries in .tools
//   node scripts/wasm-test.mjs file.jar…    specific files
//   node scripts/wasm-test.mjs --methods=N  method listings per archive (default 400)

import { spawn, spawnSync } from 'node:child_process';
import { existsSync, readdirSync, readFileSync, statSync } from 'node:fs';
import { createServer } from 'node:net';
import { basename, dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { Engine } from '../web/engine-host.js';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const TOOLS = join(ROOT, '.tools');
const IS_WIN = process.platform === 'win32';
const options = process.argv.slice(2).filter((arg) => arg.startsWith('--'));
const files = process.argv.slice(2).filter((arg) => !arg.startsWith('--'));
const option = (name, fallback) => {
	const found = options.find((arg) => arg.startsWith(`--${name}=`));
	return found ? found.slice(name.length + 3) : fallback;
};
const METHODS_PER_ARCHIVE = Number(option('methods', 400));
const VOLATILE = new Set(['id', 'loadedAt', 'loadMillis', 'durationMs']);

let failures = 0;
let checks = 0;

function javaFeature(java) {
	const out = spawnSync(java, ['-version'], { encoding: 'utf8' });
	const match = `${out.stderr ?? ''}${out.stdout ?? ''}`.match(/version "(\d+)/);
	return match ? Number(match[1]) : 0;
}

function findJava() {
	const homes = [process.env.JSCANNER_JAVA_HOME, process.env.JAVA_HOME];
	if (existsSync(TOOLS)) for (const name of readdirSync(TOOLS).filter((entry) => entry.startsWith('jdk'))) homes.push(join(TOOLS, name));
	const candidates = homes.filter(Boolean).map((home) => join(home, 'bin', IS_WIN ? 'java.exe' : 'java')).filter(existsSync);
	return [...candidates, 'java'].find((java) => javaFeature(java) >= 25);
}

function freePort() {
	return new Promise((resolvePromise, reject) => {
		const server = createServer();
		server.listen(0, '127.0.0.1', () => {
			const { port } = server.address();
			server.close(() => resolvePromise(port));
		});
		server.on('error', reject);
	});
}

function strip(value) {
	if (Array.isArray(value)) return value.map(strip);
	if (value && typeof value === 'object') {
		const out = {};
		for (const [key, item] of Object.entries(value)) if (!VOLATILE.has(key)) out[key] = strip(item);
		return out;
	}
	return value;
}

function difference(a, b, path = '$', unordered = false) {
	if (Array.isArray(a) && Array.isArray(b)) {
		for (let i = 0; i < Math.min(a.length, b.length); i++) {
			const found = difference(a[i], b[i], `${path}[${i}]`, unordered);
			if (found) return found;
		}
		return a.length === b.length ? null : `${path}.length: java ${a.length} vs wasm ${b.length}`;
	}
	if (a && b && typeof a === 'object' && typeof b === 'object') {
		const keysA = Object.keys(a);
		const keysB = Object.keys(b);
		// Map.of(...) in the Java server has no defined iteration order.
		if (unordered) {
			keysA.sort();
			keysB.sort();
		}
		if (keysA.join('\u0000') !== keysB.join('\u0000')) return `${path} keys: java [${keysA}] vs wasm [${keysB}]`;
		for (const key of keysA) {
			const found = difference(a[key], b[key], `${path}.${key}`, unordered);
			if (found) return found;
		}
		return null;
	}
	if (a === b) return null;
	const show = (value) => {
		const text = JSON.stringify(value);
		return text && text.length > 400 ? `${text.slice(0, 400)}…` : text;
	};
	if (typeof a === 'string' && typeof b === 'string') {
		let i = 0;
		while (i < a.length && a[i] === b[i]) i++;
		const from = Math.max(0, i - 200);
		return `${path} differs at ${i}:\n  java: ${show(a.slice(from, i + 200))}\n  wasm: ${show(b.slice(from, i + 200))}`;
	}
	return `${path}: java ${show(a)} vs wasm ${show(b)}`;
}

function compare(label, java, wasm) {
	checks++;
	const found = java.status !== wasm.status ? `status: java ${java.status} vs wasm ${wasm.status} (${java.text.slice(0, 300)} | ${wasm.text.slice(0, 300)})` : null;
	let message = found;
	if (!message && java.text !== wasm.text) {
		const parse = (text) => {
			try {
				return text ? JSON.parse(text) : null;
			} catch {
				return text;
			}
		};
		message = difference(strip(parse(java.text)), strip(parse(wasm.text)), '$', label.startsWith('text '));
	}
	if (!message) return true;
	failures++;
	console.log(`  ✗ ${label}: ${message}`);
	return false;
}

async function javaRequest(base, method, url, body = null, headers = {}) {
	const response = await fetch(`${base}/${url}`, { method, body, headers: { Accept: 'application/json', ...headers } });
	return { status: response.status, text: await response.text() };
}

function corpus() {
	if (files.length) return files.map((file) => resolve(file));
	const list = [];
	const sample = join(ROOT, 'target', 'sample');
	if (existsSync(sample)) for (const name of readdirSync(sample)) if (statSync(join(sample, name)).isFile()) list.push(join(sample, name));
	list.push(join(ROOT, 'target', 'jscanner.jar'));
	const maven = existsSync(TOOLS) ? readdirSync(TOOLS).find((name) => name.startsWith('apache-maven')) : null;
	if (maven) for (const name of readdirSync(join(TOOLS, maven, 'lib'))) if (name.endsWith('.jar')) list.push(join(TOOLS, maven, 'lib', name));
	return list.filter(existsSync);
}

const java = findJava();
if (!java) throw new Error('A JDK 25 or newer is required for the parity test');
const jar = join(ROOT, 'target', 'jscanner.jar');
if (!existsSync(jar)) throw new Error('Build target/jscanner.jar first (npm run build)');
const port = await freePort();
const base = `http://127.0.0.1:${port}`;
// Without -XX:-OmitStackTraceInFastThrow, hot JIT-compiled code throws implicit exceptions without a message.
const server = spawn(java, ['-XX:-OmitStackTraceInFastThrow', '-jar', jar, '--serve', '--port', String(port), '--host', '127.0.0.1'], { stdio: 'ignore' });
process.on('exit', () => server.kill());

try {
	const engine = await Engine.create();
	engine.loadRuntime(readFileSync(join(ROOT, 'web', 'engine', 'jdk-index.txt.gz')));
	const wasm = (method, url, body = null, fileName = null) => engine.request(method, url, body, fileName);

	let ready = false;
	for (let attempt = 0; attempt < 240 && !ready; attempt++) {
		try {
			ready = JSON.parse((await javaRequest(base, 'GET', 'api/info')).text).runtimeIndex.ready;
		} catch {
			// The server is starting.
		}
		if (!ready) await new Promise((resolvePromise) => setTimeout(resolvePromise, 500));
	}
	if (!ready) throw new Error('The Java server did not start');

	const both = async (label, method, url, body = null) => {
		const javaBody = typeof body === 'string' ? body : body ? Buffer.from(body) : null;
		return compare(label, await javaRequest(base, method, url, javaBody), wasm(method, url, body));
	};

	console.log('API');
	await both('profiles', 'GET', 'api/profiles');
	for (const query of ['Runtime', 'java.net.Socket', 'socket', 'ClassLoader', 'lookup', 'x', '', 'Map$Entry', 'ü'])
		await both(`runtime classes ${query}`, 'GET', `api/runtime/classes?q=${encodeURIComponent(query)}&limit=50`);
	for (const name of ['java.lang.Runtime', 'java/lang/ProcessBuilder', 'java.util.Map$Entry', 'nope.Nope', 'java.lang.Object'])
		await both(`runtime class ${name}`, 'GET', `api/runtime/class?name=${encodeURIComponent(name)}`);
	for (const [method, url, body] of [
		['GET', 'api/'], ['GET', 'api/nope'], ['GET', 'api//'], ['POST', 'api/info'], ['GET', 'api/runtime/nope'],
		['GET', 'api/runtime/classes?limit=abc&q=x'], ['GET', 'api/runtime/classes?limit=%2B7&q=a+b%20c'], ['GET', 'api/runtime/classes?q=list&q=map'],
		['GET', 'api/runtime/class'], ['DELETE', 'api/archives/nope'], ['GET', 'api/archives/nope'], ['GET', 'api/archives/nope/classes'],
		['PUT', 'api/archives'], ['POST', 'api/archives', ''], ['POST', 'api/archives?name=x.jar', 'not a zip'],
		['POST', 'api/archives?name=empty.zip', new Uint8Array([0x50, 0x4b, 5, 6, ...new Array(18).fill(0)])],
		['POST', 'api/archives?name=bad.class', new Uint8Array([0xca, 0xfe, 0xba, 0xbe, 0, 0, 0, 52, 1, 2, 3])],
	])
		await both(`${method} ${url}`, method, url, body);

	for (const file of corpus()) {
		const bytes = readFileSync(file);
		const name = basename(file);
		const url = `api/archives?name=${encodeURIComponent(name)}`;
		const javaUpload = await javaRequest(base, 'POST', url, bytes, { 'Content-Type': 'application/octet-stream' });
		const wasmUpload = wasm('POST', url, bytes);
		const before = failures;
		console.log(`${name} (${bytes.length} bytes)`);
		if (!compare('summary', javaUpload, wasmUpload) || javaUpload.status !== 201) {
			if (javaUpload.status !== 201) console.log(`  upload status ${javaUpload.status}`);
			continue;
		}
		const javaId = JSON.parse(javaUpload.text).id;
		const wasmId = JSON.parse(wasmUpload.text).id;
		const pair = async (label, method, path, body = null) => {
			const javaResponse = await javaRequest(base, method, `api/archives/${javaId}${path}`, body);
			const wasmResponse = wasm(method, `api/archives/${wasmId}${path}`, body);
			compare(label, javaResponse, wasmResponse);
			return wasmResponse;
		};
		const scan = await pair('scan (all profiles)', 'POST', '/scan', '');
		await pair('scan (custom)', 'POST', '/scan', JSON.stringify({
			profiles: ['network', 'PROCESS-EXECUTION '],
			rules: [{ owner: 'java.lang.Object', methods: ['toString', 'hashCode'] }, { owner: 'java/util/Map', methods: [] },
				{ owner: 'java.io.InputStream' }, { owner: ' ' }, null],
			strings: ['http', 'Error', '', 'ß', 'Σ', 'İ'],
		}));
		await pair('scan (unknown profile)', 'POST', '/scan', '{"profiles":["nope"]}');
		await pair('scan (empty selection)', 'POST', '/scan', '{"profiles":[]}');
		await pair('classes filter', 'GET', '/classes?q=%20Util%20&limit=5');
		const classes = await pair('classes', 'GET', '/classes?limit=50000');
		const list = JSON.parse(classes.text).classes;
		let methods = 0;
		for (const item of list) {
			const path = encodeURIComponent(item.path);
			const view = await pair(`class ${item.path}`, 'GET', `/class?path=${path}`);
			await pair(`text ${item.path}`, 'GET', `/bytecode?path=${path}&full=1`);
			if (view.status !== 200) continue;
			for (const method of JSON.parse(view.text).methods ?? []) {
				if (methods++ >= METHODS_PER_ARCHIVE) break;
				await pair(`method ${item.path} ${method.name}${method.desc}`, 'GET',
					`/bytecode?path=${path}&method=${encodeURIComponent(method.name)}&desc=${encodeURIComponent(method.desc)}&insn=3`);
			}
		}
		const report = JSON.parse(scan.text);
		for (const category of report.categories ?? [])
			for (const api of category.apis.slice(0, 3))
				for (const location of api.locations.slice(0, 2))
					await pair(`listing ${location.className}.${location.method}`, 'GET', `/bytecode?path=${encodeURIComponent(location.path)}`
						+ `&method=${encodeURIComponent(location.method)}&desc=${encodeURIComponent(location.methodDesc)}&insn=${location.insn}`);
		await pair('missing class', 'GET', '/class?path=nope');
		await pair('missing method', 'GET', `/bytecode?path=${encodeURIComponent(list[0]?.path ?? 'x')}&method=nope`);
		console.log(`  ${failures === before ? '✓' : '✗'} ${list.length} classes, ${report.stats?.findings ?? 0} findings, risk ${report.risk?.score}`);
	}
	await both('archive list', 'GET', 'api/archives');
} finally {
	server.kill();
}

console.log(`\n${checks} checks, ${failures} failures`);
process.exit(failures ? 1 : 0);
