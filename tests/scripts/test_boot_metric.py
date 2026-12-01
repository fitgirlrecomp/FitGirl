"""boot_metric_parser: tools/boot-metric/fg-boot-metric on the fixture runs of tests/fixtures/boot-metric
(synthetic logs in the layer's own line formats, one per stop kind seen in real boots).

    python3 -I test_boot_metric.py <fg-boot-metric> <fixtures dir>
"""
import json
import os
import subprocess
import sys

tool, fixtures = sys.argv[1], sys.argv[2]

# fixture -> (milestone, stop signature, commit, unclassified frames)
EXPECT = {
    'int3-after-loading': ('boot_loading', 'int3 rip=0x144ffd879', '76aee2e133a8', 0),
    'int3-seh-only': ('signed_in', 'int3 rip=0x144ffd879', 'e2c678b7b3dd', 0),
    'watchdog-before-picker': ('first_frame', 'watchdog rip=0x142215c35', '74b85dd61a88', 0),
    'av-title': ('boot_loading', 'av rip=0x144e8b4b4 kind=0', None, 0),
    'handled-av-then-int3': ('boot_loading', 'int3 rip=0x144ffd879', '76aee2e133a8', 0),  # Atlas's report: not the first AV
    'legal-black': ('legal_notices', 'black_screen', None, 0),
    'terms-saved-av': ('terms_saved', 'av rip=0x14325936e kind=1', None, 0),  # t11: Player saved, then the XG pitch AV
    'stub-stop': ('account_picker', 'stub_stop xgameruntime.dll!game-save[slot 14]', None, 0),
    'hang': ('account_picker', 'hang', None, 0),
    'unclassified': ('signed_in', 'alive_at_end', None, 1),
    'handled-av-alive': ('signed_in', 'alive_at_end', None, 1),  # t4-s62: an AV the run outlived is not the stop
    'plain-log/boot.log': ('boot_loading', 'int3 rip=0x144ffd879', None, 0),
}
# fixture -> exit status of --compare baseline.json (boot_loading, int3 rip=0x144ffd879)
COMPARE = {
    'int3-after-loading': 0,      # SAME
    'int3-seh-only': 0,           # SAME stop; the gray frame was not sampled
    'legal-black': 0,             # BETTER
    'terms-saved-av': 0,          # BETTER
    'watchdog-before-picker': 1,  # WORSE
    'stub-stop': 1,               # WORSE
    'unclassified': 3,            # UNCERTAIN: a frame no rule knows
}

failures = []


def run(*args):
    return subprocess.run([sys.executable, '-I', tool, *args], capture_output=True, text=True)


def check(cond, what):
    print(('ok   ' if cond else 'FAIL ') + what)
    if not cond:
        failures.append(what)


for case, (milestone, signature, commit, unclassified) in EXPECT.items():
    p = run(os.path.join(fixtures, case))
    if p.returncode != 0:
        check(False, '%s: exit %d: %s' % (case, p.returncode, p.stderr.strip()))
        continue
    r = json.loads(p.stdout)
    got = (r['milestone'], r['stop']['signature'], r['commit'], len(r['unclassified_frames']))
    check(got == (milestone, signature, commit, unclassified), '%s: %s' % (case, got))

baseline = os.path.join(fixtures, 'baseline.json')
for case, status in COMPARE.items():
    p = run(os.path.join(fixtures, case), '--compare', baseline)
    check(p.returncode == status, '%s --compare: exit %d (want %d): %s' % (case, p.returncode, status, p.stdout.strip()))

# Several runs: worse if any is worse.
p = run(os.path.join(fixtures, 'int3-after-loading'), os.path.join(fixtures, 'watchdog-before-picker'),
        '--compare', baseline)
check(p.returncode == 1, 'two runs, one worse: exit %d' % p.returncode)

p = run(os.path.join(fixtures, 'int3-after-loading'), '--compare', os.path.join(fixtures, 'bad-baseline.json'))
check(p.returncode == 2, 'bad baseline: exit %d' % p.returncode)
p = run(os.path.join(fixtures, 'no-such-run'))
check(p.returncode == 2, 'missing run: exit %d' % p.returncode)

p = run(os.path.join(fixtures, 'int3-after-loading'), os.path.join(fixtures, 'int3-seh-only'), '--make-baseline')
b = json.loads(p.stdout) if p.returncode == 0 else {}
check((b.get('milestone'), b.get('stop_signature'), b.get('stop_signature_count')) ==
      ('signed_in', 'int3 rip=0x144ffd879', '2/2'), '--make-baseline: %s' % {k: b.get(k) for k in
                                                                        ('milestone', 'stop_signature', 'stop_signature_count')})

if failures:
    print('boot_metric_parser: %d failure(s)' % len(failures))
    sys.exit(1)
print('boot_metric_parser: all checks passed')
