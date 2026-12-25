#!/usr/bin/env node
'use strict';

const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');

const REPO_ROOT = path.resolve(__dirname, '..');
const LIB_DIR = path.join(REPO_ROOT, 'lib');

const PRESERVED_FILES = [
  'CMakeLists.txt',
  'jxl.cmake',
  'jxl_cms.cmake',
  'jxl_threads.cmake',
  'jxl/base/include_jpeglib.h',
];

const PRESERVED_DIRS = ['jpegli'];

const UPSTREAM_EXCLUDES = [
  'extras',
  'BUILD',
  'lib.gni',
  'gbench_main.cc',
  'jpegli.cmake',
  'jxl_benchmark.cmake',
  'jxl_extras.cmake',
  'jxl_lists.bzl',
  'jxl_tests.cmake',
  'jxl_vars.bzl',
];

function usage() {
  console.log(`Usage: node scripts/sync-upstream.js [options] [upstream-dir]

Sync upstream libjxl's lib/ into this fork.

Arguments:
  upstream-dir        Directory containing the extracted upstream lib/ (default: upstream)

Options:
  --dry-run           Show planned changes without modifying files
  --allow-dirty       Do not require lib/ to be clean in git
  -h, --help          Show this help

The script copies core files from <upstream-dir>/lib, removes stale files,
and preserves fork-owned files:
  lib/CMakeLists.txt, lib/jxl.cmake, lib/jxl_cms.cmake, lib/jxl_threads.cmake,
  lib/jpegli/, lib/jxl/base/include_jpeglib.h

The version numbers in lib/CMakeLists.txt are updated automatically.
Fork-owned cmake logic and lib/jpegli/ are not merged/updated; review them manually.`);
}

function parseArgs(argv) {
  const opts = { upstreamDir: 'upstream', dryRun: false, allowDirty: false };
  let hasUpstreamDir = false;
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === '-h' || arg === '--help') {
      usage();
      process.exit(0);
    } else if (arg === '--dry-run') {
      opts.dryRun = true;
    } else if (arg === '--allow-dirty') {
      opts.allowDirty = true;
    } else if (arg.startsWith('-')) {
      console.error(`Unknown option: ${arg}\n`);
      usage();
      process.exit(2);
    } else if (!hasUpstreamDir) {
      opts.upstreamDir = arg;
      hasUpstreamDir = true;
    } else {
      console.error(`Unexpected argument: ${arg}\n`);
      usage();
      process.exit(2);
    }
  }
  return opts;
}

function toPosix(rel) {
  return rel.split(path.sep).join('/');
}

function walk(dir, base = '') {
  const result = [];
  if (!fs.existsSync(dir)) return result;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const rel = base ? `${base}/${entry.name}` : entry.name;
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      result.push(...walk(full, rel));
    } else if (entry.isFile()) {
      result.push(rel);
    }
  }
  return result;
}

function isPreservedFile(rel) {
  return PRESERVED_FILES.includes(rel);
}

function isPreservedDir(rel) {
  return PRESERVED_DIRS.some((dir) => rel === dir || rel.startsWith(`${dir}/`));
}

function isPreserved(rel) {
  return isPreservedFile(rel) || isPreservedDir(rel);
}

function isExcluded(rel) {
  return UPSTREAM_EXCLUDES.some((item) => rel === item || rel.startsWith(`${item}/`));
}

function isSynced(rel) {
  return !isPreserved(rel) && !isExcluded(rel);
}

function sameContent(a, b) {
  if (!fs.existsSync(b)) return false;
  return fs.readFileSync(a).equals(fs.readFileSync(b));
}

function parseVersion(text, source) {
  const get = (name) => {
    const match = text.match(new RegExp(`set\\(${name}\\s+(\\d+)\\)`));
    if (!match) {
      throw new Error(`Cannot find ${name} in ${source}`);
    }
    return match[1];
  };
  const major = get('JPEGXL_MAJOR_VERSION');
  const minor = get('JPEGXL_MINOR_VERSION');
  const patch = get('JPEGXL_PATCH_VERSION');
  const soMinor = get('JPEGXL_SO_MINOR_VERSION');
  return { major, minor, patch, soMinor, text: `${major}.${minor}.${patch}` };
}

function replaceSetting(text, name, value) {
  const re = new RegExp(`(set\\(${name}\\s+)\\d+(\\s*\\))`);
  if (!re.test(text)) {
    throw new Error(`Cannot update ${name}`);
  }
  return text.replace(re, `$1${value}$2`);
}

function pruneEmptyDirs(dir) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (!entry.isDirectory()) continue;
    const full = path.join(dir, entry.name);
    const rel = toPosix(path.relative(LIB_DIR, full));
    if (isPreservedDir(rel)) continue;
    pruneEmptyDirs(full);
    if (fs.readdirSync(full).length === 0) {
      fs.rmdirSync(full);
    }
  }
}

function checkJpegliSources() {
  const cmakePath = path.join(REPO_ROOT, 'cmake', 'jpegli.cmake');
  if (!fs.existsSync(cmakePath)) return [];
  const text = fs.readFileSync(cmakePath, 'utf8');
  const match = text.match(/set\(JPEGLI_INTERNAL_SOURCES([\s\S]*?)\n\)/);
  if (!match) return [];
  const entries = match[1]
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter((line) => line && !line.startsWith('#'));
  return entries.filter((rel) => !fs.existsSync(path.join(LIB_DIR, rel)));
}

