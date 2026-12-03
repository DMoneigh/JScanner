#!/usr/bin/env node
// Zero-dependency static server for the WebAssembly build of JScanner (npm start). Everything runs in the browser;
// this only serves index.html, web/ (worker + engine), the shared UI assets and the static export (/export/). Listens on $PORT (default 4545).
import { createServer } from 'node:http';
import { createReadStream } from 'node:fs';
import { stat } from 'node:fs/promises';
import { dirname, extname, join, normalize, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const PORT = Number(process.env.PORT) || 4545;
const HOST = process.env.HOST || '0.0.0.0';

// Only these files and folders are served, so the rest of the repository (sources, build output, tools) is not exposed.
const ALLOWED = ['index.html', 'web/', 'src/com/jscanner/server/web/', 'export/'];

const TYPES = {
	'.html': 'text/html; charset=utf-8',
	'.js': 'text/javascript; charset=utf-8',
	'.mjs': 'text/javascript; charset=utf-8',
	'.css': 'text/css; charset=utf-8',
	'.svg': 'image/svg+xml',
	'.wasm': 'application/wasm',
	'.json': 'application/json; charset=utf-8',
	'.gz': 'application/gzip',
	'.txt': 'text/plain; charset=utf-8',
};

function send(response, status, text) {
	response.writeHead(status, { 'Content-Type': 'text/plain; charset=utf-8', 'Content-Length': Buffer.byteLength(text) });
	response.end(text);
}

const server = createServer(async (request, response) => {
	if (request.method !== 'GET' && request.method !== 'HEAD') {
		response.setHeader('Allow', 'GET, HEAD');
		return send(response, 405, 'Method not allowed');
	}
	let path;
	try {
		path = decodeURIComponent(new URL(request.url, 'http://localhost').pathname);
	} catch {
		return send(response, 400, 'Bad request');
	}
	if (path.endsWith('/')) path += 'index.html';
	const relative = normalize(path).replaceAll('\\', '/').replace(/^\/+/, '');
	if (ALLOWED.includes(`${relative}/`)) {
		// Folders need the trailing slash so that their pages resolve relative URLs against the folder.
		response.writeHead(301, { Location: `/${relative}/` });
		return response.end();
	}
	if (relative.includes('\0') || relative.split('/').includes('..') || !ALLOWED.some((prefix) => relative === prefix || (prefix.endsWith('/') && relative.startsWith(prefix)))) {
		return send(response, 404, 'Not found');
	}
	const file = join(ROOT, ...relative.split('/'));
	if (!file.startsWith(ROOT + sep)) return send(response, 404, 'Not found');
	let info;
	try {
		info = await stat(file);
	} catch {
		return send(response, 404, 'Not found');
	}
	if (!info.isFile()) return send(response, 404, 'Not found');

	const etag = `W/"${info.size.toString(16)}-${Math.floor(info.mtimeMs).toString(16)}"`;
	const headers = {
		'Content-Type': TYPES[extname(file).toLowerCase()] || 'application/octet-stream',
		'Content-Length': info.size,
		'Cache-Control': 'no-cache',
		ETag: etag,
		'Last-Modified': info.mtime.toUTCString(),
		'X-Content-Type-Options': 'nosniff',
		'Referrer-Policy': 'no-referrer',
	};
	if (request.headers['if-none-match'] === etag) {
		response.writeHead(304, { ETag: etag, 'Cache-Control': 'no-cache' });
		return response.end();
	}
	response.writeHead(200, headers);
	if (request.method === 'HEAD') return response.end();
	createReadStream(file).on('error', () => response.destroy()).pipe(response);
});

server.listen(PORT, HOST, () => {
	console.log(`JScanner (WebAssembly) is available at http://localhost:${PORT}/`);
});
