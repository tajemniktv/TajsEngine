"""Read the cache counters for a presented benchmark's largest GPU submission.

Start RadeonDeveloperPanelCLI --process TajsEngine --mode profiling --output
profile.rgp --rgp-auto-capture=frame:32 --rgp-capture-mode=frame
--rgp-counter-collection before running RendererBenchmarkDesktop.Presentation.
Then run python tools/profiling/rgp_cache.py profile.rgp --frame 32.

This handles the uncompressed AMD RDF v3 layout emitted by RDP 3.5.1 with the
Cache group. It sums whole-device samples timestamped within the longest
submission on that frame. Sampling boundaries are approximate. Other queues
may overlap. The result is neither per-draw attribution nor DRAM bandwidth.
"""
import argparse
from bisect import bisect_left, bisect_right
import json
from pathlib import Path
import struct


def chunks(data):
    magic, version, _, offset, size = struct.unpack_from("<8sIIQQ", data)
    if magic != b"AMD_RDF " or version != 3 or offset + size > len(data):
        raise ValueError("Expected AMD RDF v3")
    versions = {b"QueueEvent": 1, b"SpmSession": 2, b"DerivedSpmCtr": 1,
                b"AsicInfo": 3, b"TraceProcessInfo": 1}
    for key, codec, revision, h, hs, d, ds, _ in struct.iter_unpack("<16sII5Q", data[offset:offset + size]):
        key = key.rstrip(b"\0")
        if key in versions:
            if codec or revision != versions[key] or max(h + hs, d + ds) > len(data):
                raise ValueError(f"Unsupported RDF chunk {key!r}")
            yield key, data[h:h + hs], data[d:d + ds]


def session(path):
    frequency = pid = None
    submissions = []
    times = ()
    counters = {}
    for key, header, payload in chunks(path.read_bytes()):
        if key == b"AsicInfo":
            if frequency is not None:
                raise ValueError("Multiple adapters cannot be matched to the viewport")
            frequency, = struct.unpack_from("<Q", payload, 24)
        elif key == b"TraceProcessInfo":
            if pid is not None:
                raise ValueError("Multiple processes cannot be matched to the viewport")
            pid, = struct.unpack_from("<I", payload)
        elif key == b"QueueEvent":
            _, _, kind, number, _, _, _, start, end = struct.unpack("<9Q", payload)
            if kind & 0xFFFFFFFF == 0 and end > start:
                submissions.append((number, start, end))
        elif key == b"SpmSession":
            if times:
                raise ValueError("Expected one SPM session")
            _, _, _, count, _ = struct.unpack("<5I", header)
            times = struct.unpack(f"<{count}Q", payload)
        else:
            session, index, _, _, name_len, info_len = struct.unpack("<6I", header)
            if session or index in counters:
                raise ValueError("Expected a single group of cache counters")
            # Parent counters store three child indices before the name.
            name_at = len(payload) - name_len - info_len
            name = payload[name_at:name_at + name_len].decode()
            counters[index] = (name, payload[:name_at])
    if not times or any(a >= b for a, b in zip(times, times[1:])) or not submissions:
        raise ValueError("Missing timestamps or frame submission")
    return pid, frequency, submissions, times, counters


def summarize(path, frame):
    _, _, submissions, times, counters = session(path)
    matches = [s for s in submissions if s[0] == frame]
    if not matches:
        raise ValueError("Missing frame submission")
    return interval(times, counters, *max(matches, key=lambda s: s[2] - s[1]))


def viewport_submissions(path, expected_pid):
    """Keep only submissions fully sampled by RGP. Match raw GPU ticks in the editor."""
    pid, frequency, submissions, times, counters = session(path)
    if not frequency or not pid or pid != expected_pid:
        raise ValueError("Wrong profiling process or missing GPU clock")
    windows = [interval(times, counters, frame, start, end)
               for frame, start, end in submissions
               if times[0] < start < end < times[-1] and bisect_left(times, start) < bisect_right(times, end)]
    if not windows:
        raise ValueError("No complete submission covered by counter samples")
    return dict(frequency=frequency, submissions=windows)


def interval(times, counters, frame, start, end):
    lo, hi = bisect_left(times, start), bisect_right(times, end)
    if not 0 < lo < hi < len(times):
        raise ValueError("SPM session must cover the selected submission")
    result = dict(frame=frame, start_tick=start, end_tick=end, samples=hi - lo, caches={})
    for index, (title, raw) in counters.items():
        if not title.endswith(" cache hit"):
            continue
        ids = struct.unpack("<3I", raw[8 * len(times):])
        if [counters[i][0] for i in ids] != ["Requests", "Hits", "Misses"]:
            raise ValueError("Unrecognized cache counter layout")
        rates = struct.unpack(f"<{len(times)}d", raw[:-12])[lo:hi]
        requests, hits, misses = [struct.unpack(f"<{len(times)}d", counters[i][1])[lo:hi] for i in ids]
        for rate, n, h, m in zip(rates, requests, hits, misses):
            if not (n == h + m and min(h, m) >= 0 and abs(rate - (100 * h / n if n else 0)) < 0.001):
                raise ValueError(f"Inconsistent samples for {title}")
        result["caches"][title.removesuffix(" cache hit")] = dict(
            requests=int(sum(requests)), hits=int(sum(hits)), misses=int(sum(misses)),
            hit_percent=round(100 * sum(hits) / sum(requests), 3) if sum(requests) else None)
    if not result["caches"]:
        raise ValueError("No derived cache counters found")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--frame", required=True, type=int)
    args = parser.parse_args()
    print(json.dumps(summarize(args.capture, args.frame), indent=2))