function main() {
  const opts = parseArgs(process.argv.slice(2));
  const upstreamDir = path.resolve(process.cwd(), opts.upstreamDir);
  const upstreamLib = path.join(upstreamDir, 'lib');

  if (!fs.existsSync(path.join(upstreamLib, 'CMakeLists.txt'))) {
    console.error(`Error: cannot find ${path.join(upstreamLib, 'CMakeLists.txt')}`);
    console.error('Extract the upstream release first, then pass the directory containing lib/.');
    process.exit(1);
  }

  const upstreamVersion = parseVersion(
    fs.readFileSync(path.join(upstreamLib, 'CMakeLists.txt'), 'utf8'),
    path.join(upstreamLib, 'CMakeLists.txt')
  );
  const currentVersion = parseVersion(
    fs.readFileSync(path.join(LIB_DIR, 'CMakeLists.txt'), 'utf8'),
    path.join(LIB_DIR, 'CMakeLists.txt')
  );

  if (!opts.dryRun && !opts.allowDirty) {
    const status = spawnSync('git', ['status', '--porcelain', '--', 'lib'], {
      cwd: REPO_ROOT,
      encoding: 'utf8',
    });
    if (status.error) {
      console.error(`Error: failed to run git: ${status.error.message}`);
      process.exit(1);
    }
    if (status.stdout.trim()) {
      console.error('Error: lib/ has uncommitted changes. Commit/stash them or pass --allow-dirty.');
      console.error(status.stdout);
      process.exit(1);
    }
  }

  const preserved = new Map();
  for (const rel of PRESERVED_FILES) {
    const full = path.join(LIB_DIR, rel);
    if (!fs.existsSync(full)) {
      console.error(`Error: required fork-owned file is missing: lib/${rel}`);
      process.exit(1);
    }
    preserved.set(rel, fs.readFileSync(full));
  }

  const upstreamFiles = walk(upstreamLib);
  const upstreamSet = new Set(upstreamFiles);
  const currentFiles = walk(LIB_DIR);

  const syncedFiles = upstreamFiles.filter(isSynced);
  const toCopy = syncedFiles.filter(
    (rel) => !sameContent(path.join(upstreamLib, rel), path.join(LIB_DIR, rel))
  );
  const toDelete = currentFiles.filter(
    (rel) => !isPreserved(rel) && (isExcluded(rel) || !upstreamSet.has(rel))
  );

  console.log(`Upstream version: ${currentVersion.text} -> ${upstreamVersion.text}`);
  console.log(`Synced files:    ${syncedFiles.length}`);
  console.log(`Files to update: ${toCopy.length}`);
  console.log(`Files to delete: ${toDelete.length}`);
  console.log('Preserved:');
  console.log('  lib/jpegli/ (fork-maintained)');
  for (const rel of PRESERVED_FILES) {
    console.log(`  lib/${rel}`);
  }

  if (opts.dryRun) {
    if (toCopy.length) {
      console.log('\nWould copy:');
      for (const rel of toCopy.sort()) console.log(`  lib/${rel}`);
    }
    if (toDelete.length) {
      console.log('\nWould delete:');
      for (const rel of toDelete.sort()) console.log(`  lib/${rel}`);
    }
    console.log('\nDry run: no files were changed.');
    return;
  }

  for (const rel of toCopy) {
    const src = path.join(upstreamLib, rel);
    const dst = path.join(LIB_DIR, rel);
    fs.mkdirSync(path.dirname(dst), { recursive: true });
    fs.copyFileSync(src, dst);
  }

  for (const rel of toDelete) {
    fs.unlinkSync(path.join(LIB_DIR, rel));
  }

  const oldMainCmake = preserved.get('CMakeLists.txt').toString('utf8');
  let mainCmake = oldMainCmake;
  mainCmake = replaceSetting(mainCmake, 'JPEGXL_MAJOR_VERSION', upstreamVersion.major);
  mainCmake = replaceSetting(mainCmake, 'JPEGXL_MINOR_VERSION', upstreamVersion.minor);
  mainCmake = replaceSetting(mainCmake, 'JPEGXL_PATCH_VERSION', upstreamVersion.patch);
  mainCmake = replaceSetting(mainCmake, 'JPEGXL_SO_MINOR_VERSION', upstreamVersion.soMinor);
  if (mainCmake !== oldMainCmake) {
    fs.writeFileSync(path.join(LIB_DIR, 'CMakeLists.txt'), mainCmake);
  }

  pruneEmptyDirs(LIB_DIR);

  const missingJpegli = checkJpegliSources();
  const topLevelCmake = toCopy
    .filter((rel) => !rel.includes('/') && rel.endsWith('.cmake'))
    .sort();

  console.log(`\nSynced lib/ to upstream ${upstreamVersion.text}.`);
  if (topLevelCmake.length) {
    console.log('Upstream top-level cmake files updated:');
    for (const rel of topLevelCmake) console.log(`  lib/${rel}`);
  }
  if (missingJpegli.length) {
    console.warn('\nWarning: cmake/jpegli.cmake references missing files in lib/jpegli/:');
    for (const rel of missingJpegli) console.warn(`  lib/${rel}`);
    console.warn('Update cmake/jpegli.cmake and/or lib/jpegli/ manually.');
  }
  console.warn('\nNext steps:');
  console.warn('  1. Review/merge upstream changes into fork-owned cmake files:');
  console.warn('     lib/CMakeLists.txt, lib/jxl.cmake, lib/jxl_cms.cmake, lib/jxl_threads.cmake');
  console.warn(`     Compare with: ${path.join(upstreamLib, 'CMakeLists.txt')} etc.`);
  console.warn('  2. lib/jpegli/ was not modified; update it separately if needed.');
  console.warn('  3. Inspect: git status --short -- lib && git diff --stat -- lib');
  console.warn('  4. Verify builds:');
  console.warn('     cmake --preset libjxl-release && cmake --build --preset libjxl-release');
  console.warn('     cmake --preset imgw-release-with-tool && cmake --build --preset imgw-release-with-tool');
}

main();
