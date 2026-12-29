import { execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, writeFileSync, unlinkSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { createHash } from 'node:crypto';
import assert from 'node:assert/strict';

const executable = resolve(process.argv[2]);
const output = resolve(process.argv[3]);
mkdirSync(output, {recursive:true});
const bytes = 640 * 360 * 4;
const sha = data => createHash('sha256').update(data).digest('hex');

function take(mode) {
  const cwd = mkdtempSync(join(output, mode + '-'));
  const raw = join(cwd, 'take.rgba');
  try {
    execFileSync(executable, [mode], {cwd, stdio:'inherit', timeout:30000});
    const pixels = readFileSync(raw);
    const rows = readFileSync(join(cwd,'frames.csv'),'utf8').trim().split(/\r?\n/);
    const first = mode === 'preview' ? 6 : 0;
    const count = mode === 'preview' ? 36 : 48;
    assert.equal(rows.length,count);
    assert.equal(pixels.length,count*bytes);
    const brightness = [];
    const frames = rows.map((row,i)=>{
      const [id, sample, marker, ...state] = row.split(',');
      assert.equal(+id,i+first);
      assert.equal(+sample,i*1600);
      assert.equal(+marker,Number(i+first===24));
      assert.equal(state.length,4);
      const image = pixels.subarray(i*bytes,(i+1)*bytes);
      let sum = 0;
      for (let j=0;j<bytes;j+=4) sum+=image[j]+image[j+1]+image[j+2];
      brightness.push(sum);
      return {frame:+id, state, sha256:sha(image)};
    });
    assert.equal(brightness.indexOf(Math.max(...brightness)),24-first);
    assert.equal(new Set(frames.map(f=>f.sha256)).size,count);
    if (mode==='export') {
      execFileSync('ffmpeg',['-loglevel','error','-y','-f','rawvideo','-pix_fmt','rgba','-s','640x360',
        '-framerate','30','-i',raw,'-c:v','libx264','-crf','15','-pix_fmt','yuv420p',join(cwd,'calibration.mp4')]);
    }
    return {cwd,frames};
  } finally {
    try { unlinkSync(raw); } catch (err) { if(err.code!=='ENOENT') throw err; }
  }
}

const full = take('export');
const delayed = take('delayed');
const preview = take('preview');
assert.deepEqual(delayed.frames,full.frames);
assert.deepEqual(preview.frames,full.frames.slice(6,42));
const receipt = {executable:sha(readFileSync(executable)),fps:30,source:[0,48],cut:[6,42],
  marker:{frame:24,sample:38400,cutSample:28800}, delayed:delayed.cwd,preview:preview.cwd,frames:full.frames};
writeFileSync(join(full.cwd,'verified.json'),JSON.stringify(receipt,null,2)+'\n');
console.log('48 export frames = delayed export; 36 cut frames = preview.',full.cwd);
