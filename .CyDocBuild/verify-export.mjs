import assert from 'node:assert/strict';
import { readFile, readdir, stat } from 'node:fs/promises';
import { resolve, dirname, relative, isAbsolute } from 'node:path';
import { fileURLToPath } from 'node:url';
import { runInNewContext } from 'node:vm';
import { createHash } from 'node:crypto';

const workspace = dirname(fileURLToPath(import.meta.url));
const root = resolve(workspace, '..');
const output = resolve(root, 'Documentation');
const args = process.argv.slice(2);
assert(args.length === 0 || (args.length === 2 && args[0] === '--baseline'),
  'Usage: node .CyDocBuild/verify-export.mjs [--baseline previous-manifest.json]');
const json = async path => JSON.parse(await readFile(path, 'utf8'));
const config = await json(resolve(workspace, 'cydoc.config.json'));
const manifest = await json(resolve(output, 'DocData/manifest.json'));
const report = await json(resolve(output, 'DocData/translation-report.json'));
const pin = await json(resolve(workspace, 'toolchain.json'));
const engine = resolve(workspace, 'internal/build/node_modules/cydoc');
const { createDocumentation, hasAnchor } = await import(new URL('./internal/build/node_modules/cydoc/dist/index.js', import.meta.url));
const docs = createDocumentation(manifest);
assert.equal(manifest.defaultLocale, 'en');
assert.deepEqual(manifest.locales.map(locale => locale.code).sort(), ['en', 'fr']);
for (const key of ['missing', 'outdated', 'untracked']) assert.deepEqual(report[key], []);
assert.equal(manifest.name, config.name);
assert.equal(manifest.version, config.version);
const pages = new Map(manifest.pages.map(page => [page.locale + ':' + page.id, page]));
assert.equal(pages.size, manifest.pages.length, 'Duplicate page/locale');
const ids = locale => manifest.pages.filter(page => page.locale === locale).map(page => page.id).sort();
assert.deepEqual(ids('en'), ids('fr'));
const anchors = page => new Set([...(page.anchors || []), ...page.headings.map(heading => heading.id)]);
for (const id of ids('en')) {
  const en = pages.get('en:' + id), fr = pages.get('fr:' + id);
  assert(en.text.trim() && fr.text.trim(), `Empty page: ${id}`);
  assert.deepEqual([...anchors(en)].sort(), [...anchors(fr)].sort(), `Translated anchors: ${id}`);
  for (const key of ['parent', 'previous', 'next', 'kind']) assert.equal(en[key], fr[key], `${id}/${key}`);
  assert.equal(String(en.revision), String(fr.sourceRevision), `Translation revision: ${id}`);
  assert(!/\.CyDocBuild|sourceRevision|coding assistants|AI instructions/i.test(en.text + fr.text), `Private guidance in ${id}`);
}
for (const page of manifest.pages) {
  for (const key of ['previous', 'next']) if (page[key]) {
    const [id, anchor] = page[key].split('#');
    const target = docs.resolve(id, page.locale)?.page;
    assert(target && (!anchor || hasAnchor(target, anchor)), `Invalid ${key}: ${page.id}`);
  }
}
if (args.length) {
  const baseline = await json(resolve(args[1]));
  for (const old of baseline.pages) {
    const current = docs.resolve(old.id, old.locale)?.page;
    assert(current, `Lost page: ${old.locale}/${old.id}`);
    for (const anchor of anchors(old)) assert(hasAnchor(current, anchor), `Lost anchor: ${old.locale}/${old.id}/${anchor}`);
    // Explicitly retain the existing code examples and their order/line addresses.
    const examples = html => [...html.matchAll(/<pre[^>]*>([\s\S]*?)<\/pre>/g)].map(match => match[1]);
    const before = examples(old.html), after = examples(current.html);
    before.forEach((code, i) => assert.equal(after[i], code, `Changed code/line destination: ${old.id}/${i + 1}`));
  }
}
for (const name of await readdir(resolve(workspace, 'assets/licenses'))) {
  assert.deepEqual(await readFile(resolve(output, 'DocData/assets/licenses', name)),
    await readFile(resolve(workspace, 'assets/licenses', name)), `Notice changed: ${name}`);
}
assert.deepEqual(await readFile(resolve(engine, 'LICENSE')), await readFile(resolve(output, 'DocData/assets/licenses/CyDoc.txt')));
for (const [name, record] of Object.entries(pin.files)) {
  const digest = createHash('sha256').update(await readFile(resolve(engine, name))).digest('hex');
  assert.equal(digest, record.sha256, `Generator drift: ${name}`);
}
const html = await readFile(resolve(output, 'Documentation.html'), 'utf8');
assert(!/<script[^>]*\btype=["']module/i.test(html), 'Offline bootstrap must use classic scripts');
for (const match of html.matchAll(/(?:src|href)="([^"]+)"/g)) {
  const url = match[1];
  assert(!/^(?:[a-z]+:|\/\/)/i.test(url), `Remote bootstrap: ${url}`);
  const path = resolve(output, url), delta = relative(output, path);
  assert(delta && !delta.startsWith('..') && !isAbsolute(delta), `Asset escaped export: ${url}`);
  assert((await stat(path)).isFile(), `Missing asset: ${url}`);
}
const globals = {};
runInNewContext(await readFile(resolve(output, 'DocData/data.js'), 'utf8'), globals);
assert.equal(JSON.stringify(globals.CYDOC_DATA), JSON.stringify(manifest));
assert.equal(JSON.stringify(globals.CYDOC_OPTIONS.modules), JSON.stringify(config.modules));
const moduleFiles = (await readdir(resolve(output, 'DocData'))).filter(name => /^media-.*\.js$/.test(name)).sort();
assert.deepEqual(moduleFiles, config.modules.map(name => `media-${name}.js`).sort());
for (const locale of ['en', 'fr']) {
  const p = pages.get(locale + ':sources');
  assert.equal(p.kind, 'guide', 'An illustrated guide must remain searchable as a guide');
  const match = p.html.match(/data-config="([^"]+)"/);
  assert(match, 'Missing playback graph');
  const graph = JSON.parse(match[1].replaceAll('&quot;', '"').replaceAll('&amp;', '&').replaceAll('&#39;', "'"));
  assert.equal(graph.id, 'playback-flow');
  assert.equal(new Set(graph.nodes.map(node => node.id)).size, 4);
  assert.equal(graph.links.length, 3);
}
assert((await readFile(resolve(output, 'DocAI.md'), 'utf8')).includes('assistant'));
console.log(JSON.stringify({ pagesPerLocale: ids('en').length, locales: ['en', 'fr'], modules: config.modules,
  baselinePreserved: !!args.length, generator: pin.version, revision: pin.revision, status: 'passed' }, null, 2));
