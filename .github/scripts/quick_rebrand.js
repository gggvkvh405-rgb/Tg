'use strict';
// Quick rebrand of a prebuilt MawGram portable exe to ByAzen.
// 1) patches PE resources (icon + version info) via the vendored rcedit;
// 2) rewrites MawGram/mawgram strings in-place (ASCII + UTF-16LE) with
//    length-safe padding, so offsets in the binary stay valid.
const fs = require('fs');

async function patchResources(exe, ico) {
  const { rcedit } = await import('rcedit');
  await rcedit(exe, {
    icon: ico,
    'file-version': '0.6.9.16',
    'product-version': '0.6.9.16',
    'version-string': {
      ProductName: 'ByAzen',
      FileDescription: 'ByAzen',
      OriginalFilename: 'ByAzen.exe',
      InternalName: 'ByAzen.exe',
      CompanyName: 'ByAzen',
      LegalCopyright: 'ByAzen',
    },
  });
}

function patchStrings(file) {
  let buf = fs.readFileSync(file);
  const pairs = [
    [Buffer.from('MawGram', 'ascii'), Buffer.from('ByAzen\0', 'ascii')],
    [Buffer.from('mawgram', 'ascii'), Buffer.from('byazen\0', 'ascii')],
    [Buffer.from('MawGram', 'utf16le'), Buffer.from('ByAzen\0', 'utf16le')],
    [Buffer.from('mawgram', 'utf16le'), Buffer.from('byazen\0', 'utf16le')],
  ];
  let total = 0;
  for (const [from, to] of pairs) {
    if (from.length !== to.length) {
      throw new Error(`length mismatch for ${from}`);
    }
    let idx = 0;
    while ((idx = buf.indexOf(from, idx)) !== -1) {
      to.copy(buf, idx);
      total += 1;
      idx += to.length;
    }
  }
  fs.writeFileSync(file, buf);
  console.log(`string-patched ${total} occurrences in ${file}`);
  return total;
}

(async () => {
  const [exe, ico] = process.argv.slice(2);
  if (!exe || !ico) {
    console.error('usage: quick_rebrand.js <exe> <ico>');
    process.exit(1);
  }
  await patchResources(exe, ico);
  console.log('resources patched (icon + version info)');
  const n = patchStrings(exe);
  if (n === 0) {
    console.warn('warning: no MawGram strings found');
  }
})().catch((e) => {
  console.error(e);
  process.exit(1);
});
