#!/usr/bin/env python3
"""Compare clean/leaked Vulkan devices under native/Wine loaders and core/GPU-AV layers.
Own programs only. Preserve all outputs, even when Wine loses the process exit status.
"""
import argparse, datetime, hashlib, json, os, pathlib, platform, resource, subprocess
# FitGirl GPU serialization: re-run under the shared exclusive GPU lock (no-op when held).
import sys as _sys
_g = os.environ.get('FITGIRL_GPU_RUN', '/home/raineri/fitgirl-work/bin/gpu-run')
if not os.environ.get('FITGIRL_GPU_LOCK_HELD') and os.access(_g, os.X_OK):
    os.execv(_g, [_g, '--label', os.path.basename(_sys.argv[0]), '--', _sys.executable] + _sys.argv)
p=argparse.ArgumentParser()
p.add_argument('--build',required=True,type=pathlib.Path)
p.add_argument('--wine',required=True)
p.add_argument('--output',required=True,type=pathlib.Path)
a=p.parse_args(); a.output.mkdir(parents=True,exist_ok=False)
def text_file(path):
    try: return pathlib.Path(path).read_text().strip()
    except OSError: return None
def no_core(): resource.setrlimit(resource.RLIMIT_CORE,(0,0))
rows=[]
for loader in ('native','wine'):
    for validation in ('core','gpuav'):
        for lifetime in ('clean','leak'):
            binary=(a.build/'tests/gpu/lifecycle'/f'vulkan-lifecycle-{lifetime}' if loader=='native'
                    else a.build/'fixtures/runtime/vulkan-lifecycle'/f'{lifetime}.exe').resolve()
            env=os.environ.copy()
            env.update(VK_LOADER_LAYERS_ENABLE='*validation*',WINEDEBUG='-all',
                WINEPREFIX=str((a.build/'pe-test-prefix').resolve()),
                WINEDLLOVERRIDES='mscoree,mshtml=;winemenubuilder.exe=d')
            enables='VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT'
            if validation=='gpuav': enables+=',VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_EXT'
            env['VK_LAYER_ENABLES']=enables
            command=[str(binary)] if loader=='native' else [a.wine,str(binary)]
            name=f'{loader}-{validation}-{lifetime}'
            run=subprocess.run(command,env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                               timeout=30,preexec_fn=no_core)
            out=run.stdout.decode(errors='replace');err=run.stderr.decode(errors='replace')
            (a.output/f'{name}.stdout').write_text(out);(a.output/f'{name}.stderr').write_text(err)
            fatal=any(x in out+err for x in ('Resource deadlock avoided','terminate called','Aborted'))
            vuid='VUID-' in out+err or 'Validation Error' in out+err
            verdict=out.rstrip().endswith('result PASS')
            row=dict(name=name,command=command,sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
                     enables=enables,exit=run.returncode,pass_verdict=verdict,fatal=fatal,vuid=vuid)
            rows.append(row);print(name,run.returncode,'fatal='+str(fatal),'VUID='+str(vuid),flush=True)
context=dict(timestamp=datetime.datetime.now(datetime.timezone.utc).isoformat(),kernel=platform.release(),
             nvidia_driver=text_file('/proc/driver/nvidia/version'),
             cpu_governor=text_file('/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor'))
(a.output/'matrix.json').write_text(json.dumps(dict(context=context,runs=rows),indent=2)+'\n')
# Leaked-device outcomes are evidence, not a success criterion that requires an abort forever.
raise SystemExit(0 if all(r['exit']==0 and r['pass_verdict'] and not r['fatal'] and not r['vuid']
                         for r in rows if r['name'].endswith('clean')) else 1)
