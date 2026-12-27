#!/usr/bin/env python3
"""Compares the MIDI a plugin sent through jamrack_vst3_probe with another probe run
or with the engine alone (dump_events), for the JamRack prototype checks
(plugin/jamrack/README.md). Standard library only.

  python -I compare_midi.py probes A.json B.json [--channel N]
      every MIDI event (sample, channel, type, note, velocity, wheel value) of A and B,
      in order: identical or the first difference

  python -I compare_midi.py dump PROBE.json DUMP.json [--channel N] [--block 128]
      the notes of the probe run (note-on / note-off paired per channel and pitch)
      against the notes of dump_events (one take): same count, same pitches, same
      MIDI velocities (clamp(round(v x 127), 1, 127)), onsets and offsets within one
      block (--block, the dump's MONO stamp is the end of the block); a note still
      sounding at the end of the file is compared at the end of the file

Exit code 0 when the comparison passes, 1 otherwise. One line of results on stdout.
"""
import argparse
import json
import math
import sys


def load(path):
    with open(path, encoding='utf-8') as f:
        return json.load(f)


def events(probe, channel=None):
    out = []
    for e in probe['events']:
        if channel is not None and e.get('ch') != channel:
            continue
        out.append((e['sample'], e.get('ch'), e.get('type'), e.get('note'), e.get('vel'), e.get('value')))
    return out


def probe_notes(probe, channel):
    open_notes, notes = {}, []
    end = probe['fileSamples']
    for e in probe['events']:
        if channel is not None and e.get('ch') != channel:
            continue
        kind = e.get('type')
        if kind == 'on' and e.get('vel', 0) == 0:
            kind = 'off'
        if kind not in ('on', 'off'):
            continue
        key = (e['ch'], e['note'])
        prev = open_notes.pop(key, None)
        if prev is not None:
            prev['off'] = e['sample']
        if kind == 'on':
            n = {'on': e['sample'], 'off': None, 'midi': e['note'], 'vel': e['vel']}
            notes.append(n)
            open_notes[key] = n
    for n in notes:
        if n['off'] is None:
            n['off'] = max(end, n['on'])
    notes.sort(key=lambda n: (n['on'], n['midi']))
    return notes


def js_round(x):
    return math.floor(x + 0.5)


def cmd_probes(a):
    ea, eb = events(load(a.a), a.channel), events(load(a.b), a.channel)
    if ea == eb:
        print(f'IDENTICAL: {len(ea)} MIDI events')
        return 0
    for i, (x, y) in enumerate(zip(ea, eb)):
        if x != y:
            print(f'DIFFERENT at event {i}: {x} vs {y} ({len(ea)} vs {len(eb)} events)')
            return 1
    print(f'DIFFERENT: {len(ea)} vs {len(eb)} events (one is a prefix of the other)')
    return 1


def cmd_dump(a):
    probe = load(a.probe)
    dump = load(a.dump)
    sr = float(probe['sampleRate'])
    takes = dump['takes']
    if len(takes) != 1:
        sys.exit('the dump must hold exactly one take')
    ref = sorted(next(iter(takes.values()))['events'], key=lambda n: (n['onset'], n['midi']))
    cand = probe_notes(probe, a.channel)
    tol = a.block
    worst_on = worst_off = 0.0
    bad_pitch = bad_vel = late = 0
    for r, c in zip(ref, cand):
        if r['midi'] != c['midi']:
            bad_pitch += 1
        v = min(127, max(1, js_round(r['velocity'] * 127)))
        if v != c['vel']:
            bad_vel += 1
        # a note still sounding at the end of the file ends there on both sides (the
        # probe's tail of silence may release it later, the dump stops at the file end)
        end = probe['fileSamples']
        d_on = abs(c['on'] - r['onset'] * sr)
        d_off = abs(min(c['off'], end) - min(r['offset'] * sr, end))
        worst_on = max(worst_on, d_on)
        worst_off = max(worst_off, d_off)
        if d_on > tol or d_off > tol:
            late += 1
            if a.verbose:
                print(f'  beyond tolerance: dump {r} / probe {c}')
    ok = len(ref) == len(cand) and bad_pitch == 0 and bad_vel == 0 and late == 0
    print(f'{"SAME NOTES" if ok else "DIFFERENT"}: dump {len(ref)} notes, probe {len(cand)}; pitch diffs {bad_pitch}, '
          f'velocity diffs {bad_vel}, beyond {tol} samples {late}; max |d onset| {worst_on:.0f} samples '
          f'({1000 * worst_on / sr:.3f} ms), max |d offset| {worst_off:.0f} samples ({1000 * worst_off / sr:.3f} ms)')
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('probes')
    p.add_argument('a')
    p.add_argument('b')
    p.add_argument('--channel', type=int)
    d = sub.add_parser('dump')
    d.add_argument('probe')
    d.add_argument('dump')
    d.add_argument('--channel', type=int)
    d.add_argument('--block', type=int, default=128)
    d.add_argument('--verbose', action='store_true')
    a = ap.parse_args()
    sys.exit(cmd_probes(a) if a.cmd == 'probes' else cmd_dump(a))


if __name__ == '__main__':
    main()
