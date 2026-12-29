import { execFileSync } from 'node:child_process';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { resolve } from 'node:path';
import { usePinnedToolchain } from '../../ai_studio/game_tools/lib/toolchain.mjs';

const feature = fileURLToPath(new URL('.', import.meta.url));
const studio = resolve(feature,'../..');

export function buildShot(root, build, target, verify) {
  usePinnedToolchain();
  const run = (tool, args) => execFileSync(tool, args, { cwd:root, stdio:'inherit' });
  run('cmake', ['-S',root,'-B',build,'-G','Ninja','-DSTUDIO='+studio,
    '-DCMAKE_C_COMPILER=clang','-DCMAKE_CXX_COMPILER=clang++','-DCMAKE_BUILD_TYPE=Release',
    '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded']);
  run('cmake', ['--build',build,'--target',target]);
  if (verify) {
    run(process.execPath, [resolve(feature,'verify.mjs'),resolve(build,target+'.exe'),resolve(build,'capture')]);
  }
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  buildShot(resolve(feature,'sample'),resolve(studio,'build/cinematic-sample'),'calibration',true);
}
