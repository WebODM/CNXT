import { readFileSync, writeFileSync, readdirSync, mkdirSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { transformSync } from 'esbuild';

const here = dirname(fileURLToPath(import.meta.url));
const srcDir = join(here, 'src');
const distDir = join(here, 'dist');
const MARKER = '// ---------------------------------------------------------------- decode workers (embedded source)';
const WORKER = /const WORKER_MAIN = String\.raw`([\s\S]*?)`;/;

const wasm = readFileSync(join(here, 'third_party', 'corto', 'corto.wasm')).toString('base64');
let text = readdirSync(srcDir).filter(f => f.endsWith('.js')).sort().map(f => readFileSync(join(srcDir, f), 'utf8')).join('');
if (!text.includes(MARKER)) throw new Error('worker marker missing');
text = text.replace(MARKER, MARKER + "\nconst CORTO_WASM_B64 = '" + wasm + "';\n");

const worker = text.match(WORKER);
if (!worker) throw new Error('worker source missing');
const workerMin = transformSync(worker[1], { minify: true, target: 'es2017' }).code;
const min = transformSync(text.replace(WORKER, () => 'const WORKER_MAIN = ' + JSON.stringify(workerMin) + ';'),
    { minify: true, target: 'es2017', legalComments: 'inline' }).code;

mkdirSync(distDir, { recursive: true });
for (const [name, code] of [['nxt-three.js', text], ['nxt-three.min.js', min]]) {
    writeFileSync(join(distDir, name), code);
    console.log('wrote dist/' + name + ' (' + (Buffer.byteLength(code) / 1024).toFixed(1) + ' KB)');
}
