#!/usr/bin/env node
// Builds the WebAssembly scanning engine with Emscripten.
//
//   npm run build:wasm               compile wasm/src/*.cpp into web/engine/jscanner.{mjs,wasm}, then refresh export/
//   node scripts/build-wasm.mjs --index     also regenerate web/engine/jdk-index.txt.gz (needs a JDK 25+)
//   node scripts/build-wasm.mjs --debug     unoptimized build with assertions
//
// Emscripten is taken from $EMSDK, from .tools/emsdk (installed there automatically when missing), or from em++ on
// the PATH.

import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import os from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const TOOLS = join(ROOT, '.tools');
const SOURCES = join(ROOT, 'wasm', 'src');
const GENERATED = join(ROOT, 'wasm', 'generated');
const OUTPUT = join(ROOT, 'web', 'engine');
const IS_WIN = process.platform === 'win32';
const args = new Set(process.argv.slice(2));
const log = (message) => console.log(`[build-wasm] ${message}`);

function fail(message) {
	console.error(`[build-wasm] ${message}`);
	process.exit(1);
}

function run(command, commandArgs, options = {}) {
	// A shell (needed for .bat files on Windows) joins the arguments without quoting them.
	const quote = (value) => (/[\s"&|<>^]/.test(value) ? `"${value.replaceAll('"', '\\"')}"` : value);
	const result = options.shell
		? spawnSync(quote(command), commandArgs.map(quote), { stdio: 'inherit', ...options })
		: spawnSync(command, commandArgs, { stdio: 'inherit', ...options });
	if (result.error) fail(`${command}: ${result.error.message}`);
	if (result.status !== 0) fail(`${command} exited with status ${result.status}`);
}

// ---------------------------------------------------------------- emscripten

function subdirectory(parent, prefix) {
	if (!existsSync(parent)) return null;
	const name = readdirSync(parent).filter((entry) => entry.startsWith(prefix) && statSync(join(parent, entry)).isDirectory()).sort().pop();
	return name ? join(parent, name) : null;
}

function emsdkEnvironment(emsdk) {
	const env = { ...process.env, EMSDK: emsdk, EM_CONFIG: join(emsdk, '.emscripten') };
	const path = [emsdk, join(emsdk, 'upstream', 'emscripten')];
	const node = subdirectory(join(emsdk, 'node'), '');
	if (node) {
		const bin = IS_WIN ? node : join(node, 'bin');
		env.EMSDK_NODE = join(bin, IS_WIN ? 'node.exe' : 'node');
		path.push(bin);
	}
	const python = subdirectory(join(emsdk, 'python'), '');
	if (python) env.EMSDK_PYTHON = join(python, IS_WIN ? 'python.exe' : join('bin', 'python3'));
	const key = Object.keys(env).find((name) => name.toUpperCase() === 'PATH') ?? 'PATH';
	env[key] = [...path, env[key]].join(IS_WIN ? ';' : ':');
	return env;
}

function installEmsdk(emsdk) {
	if (!existsSync(join(emsdk, 'emsdk.py'))) {
		log(`Installing the Emscripten SDK into ${emsdk}…`);
		mkdirSync(dirname(emsdk), { recursive: true });
		run('git', ['clone', '--depth', '1', 'https://github.com/emscripten-core/emsdk.git', emsdk]);
	}
	const emsdkCommand = IS_WIN ? 'emsdk.bat' : './emsdk';
	const options = { cwd: emsdk, shell: IS_WIN };
	run(emsdkCommand, ['install', 'latest'], options);
	run(emsdkCommand, ['activate', 'latest'], options);
}

function findCompiler() {
	const candidates = [process.env.EMSDK, join(TOOLS, 'emsdk')].filter(Boolean);
	for (const emsdk of candidates) {
		const emscripten = join(emsdk, 'upstream', 'emscripten');
		for (const name of IS_WIN ? ['em++.exe', 'em++.bat'] : ['em++']) {
			if (existsSync(join(emscripten, name))) return { command: join(emscripten, name), env: emsdkEnvironment(emsdk) };
		}
	}
	const probe = spawnSync(IS_WIN ? 'em++.bat' : 'em++', ['--version'], { encoding: 'utf8', shell: IS_WIN });
	if (!probe.error && probe.status === 0) return { command: IS_WIN ? 'em++.bat' : 'em++', env: process.env };
	if (args.has('--no-install')) fail('Emscripten was not found. Install it from https://emscripten.org or set $EMSDK.');
	const emsdk = join(TOOLS, 'emsdk');
	installEmsdk(emsdk);
	const command = join(emsdk, 'upstream', 'emscripten', IS_WIN ? 'em++.bat' : 'em++');
	return { command: existsSync(command.replace(/\.bat$/, '.exe')) ? command.replace(/\.bat$/, '.exe') : command, env: emsdkEnvironment(emsdk) };
}

// ---------------------------------------------------------------- generated sources

function pomValue(pom, pattern, fallback) {
	const match = pom.match(pattern);
	return match ? match[1].trim() : fallback;
}

function generateSources() {
	mkdirSync(GENERATED, { recursive: true });
	const profiles = readFileSync(join(ROOT, 'src', 'com', 'jscanner', 'scan', 'threat-profiles.json'));
	JSON.parse(profiles.toString('utf8'));
	const bytes = [...profiles, 0];
	const lines = [];
	for (let i = 0; i < bytes.length; i += 24) lines.push(bytes.slice(i, i + 24).map((value) => `0x${value.toString(16).padStart(2, '0')}`).join(','));
	writeIfChanged(join(GENERATED, 'profiles_json.inc'), `// Generated by scripts/build-wasm.mjs from threat-profiles.json.\n${lines.join(',\n')}\n`);

	const pom = readFileSync(join(ROOT, 'pom.xml'), 'utf8');
	const version = pomValue(pom, /<artifactId>JScanner<\/artifactId>\s*<version>([^<]+)<\/version>/, 'dev');
	const asm = pomValue(pom, /<asm\.version>([^<]+)<\/asm\.version>/, 'unknown');
	const release = pomValue(pom, /<java\.release>([^<]+)<\/java\.release>/, '25');
	const quote = (value) => JSON.stringify(String(value));
	writeIfChanged(join(GENERATED, 'build_info.h'), [
		'// Generated by scripts/build-wasm.mjs from pom.xml.',
		'#pragma once',
		`#define JSCANNER_VERSION ${quote(version)}`,
		`#define JSCANNER_ASM_VERSION ${quote(asm)}`,
		`#define JSCANNER_JAVA_RELEASE ${quote(release)}`,
		'',
	].join('\n'));
	return version;
}

function writeIfChanged(file, text) {
	if (existsSync(file) && readFileSync(file, 'utf8') === text) return;
	writeFileSync(file, text);
}

// ---------------------------------------------------------------- JDK index

function javaFeature(java) {
	const out = spawnSync(java, ['-version'], { encoding: 'utf8' });
	const match = `${out.stderr ?? ''}${out.stdout ?? ''}`.match(/version "(\d+)/);
	return match ? Number(match[1]) : 0;
}

function findJava(download = true) {
	const homes = [process.env.JSCANNER_JAVA_HOME, process.env.JAVA_HOME];
	if (existsSync(TOOLS))
		for (const name of readdirSync(TOOLS).filter((entry) => entry.startsWith('jdk')).sort().reverse()) {
			const home = join(TOOLS, name);
			homes.push(existsSync(join(home, 'Contents', 'Home')) ? join(home, 'Contents', 'Home') : home);
		}
	const candidates = homes.filter(Boolean).map((home) => join(home, 'bin', IS_WIN ? 'java.exe' : 'java')).filter((java) => existsSync(java));
	candidates.push('java');
	const found = candidates.find((java) => javaFeature(java) >= 25);
	if (found) return found;
	if (!download) fail('A JDK 25 or newer is required to build the JDK index.');
	run(process.execPath, [join(ROOT, 'scripts', 'launch.mjs'), '--jdk-only'], { cwd: ROOT });
	return findJava(false);
}

function buildIndex() {
	const jar = join(ROOT, 'target', 'jscanner.jar');
	if (!existsSync(jar)) {
		log('Building target/jscanner.jar for the JDK index…');
		run(process.execPath, [join(ROOT, 'scripts', 'launch.mjs'), '--build-only'], { cwd: ROOT });
	}
	log('Indexing the Java runtime classes…');
	run(findJava(), ['-cp', jar, join(ROOT, 'tools', 'JdkIndex.java'), join(OUTPUT, 'jdk-index.txt.gz')], { cwd: ROOT });
}

// ---------------------------------------------------------------- build

const version = generateSources();
mkdirSync(OUTPUT, { recursive: true });
if (args.has('--index') || !existsSync(join(OUTPUT, 'jdk-index.txt.gz'))) buildIndex();

const compiler = findCompiler();
const sources = readdirSync(SOURCES).filter((name) => name.endsWith('.cpp')).sort();
const debug = args.has('--debug');
const compileFlags = [
	'-std=c++20',
	debug ? '-O0' : '-O3',
	...(debug ? ['-g'] : []),
	'-fwasm-exceptions',
	'-sUSE_ZLIB=1',
	'-I', GENERATED,
	'-Wall', '-Wextra',
];
const linkFlags = [
	debug ? '-O0' : '-O3',
	...(debug ? ['-g', '-sASSERTIONS=2'] : []),
	'-fwasm-exceptions',
	'-sUSE_ZLIB=1',
	'-sALLOW_MEMORY_GROWTH=1',
	'-sINITIAL_MEMORY=64MB',
	'-sMAXIMUM_MEMORY=4GB',
	'-sSTACK_SIZE=4MB',
	'-sMODULARIZE=1',
	'-sEXPORT_ES6=1',
	'-sEXPORT_NAME=createJScanner',
	'-sENVIRONMENT=web,worker,node',
	'-sEXPORTED_FUNCTIONS=_malloc,_free,_jsc_request,_jsc_load_runtime',
	'-sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToNewUTF8,HEAPU8',
];

// Object files are rebuilt when their source, any header or the flags changed.
const BUILD = join(ROOT, 'wasm', 'build', debug ? 'debug' : 'release');
mkdirSync(BUILD, { recursive: true });
const flagsFile = join(BUILD, 'flags.txt');
const flagsText = JSON.stringify([compiler.command, compileFlags]);
const flagsChanged = !existsSync(flagsFile) || readFileSync(flagsFile, 'utf8') !== flagsText;
const headers = [
	...readdirSync(SOURCES).filter((name) => name.endsWith('.h') || name.endsWith('.inc')).map((name) => join(SOURCES, name)),
	...readdirSync(GENERATED).map((name) => join(GENERATED, name)),
];
const newestHeader = Math.max(...headers.map((file) => statSync(file).mtimeMs));
const stale = sources.filter((name) => {
	const object = join(BUILD, name.replace(/\.cpp$/, '.o'));
	if (flagsChanged || !existsSync(object)) return true;
	const built = statSync(object).mtimeMs;
	return built < statSync(join(SOURCES, name)).mtimeMs || built < newestHeader;
});

function compile(name) {
	return new Promise((resolvePromise) => {
		const shell = compiler.command.endsWith('.bat');
		const quote = (value) => (shell && /[\s"&|<>^]/.test(value) ? `"${value}"` : value);
		const commandArgs = [...compileFlags, '-c', join(SOURCES, name), '-o', join(BUILD, name.replace(/\.cpp$/, '.o'))].map(quote);
		const child = spawn(quote(compiler.command), commandArgs, { cwd: ROOT, env: compiler.env, shell, stdio: ['ignore', 'pipe', 'pipe'] });
		let output = '';
		child.stdout.on('data', (chunk) => (output += chunk));
		child.stderr.on('data', (chunk) => (output += chunk));
		child.on('error', (error) => resolvePromise({ name, ok: false, output: error.message }));
		child.on('close', (status) => resolvePromise({ name, ok: status === 0, output }));
	});
}

const started = Date.now();
log(`Compiling ${stale.length} of ${sources.length} sources with ${compiler.command} (JScanner ${version}${debug ? ', debug' : ''})…`);
const queue = [...stale];
const failures = [];
const parallelism = os.availableParallelism ? os.availableParallelism() : os.cpus().length;
const workers = Array.from({ length: Math.max(1, Math.min(queue.length, parallelism)) }, async () => {
	while (queue.length) {
		const result = await compile(queue.shift());
		if (result.output.trim()) process.stdout.write(result.output);
		if (!result.ok) failures.push(result.name);
	}
});
await Promise.all(workers);
if (failures.length) fail(`Compilation failed: ${failures.join(', ')}`);
writeFileSync(flagsFile, flagsText);

log('Linking…');
const objects = sources.map((name) => join(BUILD, name.replace(/\.cpp$/, '.o')));
run(compiler.command, [...linkFlags, ...objects, '-o', join(OUTPUT, 'jscanner.mjs')], {
	cwd: ROOT,
	env: compiler.env,
	shell: compiler.command.endsWith('.bat'),
});
const wasm = statSync(join(OUTPUT, 'jscanner.wasm')).size;
log(`Built web/engine/jscanner.mjs and jscanner.wasm (${(wasm / 1024).toFixed(0)} KB) in ${((Date.now() - started) / 1000).toFixed(1)} s`);
// Keep the static export in step with the engine (debug builds are not exported).
if (!debug) run(process.execPath, [join(ROOT, 'scripts', 'export.mjs')], { cwd: ROOT });
