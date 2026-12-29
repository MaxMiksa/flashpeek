import { readFileSync, writeFileSync, existsSync, readdirSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

process.chdir(fileURLToPath(new URL('../', import.meta.url)));
const check = process.argv.includes('--check');
const read = path => readFileSync(path, 'utf8').replaceAll('\r\n', '\n');
const dir = 'assets/screenshots/';
function frame(theme) {
  const chart = read('assets/charts/benchmark-comparison-' + theme + '.svg');
  const rect = chart.match(/<rect\b[^>]+>/)?.[0];
  const color = rect?.match(/ stroke="(#[a-f0-9]{6})"/i)?.[1];
  if (!color || !rect.includes('rx="14"') || !rect.includes('stroke-width="1"'))
    throw Error('Review the benchmark frame before updating screenshots.');
  return color;
}
const light = frame('light'), dark = frame('dark');
function render(name) {
  const png = readFileSync(dir + name + '.png');
  if (png.toString('hex', 0, 8) !== '89504e470d0a1a0a' || png.toString('ascii',12,16) !== 'IHDR')
    throw Error('Expected PNG: ' + name);
  const w = png.readUInt32BE(16), h = png.readUInt32BE(20);
  if (!w || !h) throw Error('Invalid dimensions: ' + name);
  // Match the chart's 1000-unit coordinate system; keep the PNG byte-for-byte.
  const height = h * 1000 / w;
  return `<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="${w}" height="${h}" viewBox="0 0 1000 ${height}">
  <style>.frame{stroke:${light}}@media (prefers-color-scheme:dark){.frame{stroke:${dark}}}</style>
  <defs><clipPath id="clip"><rect x=".5" y=".5" width="999" height="${height-1}" rx="14"/></clipPath></defs>
  <image width="1000" height="${height}" preserveAspectRatio="xMidYMid meet" clip-path="url(#clip)" xlink:href="data:image/png;base64,${png.toString('base64')}"/>
  <rect class="frame" x=".5" y=".5" width="999" height="${height-1}" rx="14" fill="none" stroke-width="1"/>
</svg>
`;
}

const files = readdirSync('.').filter(f => /^README(?:\.[\w-]+)?\.md$/i.test(f));
let expected;
for (const file of files) {
  const md = read(file);
  const names = [];
  for (const [tag] of md.matchAll(/<img\b[^>]*>|!\[[^\]]*\]\([^)]+\)/gi)) {
    const src = tag.match(/\bsrc=["']([^"']+)["']/i)?.[1] ?? tag.split('](')[1]?.slice(0,-1);
    if (!src || /^(https:\/\/(img\.shields\.io|count\.getloli\.com|komarev\.com)\/|assets\/(banners|charts|icons)\/)/.test(src)) continue;
    const name = src.match(/^assets\/screenshots\/([\w.-]+)\.svg$/)?.[1];
    if (!name || !tag.startsWith('<img') || /\b(height|style|srcset)\s*=/i.test(tag) ||
        !/\swidth=["']([1-9]\d*|100%)["']/i.test(tag))
      throw Error(file + ': use a framed screenshot with automatic height: ' + src);
    names.push(name);
  }
  if (expected && expected.join() !== names.join()) throw Error(file + ': screenshot list differs from other languages');
  expected = names;
}
for (const name of new Set(expected)) {
  const path = dir + name + '.svg';
  const svg = render(name);
  if (existsSync(path) && read(path) === svg) continue;
  if (check) throw Error(path + ' is missing or stale. Run node scripts/readme-screenshots.mjs');
  writeFileSync(path, svg);
}
console.log('README screenshots: ' + expected.length + ' across ' + files.length + ' languages.');
