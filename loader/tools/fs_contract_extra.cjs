#!/usr/bin/env node
// Relocation-aware fingerprints for the FS sites the semi-untethered install image adds to
// ns2jb-modloader's own contract (lib/native/fs-contract.json): the save guard's two functions,
// the signature patch's two branches and the Switch 2 NCA reader. Made the way the modloader's
// tools/build-fs-contract.cjs makes its rows (normalized prefix, normalized sha256, 128-byte
// fingerprints of called functions to tell identical wrappers apart), so its fs-layout discover()
// finds them in another FS build's full .text dump.
//
//   node tools/fs_contract_extra.cjs generate [reference .text dump]   writes tools/fs-contract-extra.json
//   node tools/fs_contract_extra.cjs check <.text dump>...              where every row lands in each dump
//
// The reference dump is the full FS .text named in fs-guard-profile.json (build a8cf885c). Rows
// hold only hashes, never function bytes. build_install_image.cjs --fs-dump adds the rows it needs
// to the modloader's contract before it reads a dump.
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');

const HERE = __dirname;
const OUT = path.join(HERE, 'fs-contract-extra.json');
const ML = path.resolve(HERE, '../../tools/ns2jb-modloader-source');
const sha = b => crypto.createHash('sha256').update(b).digest('hex');
const check = (ok, why) => { if (!ok) throw Error(why); };

// Reference offsets (FS .text of build a8cf885c). A window row covers a site inside a function; the
// site is found at the same distance from the window's start.
const SITES = [
  {group: 'guard', name: 'Save.Open', offset: 0xeca60, size: 144, purpose: 'save guard: fsp-srv 51 OpenSaveDataFileSystem'},
  {group: 'guard', name: 'Save.OpenReadOnly', offset: 0xecb80, size: 144, purpose: 'save guard: fsp-srv 53 OpenReadOnlySaveDataFileSystem'},
  {group: 'reader', name: 'NCA.Reader', offset: 0x2de60, size: 384, purpose: 'Switch 2 reader: NCA reader creator'},
  {group: 'sig', name: 'Sig.Header1', site: 0x2edd8, offset: 0x2edd8 - 32, size: 64, purpose: 'signature patch: first verify branch'},
  {group: 'sig', name: 'Sig.Header2', site: 0x2f2e0, offset: 0x2f2e0 - 32, size: 64, purpose: 'signature patch: second verify branch'},
];

function layoutLib(ml = ML) { return require(path.join(ml, 'lib/native/fs-layout.cjs')); }

function row(bytes, s, L) {
  const edges = [];
  for (let i = 0; i < s.size; i += 4) {
    const word = bytes.readUInt32LE(s.offset + i), to = L.branchTarget(word, s.offset + i);
    if (to === null || (word & 0x7c000000) !== 0x14000000) continue;
    if (!(to >= s.offset && to < s.offset + s.size)) edges.push({at: i, size: 128, sha256: L.fingerprint(bytes, to, 128)});
  }
  return {offset: s.offset, size: s.size, purpose: s.name + ' (' + s.purpose + ')',
    prefix: L.normalize(bytes, s.offset, 16).toString('hex'), sha256: L.fingerprint(bytes, s.offset, s.size),
    ...(edges.length ? {edges} : {})};
}

// Rows for the groups an image needs ({guard, sig, reader} booleans).
function rows(want, file = OUT) {
  const c = JSON.parse(fs.readFileSync(file, 'utf8'));
  check(c.schema === 1 && Array.isArray(c.rows), 'unexpected ' + file);
  return c.rows.filter(r => want[r.group]);
}

// Add rows to the modloader's contract object (the cached require of fs-contract.json, which its
// discover() uses by default). Rows already there by offset are left alone.
function extend(contract, extra) {
  let added = 0;
  for (const r of extra) {
    const known = contract.ranges.find(x => x.offset === r.range.offset);
    if (known) { check(known.sha256 === r.range.sha256 && known.size === r.range.size, 'contract already has another row at +0x' + r.range.offset.toString(16)); continue; }
    contract.ranges.push(r.range);
    added++;
  }
  return added;
}

function generate(dumpFile) {
  const profile = JSON.parse(fs.readFileSync(path.join(HERE, 'fs-guard-profile.json'), 'utf8'));
  dumpFile ||= path.resolve(HERE, profile.full_dump);
  const bytes = fs.readFileSync(dumpFile);
  check(sha(bytes) === profile.full_dump_sha256, 'not the reference FS dump (' + profile.full_dump_sha256.slice(0, 8) + '): ' + dumpFile);
  const L = layoutLib();
  const out = SITES.map(s => ({group: s.group, name: s.name, site: s.site ?? s.offset, range: row(bytes, s, L)}));
  const contract = JSON.parse(fs.readFileSync(path.join(ML, 'lib/native/fs-contract.json'), 'utf8'));
  const found = where(bytes, out, contract);
  for (const r of out) check(found[r.name] === r.site, r.name + ' does not resolve to itself in the reference dump: ' + found[r.name]);
  const doc = {schema: 1, about: 'Relocation-aware fingerprints for the install image\'s own FS sites, made from the reference FS .text ' +
    profile.full_dump_sha256.slice(0, 8) + ' by tools/fs_contract_extra.cjs. Each row\'s range joins the modloader\'s fs-contract.json ' +
    'ranges; `site` is the reference offset the image uses (inside the range).', reference: profile.full_dump_sha256, rows: out};
  fs.writeFileSync(OUT, JSON.stringify(doc, null, 2) + '\n');
  console.log('wrote ' + OUT + ': ' + out.map(r => r.name + '@0x' + r.site.toString(16) + (r.range.edges ? ' (' + r.range.edges.length + ' edges)' : '')).join(', '));
}

// Resolve every row (plus the modloader's own contract) in a dump: {name: offset or null}.
function where(bytes, extra, contract) {
  const L = layoutLib();
  const c = {...contract, ranges: [...contract.ranges]};
  extend(c, extra);
  const layout = L.discover(bytes, c), out = {};
  for (const r of extra) out[r.name] = L.offset(layout, r.site);
  out.$layout = layout;
  return out;
}

function checkDumps(files) {
  const all = rows({guard: true, sig: true, reader: true});
  const contract = JSON.parse(fs.readFileSync(path.join(ML, 'lib/native/fs-contract.json'), 'utf8'));
  for (const f of files) {
    const bytes = fs.readFileSync(f), found = where(bytes, all, contract);
    console.log(path.basename(f) + ' (' + bytes.length.toString(16) + ' B, ' + sha(bytes).slice(0, 8) + '): ' +
      all.map(r => r.name + ' 0x' + r.site.toString(16) + ' -> 0x' + found[r.name].toString(16)).join(', '));
  }
}

module.exports = {rows, extend, where, SITES, OUT};

if (require.main === module) {
  const [cmd, ...rest] = process.argv.slice(2);
  try {
    if (cmd === 'generate') generate(rest[0]);
    else if (cmd === 'check' && rest.length) checkDumps(rest);
    else { console.error('usage: fs_contract_extra.cjs generate [reference dump] | check <dump>...'); process.exitCode = 2; }
  } catch (e) { console.error('fs_contract_extra: ' + (e.stack || e)); process.exitCode = 1; }
}
