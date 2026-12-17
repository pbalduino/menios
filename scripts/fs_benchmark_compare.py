#!/usr/bin/env python3
"""Compare like-for-like meniOS guest benchmark reports."""
import argparse
import json
from pathlib import Path


def compare(reference, result, timing):
    for field in ('filesystem', 'block_bytes', 'cpus'):
        if reference[field] != result[field]:
            raise ValueError(f'incompatible {field}')
    if reference['metrics'].keys() != result['metrics'].keys():
        raise ValueError('workloads differ')
    regressions = []
    for name, baseline in reference['metrics'].items():
        sample = result['metrics'][name]
        if baseline['ops'] != sample['ops']:
            raise ValueError(f'{name}: different operation count')
        # Small absolute allowances account for metadata and background I/O.
        for key, allowance in [('misses', 32), ('writes', 8), ('pool_bytes', 0)]:
            limit = baseline[key] * 1.25 + allowance
            if sample[key] > limit:
                regressions.append(f'{name} {key}: {sample[key]} exceeds {limit:.0f}')
        ns = sample['ns'] / sample['ops']
        ratio = sample['ns'] / baseline['ns']
        print(f'{name:12} {ns / 1000:10.1f} us/op  {ratio:.2f}x baseline time', end='')
        if name in ('first_read', 'repeat_read', 'random_read', 'seq_write'):
            print(f"  {result['block_bytes'] * 1e9 / ns / (1 << 20):.2f} MiB/s", end='')
        print()
        if timing and ratio > timing:
            regressions.append(f'{name} time: {ratio:.2f}x exceeds {timing:.2f}x')
    return regressions


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path)
    parser.add_argument('result', type=Path)
    parser.add_argument('--max-time-ratio', type=float, help='also enforce elapsed time on a stable runner')
    args = parser.parse_args()
    errors = compare(json.loads(args.baseline.read_text()), json.loads(args.result.read_text()), args.max_time_ratio)
    if errors:
        raise SystemExit('\n'.join(errors))
