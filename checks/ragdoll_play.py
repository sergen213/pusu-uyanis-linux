"""Real-play ragdoll sweep and report (see checks/ragdoll_play.cpp and docs/RAGDOLLS.md).

  ragdoll_play.py sweep BUILD DATA OUT.jsonl SOURCES RATES AIMS FROMS WHENS WEAPONS [probe options...]
      kills every enemy of each source under every combination, headless, with PUSU_RAGDOLL_LOG=3,
      and stores one row per death; PUSU_RAGDOLL_EXPERIMENT is passed through and recorded
  ragdoll_play.py report OUT.jsonl...
      pairs each death with its experiment twins and counts launches per cause

SOURCES: comma list of chapters (1-14) or .psv save paths. Run heavy jobs through the
machine's memory-capped wrapper; no GPU or window is used.
"""
import collections, concurrent.futures as cf, itertools, json, math, os, re, subprocess, sys, tempfile

def parse(path, tag=''):
    rows = []
    cur = None
    for line in open(path, errors='replace'):
        if line.startswith('death-begin'):
            cur = dict(bot=int(line.split()[1]), steps=[], impulses=[], spawn=None, kill=False, tag=tag); continue
        if cur is None: continue
        if line.startswith('death-kill'):
            cur['kill'] = True; continue
        if line.startswith('rdspawn'):
            p = line.split()
            if int(p[1]) == cur['bot']:
                cur['spawn'] = dict(powered=int(p[2]), pelvis=tuple(map(float, p[3:6])), pen=float(p[6]), pen_part=int(p[7]), lift=float(p[8]))
            continue
        if line.startswith('rdimpulse'):
            p = line.split()
            if int(p[1]) == cur['bot']:
                cur['impulses'].append(dict(kind=p[2], part=int(p[3]), J=float(p[4]), dir=tuple(map(float, p[5:8])), powered=int(p[8]), step=len(cur['steps'])))
            continue
        if line.startswith('rdstep'):
            p = line.split()
            if int(p[1]) != cur['bot']: continue
            cur['steps'].append(dict(n=int(p[2]), t=float(p[3]), powered=int(p[4]), prog=float(p[5]), pos=tuple(map(float, p[6:9])),
                                     vel=tuple(map(float, p[9:12])), fast_part=int(p[12]), fast=float(p[13]), touch=int(p[14], 16),
                                     pen=float(p[15]), root=float(p[16]), twist=float(p[17]), motor=float(p[18])))
            continue
        if line.startswith('death ') :
            m = dict(re.findall(r'(\w+) (\S+)', line[6:]))
            cur['summary'] = line.strip()
            cur['info'] = m
            continue
        if line.startswith('death-end') or line.startswith('death-skip'):
            if line.startswith('death-skip'): cur['skip'] = line.strip()
            if cur.get('steps') or cur.get('skip'): rows.append(metrics(cur))
            cur = None
    return rows

def metrics(d):
    s = d['steps']
    r = dict(tag=d['tag'], bot=d['bot'], summary=d.get('summary', d.get('skip', '')), info=d.get('info', {}))
    if not s: return r
    first = next((i for i, x in enumerate(s) if x['touch']), None)
    r['first_contact'] = first
    r['vz_up'] = max([x['vel'][2] for x in s[(first or 0):]] + [0])
    r['vz_up_any'] = max([x['vel'][2] for x in s] + [0])
    # Upward speed after the body has once rested on something for 3 steps in a row.
    air = 0; run = 0; longest = 0; air_steps = 0
    for i in range(1, len(s)):
        if first is not None and i > first and s[i]['touch'] == 0 and s[i - 1]['touch'] == 0:
            d3 = math.dist(s[i]['pos'], s[i - 1]['pos']); air += d3; run += d3; air_steps += 1
            longest = max(longest, run)
        else: run = 0
    r['air'] = air; r['air_run'] = longest; r['air_steps'] = air_steps
    r['peak'] = max(x['fast'] for x in s)
    r['pelvis_peak'] = max(math.hypot(*x['vel']) for x in s)
    r['pen'] = max(x['pen'] for x in s)
    r['root'] = max(x['root'] for x in s)
    r['motor'] = max(x['motor'] for x in s)
    p0, p1 = s[0]['pos'], s[-1]['pos']
    r['travel'] = math.dist(p0, p1); r['h'] = math.hypot(p1[0] - p0[0], p1[1] - p0[1]); r['dz'] = p1[2] - p0[2]
    r['rise'] = max(x['pos'][2] for x in s) - p0[2]
    r['path'] = sum(math.dist(s[i]['pos'], s[i - 1]['pos']) for i in range(1, len(s)))
    r['impulse'] = sum(x['J'] for x in d['impulses'])
    r['impulse_max'] = max([x['J'] for x in d['impulses']] + [0])
    r['impulse_up'] = max([x['J'] * x['dir'][2] for x in d['impulses']] + [0])
    r['shots'] = len([x for x in d['impulses'] if x['kind'] == 'shot'])
    first = [x for x in d['impulses'] if x['step'] == 0]
    r['replays'] = len(first); r['J_replay'] = sum(x['J'] for x in first)
    r['J_dying'] = sum(x['J'] for x in d['impulses'] if x['step'] > 0)
    r['spawn_pen'] = d['spawn']['pen'] if d['spawn'] else None
    r['steps_n'] = len(s)
    # Worst upward step: when, what was touching, what came just before.
    i = max(range(len(s)), key=lambda i: s[i]['vel'][2])
    r['vz_at'] = dict(step=i, t=s[i]['t'] - s[0]['t'], touch=s[i]['touch'], powered=s[i]['powered'], prog=s[i]['prog'],
                      pen=s[i]['pen'], root=s[i]['root'], motor=s[i]['motor'])
    return r



def sweep(argv):
    build, data, out = argv[0], argv[1], argv[2]
    sources, rates, aims, froms, whens, weapons = (a.split(',') for a in argv[3:9])
    extra = argv[9:]
    experiment = os.environ.get('PUSU_RAGDOLL_EXPERIMENT', '')
    probe = os.path.join(build, 'bin', 'check_ragdoll_play')
    def one(job):
        src, rate, aim, frm, when, weapon = job
        with tempfile.NamedTemporaryFile('w+', suffix='.txt') as log:
            env = dict(os.environ, PUSU_RAGDOLL_LOG='3')
            subprocess.run([probe, data, src, '--kill', '--rate', rate, '--aim', aim, '--from', frm, '--when', when,
                            '--weapon', weapon] + extra, stdout=log, stderr=subprocess.STDOUT, env=env, check=False)
            return parse(log.name, tag='|'.join(job) + '|' + experiment)
    jobs = list(itertools.product(sources, rates, aims, froms, whens, weapons))
    with open(out, 'a') as f, cf.ThreadPoolExecutor(int(os.environ.get('JOBS', '4'))) as pool:
        for rows in pool.map(one, jobs):
            for r in rows: f.write(json.dumps(r) + '\n')

def report(files):
    rows = [json.loads(l) for f in files for l in open(f)]
    by = collections.defaultdict(dict)
    for r in rows:
        if 'vz_up' not in r: continue
        parts = r['tag'].split('|'); exp = parts[-1]; key = ('|'.join(parts[:-1]), r['bot'])
        by[key][exp] = r
    exps = sorted({e for v in by.values() for e in v})
    print('experiments', exps, 'pairs', sum(1 for v in by.values() if len(v) == len(exps)))
    def bad(r):  # A launch: upward pelvis speed after contact > 100 u/s, airborne travel > 60, or travel > 200.
        return r['vz_up'] > 100 or r['air'] > 60 or r['travel'] > 200
    for e in exps:
        v = [x[e] for x in by.values() if e in x]
        def q(k, p): s = sorted(r[k] for r in v); return s[int(p * (len(s) - 1))]
        print(f"[{e or 'base':10}] n {len(v):5} vz_up p50/p99/max {q('vz_up',.5):5.0f} {q('vz_up',.99):5.0f} {q('vz_up',1):5.0f} | air p99/max {q('air',.99):5.0f} {q('air',1):5.0f} | travel p50/p99/max {q('travel',.5):4.0f} {q('travel',.99):4.0f} {q('travel',1):4.0f} | peak part p50/max {q('peak',.5):5.0f} {q('peak',1):5.0f} | launches {sum(bad(r) for r in v)}")
    base = [x for x in by.values() if '' in x and len(x) > 1]
    for e in exps:
        if not e: continue
        pairs = [(x[''], x[e]) for x in base if e in x]
        launches = [(a, b) for a, b in pairs if bad(a)]
        fixed = [(a, b) for a, b in launches if not bad(b)]
        print(f"  {e}: base launches {len(launches)}, gone with {e}: {len(fixed)}; mean travel {sum(a['travel'] for a,b in launches)/max(1,len(launches)):.0f} -> {sum(b['travel'] for a,b in launches)/max(1,len(launches)):.0f}; mean vz_up {sum(a['vz_up'] for a,b in pairs)/max(1,len(pairs)):.1f} -> {sum(b['vz_up'] for a,b in pairs)/max(1,len(pairs)):.1f}")
        per = collections.Counter(a['summary'].split()[4] for a, b in launches)
        gone = collections.Counter(a['summary'].split()[4] for a, b in fixed)
        for name, n in per.most_common(10): print(f"     {name:22} launches {n:3} gone {gone[name]:3}")

if __name__ == '__main__':
    if len(sys.argv) > 2 and sys.argv[1] == 'sweep': sweep(sys.argv[2:])
    elif len(sys.argv) > 2 and sys.argv[1] == 'report': report(sys.argv[2:])
    else: sys.exit(__doc__)
