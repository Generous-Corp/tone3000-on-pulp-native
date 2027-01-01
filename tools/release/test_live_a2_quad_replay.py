"""Replay a complete synthetic four-lane window through the real producer and fixture reader."""
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock
import wave

import live_a2_replay as replay
import produce_live_a2_capture as producer
import verify_lane_evidence as checker
import verify_live_host_receipt as gate


MANIFEST_ENCODINGS = ('utf-8', 'utf-8-sig', 'utf-16', 'utf-32',
                      'utf-16-le', 'utf-16-be', 'utf-32-le', 'utf-32-be')


def raw_bytes(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode()


def sha(value):
    return hashlib.sha256(value).hexdigest()


def make_case(root, source_pin):
    fmt, tier, width, rate, block = "Standalone", "full", 4, 48000, 64
    count = 512
    latency, pdc = 768, 768
    quanta = count * block * 48000 // (rate * 128)
    epoch = 10_000_000_000
    process_id = 321
    module = '/Applications/TONE3000 Native Preview.app/Contents/MacOS/TONE3000 Native Preview'
    variant = 'A2Full'
    model = producer.MODEL_IDS[variant]
    cell = {key: 'a' * 64 for key in producer.CELL_FIELDS}
    cell.update(host='standalone', format=fmt,
                sample_rate=rate, block_size=block, instance_count=width, a2_session_id='synthetic-session',
                fixture_sha256=source_pin, model_sha256=producer.MODEL_SHA,
                a2_model_variant=variant, a2_model_id=model,
                a2_calibration_record=f'Mac17,7-26C62-{tier}.json',
                a2_calibration_record_sha256='b' * 64,
                reported_pdc_samples=pdc)
    receipt = dict(cell)
    receipt['loaded_module_identity'] = {'process_id': process_id, 'module_path': module}
    receipt['a2_instance_bindings'] = []
    receipt['a2_lane_evidence'] = []
    observed = {'schema': 'tone3000.raw-live-cell.v1', 'cell': cell,
                'process_id': process_id, 'module_path': module, 'lanes': []}
    raws = []
    audio_lanes = []
    size = count * block * 2 * 4
    for lane in range(width):
        def sample_file(label, byte):
            path = root / f'lane-{lane}-{label}.f32le'
            data = bytes([byte]) * size
            path.write_bytes(data)
            return str(path), sha(data)
        input_path, input_sha = str(root / f'lane-{lane}-input.f32le'), None
        output_path, output_sha = sample_file('output', 20 + lane)
        binding = {'index': lane, 'group_identity': str(lane + 1),
                   'selected_child_index': 1, 'model_id': model}
        binding.update(process_id=process_id, processor_id=101 + lane)
        receipt['a2_instance_bindings'].append(binding)
        evidence = {'index': lane, 'group_identity': str(lane + 1),
                    'excitation_sha256': input_sha, 'output_sha256': output_sha,
                    'gpu_status': 'synthetic status', 'added_latency_samples': latency,
                    'deadline_met': True, 'fallback_blocks': 0, 'gpu_blocks': 32 + quanta}
        receipt['a2_lane_evidence'].append(evidence)
        observed['lanes'].append({key: evidence[key] if key in evidence else binding[key]
                                  for key in producer.LANE_FIELDS})
        audio_lanes.append({'index': lane, 'input_path': input_path, 'input_sha256': input_sha,
                            'output_path': output_path, 'output_sha256': output_sha})
        callbacks = []
        for i in range(count):
            scheduled = epoch + i * block * 1_000_000_000 // rate
            start = scheduled + 1000 + lane * 20_000
            end = start + 10000
            delivery = lambda gpu: dict(gpu_blocks=gpu, fallback_blocks=0, dropouts=0,
                                        protected_cpu_blocks=0, live=True, protected_audio=False)
            callbacks.append(dict(monotonic_start_ns=start, monotonic_end_ns=end,
                                  local_callback_index=i,
                                  outer_cycle_ns=scheduled + 500,
                                  start_mach_ticks=start,
                                  end_mach_ticks=end,
                                  host_time_ns=0,
                                  host_time_valid=False, position_samples=i * block,
                                  position_valid=True, steady_sample=0,
                                  steady_sample_valid=False, timing_discontinuity=False,
                                  rig_generation=77 + lane, frames=block,
                                  sample_rate_bits=struct.unpack('<Q', struct.pack('<d', float(rate)))[0],
                                  sample_rate=rate, realtime=True, discontinuity=False,
                                  before=delivery(32 + i * block * 48000 // (rate * 128)),
                                  after=delivery(32 + (i + 1) * block * 48000 // (rate * 128))))
        raws.append(dict(schema='tone3000.raw-a2-capture.v1', process_id=process_id,
                         instance_id=101 + lane, rig_generation=77 + lane, single_rig=True,
                         selected_child_index=binding['selected_child_index'], model_id=model,
                         model_sha256=producer.MODEL_SHA, calibration_id=cell['a2_calibration_record'],
                         worker_mode='realtime', added_latency_samples=latency, reported_pdc_samples=pdc,
                         earliest_ns=1, clock_domain='cxx_steady_clock_ns', schedule_valid=False,
                         sample_rate=rate, block_size=block, target_count=count,
                         callback_count=count, callbacks=callbacks))
    audio = dict(schema='tone3000.raw-live-audio.v1', encoding='f32le-interleaved-stereo',
                 lanes=audio_lanes)
    cycles = []
    for i in range(count):
        scheduled = epoch + i * block * 1_000_000_000 // rate
        cycles.append({'index': i, 'cycle_id': f'host-cycle-{i}', 'planned_start_ns': scheduled,
                       'members': [{'lane_index': lane, 'instance_id': raws[lane]['instance_id'],
                                    'local_callback_index': i,
                                    'observed_start_ns': raws[lane]['callbacks'][i]['monotonic_start_ns'],
                                    'observed_end_ns': raws[lane]['callbacks'][i]['monotonic_end_ns'],
                                    'steady_sample': raws[lane]['callbacks'][i]['steady_sample']
                                    if raws[lane]['callbacks'][i]['steady_sample_valid'] else None}
                                   for lane in range(width)]})
    schedule = dict(schema='tone3000.host-schedule.v1', source_kind=producer.FORMATS[fmt],
                    source_artifact_sha256='0' * 64, clock_domain='cxx_steady_clock_ns',
                    process_id=process_id, module_path=module, a2_session_id=cell['a2_session_id'],
                    host=cell['host'], format=fmt, sample_rate=rate, block_size=block,
                    callback_count=count, monotonic_epoch_ns=epoch, cycles=cycles)
    source = {key: value for key, value in schedule.items() if key != 'source_artifact_sha256'}
    source.update(schema='tone3000.host-dispatch-trace.v1', source_capture_id='synthetic-independent-source')
    source_sha = sha(raw_bytes(source))
    schedule['source_artifact_sha256'] = source_sha
    return receipt, observed, raws, schedule, source, audio, source_sha


def make_quad(root, case, source_pin):
    receipt, observed, raws, _, _, audio, _ = case
    count, block, rate = 512, 64, 48000
    # Generate the precise PCM16 source, including three trailing offset frames.
    frames = count * block + 3
    left, right = [0.125] * frames, [-0.25] * frames
    loaded_sha = source_pin
    heard = 0
    for i, lane in enumerate(audio['lanes']):
        gain, offset = ((1.0, 0), (-0.75, 1), (0.5, 2), (-0.25, 3))[i]
        payload = b''.join(struct.pack('<ff', left[j + offset] * gain,
                                       right[j + offset] * gain) for j in range(count * block))
        Path(lane['input_path']).write_bytes(payload)
        lane['input_sha256'] = sha(payload)
        receipt['a2_lane_evidence'][i]['excitation_sha256'] = lane['input_sha256']
        observed['lanes'][i]['excitation_sha256'] = lane['input_sha256']
    audio['mix_path'] = audio['lanes'][heard]['output_path']
    audio['mix_sha256'] = audio['lanes'][heard]['output_sha256']
    observed['cell']['rendered_output_sha256'] = audio['mix_sha256']
    receipt['rendered_output_sha256'] = audio['mix_sha256']
    first = raws[0]['callbacks'][0]['outer_cycle_ns']
    last = raws[0]['callbacks'][-1]['outer_cycle_ns']
    window_id = f'w-{observed["process_id"]}-{rate}-{first}-{last}'
    def write_lines(name, rows):
        path = root / name
        data = b''.join(raw_bytes(row) + b'\n' for row in rows)
        path.write_bytes(data)
        return path.name, sha(data)
    entries = []
    for j in range(count):
        row = raws[0]['callbacks'][j]
        entries.append(dict(index=j, observed_entry_steady_ns=row['outer_cycle_ns'],
                            heard_lane_index=heard,
                            observed_entry_mach_ticks=row['outer_cycle_ns'],
                            outer_exit_steady_ns=max(raw['callbacks'][j]['monotonic_end_ns'] for raw in raws) + 1000,
                            outer_exit_mach_ticks=max(raw['callbacks'][j]['end_mach_ticks'] for raw in raws) + 1000,
                            cycle_ns=row['outer_cycle_ns'], schedule_valid=False, frames=block,
                            host_time_ns=0, host_time_valid=False))
    entry_file, entry_sha = write_lines('callback-entry.jsonl', entries)
    lanes = []
    for i, raw in enumerate(raws):
        gain, offset = ((1.0, 0), (-0.75, 1), (0.5, 2), (-0.25, 3))[i]
        lane = dict(index=i, processor_id=raw['instance_id'], process_id=raw['process_id'],
                    path_gain=gain, path_offset_frames=offset,
                    window_id=window_id, first_outer_index=0, last_outer_index=count - 1,
                    channels=2, frames=count * block, model_id=raw['model_id'],
                    model_sha256=raw['model_sha256'], selected_child_index=raw['selected_child_index'],
                    added_latency_samples=raw['added_latency_samples'],
                    reported_latency_samples=raw['reported_pdc_samples'], single_rig=True,
                    window_callbacks=count, window_target=count,
                    initial_gpu_blocks=raw['callbacks'][0]['before']['gpu_blocks'],
                    final_gpu_blocks=raw['callbacks'][-1]['after']['gpu_blocks'])
        for role in ('input', 'output'):
            pcm = Path(audio['lanes'][i][f'{role}_path'])
            payload = pcm.read_bytes()
            wav = root / f'lane-{i}-{role}.wav'
            header = struct.pack('<4sI4s4sIHHIIHH4sI', b'RIFF', len(payload) + 36,
                                 b'WAVE', b'fmt ', 16, 3, 2, rate, rate * 8, 8, 32,
                                 b'data', len(payload))
            wav.write_bytes(header + payload)
            lane.update({f'{role}_f32le_file': pcm.name, f'{role}_f32le_sha256': sha(payload),
                         f'{role}_f32le_frames': count * block, f'{role}_f32le_channels': 2,
                         f'{role}_wav_file': wav.name, f'{role}_wav_sha256': sha(wav.read_bytes())})
        rows = []
        for j, row in enumerate(raw['callbacks']):
            rows.append(dict(lane=i, outer_index=j, cycle_ns=row['outer_cycle_ns'],
                             start_ns=row['monotonic_start_ns'], end_ns=row['monotonic_end_ns'],
                             since_cycle_entry_ns=row['monotonic_start_ns'] - row['outer_cycle_ns'],
                             start_mach_ticks=row['start_mach_ticks'], end_mach_ticks=row['end_mach_ticks'],
                             start_mach_ns=row['start_mach_ticks'], end_mach_ns=row['end_mach_ticks'],
                             host_time_ns=row['host_time_ns'], host_time_valid=row['host_time_valid'],
                             position=row['position_samples'], position_valid=row['position_valid'],
                             schedule_valid=False, rig_generation=row['rig_generation'],
                             sample_rate=row['sample_rate'], frames=row['frames'],
                             realtime=row['realtime'], discontinuity=row['discontinuity'],
                             before=row['before'], after=row['after']))
        lane['callbacks_file'], lane['callbacks_sha256'] = write_lines(f'lane-{i}-callbacks.jsonl', rows)
        lanes.append(lane)
    return dict(schema='tone3000.standalone-lane-evidence.v1', process_id=observed['process_id'],
                sample_rate=rate, block_size=block, fixture_sha256=loaded_sha,
                fixture_frames=frames, callback_count=count, frames=count * block, window_id=window_id,
                first_outer_index=0, last_outer_index=count - 1, first_cycle_ns=first,
                last_cycle_ns=last, complete=True, recorder_valid=True, windows_aligned=True,
                incomplete_reasons=[], clock=dict(mach_timebase_numer=1, mach_timebase_denom=1),
                callback_entry_file=entry_file, callback_entry_sha256=entry_sha,
                heard_lane_index=heard, launch_heard_lane_index=heard,
                observed_heard_lane_mask=1 << heard, heard_lane_fixed=True,
                heard_output_f32le_file=lanes[heard]['output_f32le_file'],
                heard_output_f32le_sha256=lanes[heard]['output_f32le_sha256'],
                lanes=lanes)

class QuadReplay(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.source = self.root / 'source.wav'
        with wave.open(str(self.source), 'wb') as output:
            output.setparams((2, 2, 48000, 0, 'NONE', ''))
            output.writeframes(struct.pack('<hh', 4096, -8192) * (512 * 64 + 3))
        self.source_pin = sha(self.source.read_bytes())
        self.case = case = make_case(self.root, self.source_pin)
        self.quad = make_quad(self.root, case, self.source_pin)
        self.receipt, obs, self.raws, schedule, source, audio, _ = case
        self.manifest = dict(schema=replay.SCHEMA, producer_sha256=replay.PRODUCER_SHA256,
                             observed_cell=self.save('observed', obs), audio_map=self.save('audio', audio),
                             schedule=self.save('schedule', schedule), source_trace=self.save('source', source),
                             fixture_source=dict(path=str(self.source), sha256=self.source_pin),
                             quad_evidence=self.save('lane-evidence', self.quad))
        capture = producer.produce(*case, replay.TOOLS, quad=self.quad, quad_root=self.root,
                                   fixture_source=self.source, expected_source_sha=self.source_pin)
        self.capture = json.loads(capture)
        self.item = dict(a2_capture_sha256=sha(capture))
        self.repin()

    def save(self, name, data):
        path = self.root / (name + '.json')
        payload = raw_bytes(data)
        path.write_bytes(payload)
        return dict(path=str(path), sha256=sha(payload))

    def repin(self):
        lanes = []
        for i, raw in enumerate(self.raws):
            (self.root / f'lane-{i}').mkdir(exist_ok=True)
            lanes.append(self.save(f'lane-{i}/raw', raw))
        self.manifest['raw_lanes'] = lanes
        self.repin_manifest()

    def repin_manifest(self):
        lanes = self.manifest['raw_lanes']
        ref = self.save('replay', self.manifest)
        self.item.update(a2_replay=ref['path'], a2_replay_sha256=ref['sha256'])
        self.receipt.update(a2_replay_sha256=ref['sha256'], a2_raw_lane_sha256=[r['sha256'] for r in lanes])

    def check(self):
        return replay.verify(self.receipt, self.item, read_json=gate.read_json,
                             read_regular_file=gate.read_regular_file, expected_source_sha=self.source_pin)

    def test_each_stored_raw_case_under_canonical_reference(self):
        from test_live_a2_replay import check_stored_raw_name

        for index, ref in enumerate(self.manifest['raw_lanes']):
            check_stored_raw_name(self, Path(ref['path']), index)
        self.assertEqual(self.check()['a2_raw_lane_sha256'], self.receipt['a2_raw_lane_sha256'])

    def test_each_quad_lane_requires_staged_raw_name(self):
        pins = self.receipt['a2_raw_lane_sha256']
        for index, ref in enumerate(self.manifest['raw_lanes']):
            with self.subTest(lane=index):
                staged = Path(ref['path'])
                native = self.root / f'lane-{index}-raw-a2.json'
                native.write_bytes(staged.read_bytes())
                self.assertEqual(sha(native.read_bytes()), pins[index])
                ref['path'] = str(native)
                self.repin_manifest()
                with self.assertRaisesRegex(ValueError, rf'raw lane {index} requires raw\.json'):
                    self.check()
                ref['path'] = str(staged)
        self.repin_manifest()
        self.assertEqual(self.check()['a2_raw_lane_sha256'], pins)

    def test_repinned_manifest_encodings_match_producer_and_replay(self):
        ref = self.manifest['quad_evidence']
        path = Path(ref['path'])
        text = raw_bytes(self.quad).decode('utf-8')
        for encoding in MANIFEST_ENCODINGS:
            with self.subTest(encoding=encoding):
                payload = text.encode(encoding)
                path.write_bytes(payload)
                ref['sha256'] = sha(payload)
                self.repin()
                # Only the manifest bytes and their enclosing pins change. Replay
                # must reproduce the original capture digest for every encoding.
                expected = producer.read_pinned(path, ref['sha256'], 'quad evidence', producer.private.REPLAY_LIMIT)
                self.assertEqual(expected, self.quad)
                self.assertEqual(self.check()['a2_replay_sha256'], self.item['a2_replay_sha256'])
                self.assertEqual(checker.check_manifest(self.root, 0, self.source), expected)

    def test_repinned_surrogate_bytes_in_manifest(self):
        ref = self.manifest['quad_evidence']
        path = Path(ref['path'])
        original = raw_bytes(self.quad).decode('utf-8')
        # A field unused by validation isolates the decoder from later checks.
        for encoding in MANIFEST_ENCODINGS:
            for code in (0xd800, 0xdbff, 0xdc00, 0xdfff):
                text = '{"unused":"' + chr(code) + '",' + original[1:]
                payload = text.encode(encoding, errors='surrogatepass')
                path.write_bytes(payload)
                ref['sha256'] = sha(payload)
                self.repin()
                for reader, operation in (
                        ('checker', lambda: checker.check_manifest(self.root, 0, self.source)),
                        ('producer', lambda: producer.read_pinned(path, ref['sha256'])),
                        ('replay', self.check)):
                    with self.subTest(encoding=encoding, code=code, reader=reader):
                        with self.assertRaisesRegex(ValueError, '^invalid (lane evidence JSON|JSON encoding)$'):
                            operation()

    def test_repinned_surrogate_bytes_in_callback_files(self):
        for owner, field in ((self.quad, 'callback_entry'), (self.quad['lanes'][2], 'callbacks')):
            path = self.root / owner[field + '_file']
            original = path.read_bytes()
            payload = b'{"unused":"\xed\xa0\x80",' + original[1:]
            path.write_bytes(payload)
            owner[field + '_sha256'] = sha(payload)
            self.repin_quad()
            for reader, operation in (
                    ('checker', lambda: checker.check_manifest(self.root, 0, self.source)),
                    ('producer', lambda: producer.quad_jsonl(
                        self.root, path.name, sha(payload), self.quad['callback_count'], {})),
                    ('replay', self.check)):
                with self.subTest(field=field, reader=reader):
                    with self.assertRaisesRegex(ValueError, '^invalid (lane evidence JSON|JSON encoding)$'):
                        operation()
            path.write_bytes(original)
            owner[field + '_sha256'] = sha(original)
            self.repin_quad()
            self.check()

    def test_quad_callback_rate_requires_native_integer(self):
        lane = self.quad['lanes'][2]
        path = self.root / lane['callbacks_file']
        rows = [json.loads(line) for line in path.read_bytes().splitlines()]
        for rate in (48000.0, True, 48000):
            with self.subTest(rate=rate):
                rows[17]['sample_rate'] = rate
                payload = b''.join(raw_bytes(row) + b'\n' for row in rows)
                path.write_bytes(payload)
                lane['callbacks_sha256'] = sha(payload)
                self.repin_quad()
                if type(rate) is int:
                    self.check()
                else:
                    with self.assertRaisesRegex(ValueError, 'quad lane callback'):
                        self.check()

    def test_quad_filenames_are_canonical_even_with_matching_bytes(self):
        lane = self.quad['lanes'][2]
        audio = self.case[5]
        for field in ('callback_entry_file', 'callbacks_file', 'input_wav_file', 'output_wav_file',
                      'input_f32le_file', 'output_f32le_file'):
            with self.subTest(field=field):
                owner = self.quad if field == 'callback_entry_file' else lane
                original = self.root / owner[field]
                renamed = original.with_name('other-' + original.name)
                for path in (renamed, original):
                    (original if path == renamed else renamed).rename(path)
                    owner[field] = path.name
                    if field.endswith('_f32le_file'):
                        audio['lanes'][2][field.split('_')[0] + '_path'] = str(path)
                        self.manifest['audio_map'] = self.save('audio', audio)
                    self.repin_quad()
                    if path == renamed:
                        with self.assertRaisesRegex(ValueError, 'canonical'):
                            self.check()
                    else:
                        self.check()

    def test_clean_full_quad(self):
        self.assertEqual(self.check()['a2_raw_lane_sha256'], self.receipt['a2_raw_lane_sha256'])

    def repin_quad(self):
        self.manifest['quad_evidence'] = self.save('lane-evidence', self.quad)
        self.repin()

    def repin_clocks(self, *, numer=1, denom=1, entry=None, exit=None):
        self.quad = make_quad(self.root, self.case, self.source_pin)
        self.quad['clock'].update(mach_timebase_numer=numer, mach_timebase_denom=denom)

        def edit(owner, key, change):
            path = self.root / owner[key + '_file']
            rows = [json.loads(line) for line in path.read_bytes().splitlines()]
            change(rows)
            data = b''.join(raw_bytes(row) + b'\n' for row in rows)
            path.write_bytes(data)
            owner[key + '_sha256'] = sha(data)

        def outer(rows):
            if entry is not None:
                rows[-1]['observed_entry_mach_ticks'] = entry
            if exit is not None:
                rows[-1]['outer_exit_mach_ticks'] = exit

        def convert(rows):
            for row in rows:
                for key in ('start_mach', 'end_mach'):
                    row[key + '_ns'] = row[key + '_ticks'] * numer // denom

        edit(self.quad, 'callback_entry', outer)
        if numer != denom:
            for lane in self.quad['lanes']:
                edit(lane, 'callbacks', convert)
        self.repin_quad()

    def test_repinned_quad_id_widths(self):
        receipt, observed, raws, schedule, source, _, _ = self.case
        maximum = (1 << 32) - 1
        for owner, processor, reason in ((maximum, maximum, None),
                                          (maximum + 1, maximum, 'invalid process ID'),
                                          (maximum, maximum + 1, 'invalid instance ID')):
            with self.subTest(owner=owner, processor=processor):
                for record in (receipt['loaded_module_identity'], observed, schedule, source,
                               self.capture, *raws, *receipt['a2_instance_bindings'], *self.capture['lanes']):
                    record['process_id'] = owner
                raws[-1]['instance_id'] = processor
                receipt['a2_instance_bindings'][-1]['processor_id'] = processor
                self.capture['lanes'][-1]['processor_id'] = processor
                for trace in (source, schedule):
                    for cycle in trace['cycles']:
                        cycle['members'][-1]['instance_id'] = processor
                ref = self.save('source', source)
                schedule['source_artifact_sha256'] = ref['sha256']
                self.manifest.update(source_trace=ref, schedule=self.save('schedule', schedule),
                                     observed_cell=self.save('observed', observed))
                self.item['a2_capture_sha256'] = sha(raw_bytes(self.capture) + b'\n')
                self.repin_clocks()
                if reason:
                    with self.assertRaisesRegex(ValueError, reason):
                        self.check()
                else:
                    self.check()

    def test_nonquad_exporter_id_widths(self):
        # Reuse the four synchronized lanes and their audio. Only a four-lane
        # Standalone recording uses the narrower recorder IDs.
        from copy import deepcopy
        maximum = (1 << 63) - 1
        for fmt, host, count in (("VST3", "reaper", 4), ("Standalone", "standalone", 1)):
            receipt, observed, raws, schedule, source, audio, _ = deepcopy(self.case)
            for record in (receipt, observed["cell"]):
                record.update(format=fmt, host=host, instance_count=count)
            for lanes in (raws, observed["lanes"], audio["lanes"], receipt["a2_instance_bindings"],
                          receipt["a2_lane_evidence"]):
                del lanes[count:]
            for binding in receipt["a2_instance_bindings"]:
                del binding["processor_id"], binding["process_id"]
            for trace in (schedule, source):
                trace.update(format=fmt, host=host, source_kind=producer.FORMATS[fmt])
                for cycle in trace["cycles"]:
                    del cycle["members"][count:]
            for owner, instance, reason in ((maximum, maximum, None),
                                            (maximum + 1, maximum, "invalid process ID"),
                                            (maximum, maximum + 1, "invalid instance ID")):
                with self.subTest(fmt=fmt, count=count, owner=owner, instance=instance):
                    for record in (receipt["loaded_module_identity"], observed, schedule, source, *raws):
                        record["process_id"] = owner
                    raws[-1]["instance_id"] = instance
                    for trace in (schedule, source):
                        for cycle in trace["cycles"]:
                            cycle["members"][-1]["instance_id"] = instance
                    pin = schedule["source_artifact_sha256"] = sha(raw_bytes(source))
                    args = (receipt, observed, raws, schedule, source, audio, pin, replay.TOOLS)
                    if reason:
                        with self.assertRaisesRegex(ValueError, reason):
                            producer.produce(*args, expected_source_sha=self.source_pin)
                    else:
                        capture = json.loads(producer.produce(*args, expected_source_sha=self.source_pin))
                        self.assertEqual(capture["process_id"], maximum)
                        self.assertEqual(len(capture["lanes"]), count)

    def test_quad_clock_fields_are_bounded_before_comparison(self):
        # Isolate the raw checker's inputs. The outer schedule and arm time also
        # pass earlier validation in produce(), so exercise their second use here.
        _, observed, raws, schedule, _, audio, _ = self.case
        cycles = schedule['cycles']
        cell = observed['cell']
        entries, lane = self.quad, self.quad['lanes'][0]

        def validate():
            buffers = producer.validate_audio(audio, observed['lanes'], cell, len(cycles))
            producer.validate_quad(self.quad, self.root, raws, audio, cell, observed, cycles, buffers,
                                   replay.TOOLS, self.source, None, None, None, self.source_pin)

        validate()
        for row, key, label in ((self.quad, 'first_cycle_ns', 'first quad cycle'),
                                (self.quad, 'last_cycle_ns', 'last quad cycle'),
                                (cycles[17], 'planned_start_ns', 'planned outer start'),
                                (raws[0], 'earliest_ns', 'quad arm time')):
            original = row[key]
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, 'invalid ' + label):
                row[key] = 1 << 64
                validate()
            row[key] = original

        for owner, prefix, index, key, label in (
                (entries, 'callback_entry', 0, 'observed_entry_steady_ns', 'first outer entry'),
                (entries, 'callback_entry', -1, 'observed_entry_steady_ns', 'last outer entry'),
                (entries, 'callback_entry', 17, 'observed_entry_steady_ns', 'outer entry'),
                (entries, 'callback_entry', 17, 'outer_exit_steady_ns', 'outer exit'),
                (entries, 'callback_entry', 17, 'observed_entry_mach_ticks', 'outer mach entry'),
                (entries, 'callback_entry', 17, 'outer_exit_mach_ticks', 'outer mach exit'),
                (lane, 'callbacks', 17, 'start_mach_ticks', 'quad lane mach start'),
                (lane, 'callbacks', 17, 'end_mach_ticks', 'quad lane mach end'),
                (lane, 'callbacks', 17, 'start_mach_ns', 'quad converted Mach start'),
                (lane, 'callbacks', 17, 'end_mach_ns', 'quad converted Mach end')):
            path = self.root / owner[prefix + '_file']
            original = path.read_bytes()
            lines = original.splitlines(keepends=True)
            row = json.loads(lines[index])
            row[key] = 1 << 64
            lines[index] = raw_bytes(row) + b'\n'
            data = b''.join(lines)
            path.write_bytes(data)
            owner[prefix + '_sha256'] = sha(data)
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, 'invalid ' + label):
                validate()
            path.write_bytes(original)
            owner[prefix + '_sha256'] = sha(original)

    def test_mach_numeric_limits(self):
        maximum = (1 << 64) - 1
        end = self.raws[-1]['callbacks'][-1]
        original = end['end_mach_ticks']
        for delta in (0, 1):
            for field in ('exit', 'lane', 'timebase', 'numer', 'denom', 'converted', 'outer conversion'):
                with self.subTest(field=field, delta=delta):
                    end['end_mach_ticks'] = original
                    # 3/2 maps these two consecutive ticks to UINT64_MAX and UINT64_MAX+1.
                    if field in ('exit', 'lane', 'converted', 'outer conversion'):
                        convert = field in ('converted', 'outer conversion')
                        tick = (maximum * 2 // 3 if convert else maximum) + delta
                        if field in ('lane', 'converted'):
                            end['end_mach_ticks'] = tick
                        # A 1/2 ratio isolates tick overflow from conversion overflow.
                        self.repin_clocks(numer=3 if convert else 1, denom=2, exit=tick)
                    else:
                        bound = (1 << 32) - 1
                        self.repin_clocks(numer=bound + (delta if field != 'denom' else 0),
                                          denom=bound + (delta if field != 'numer' else 0))
                    if delta:
                        with self.assertRaisesRegex(ValueError, 'mach|Mach'):
                            self.check()
                    else:
                        self.check()

    def test_mach_containment_and_duration(self):
        first = self.raws[0]['callbacks'][-1]
        last = self.raws[-1]['callbacks'][-1]
        start, end = first['start_mach_ticks'], last['end_mach_ticks']
        self.repin_clocks(entry=start, exit=end)
        self.check()
        for lower, upper in ((start + 1, end), (start, end - 1)):
            self.repin_clocks(entry=lower, exit=upper)
            with self.assertRaisesRegex(ValueError, 'same outer window'):
                self.check()
        last['end_mach_ticks'] = last['start_mach_ticks']
        self.repin_clocks()
        with self.assertRaisesRegex(ValueError, 'same-cycle lane clock'):
            self.check()

    def test_steady_lane_boundary(self):
        # Update both independent dispatch inputs and the raw + quad clocks.
        # The Mach intervals remain legal even in the steady-overlap case.
        _, _, raws, schedule, source, _, _ = self.case
        row = raws[1]['callbacks'][17]
        previous = raws[0]['callbacks'][17]['monotonic_end_ns']
        for delta in (0, -1):
            row['monotonic_start_ns'] = previous + delta
            for trace in (source, schedule):
                trace['cycles'][17]['members'][1]['observed_start_ns'] = previous + delta
            ref = self.save('source', source)
            schedule['source_artifact_sha256'] = ref['sha256']
            self.manifest.update(source_trace=ref, schedule=self.save('schedule', schedule))
            self.repin_clocks()
            trace = self.capture['lanes'][1]['callbacks'][17]
            trace.update(actual_start_ns=previous + delta,
                         start_delay_ns=previous + delta - trace['scheduled_start_ns'],
                         execution_ns=row['monotonic_end_ns'] - previous - delta)
            self.item['a2_capture_sha256'] = sha(raw_bytes(self.capture) + b'\n')
            if delta == 0:
                self.check()
            else:
                with self.assertRaisesRegex(ValueError, 'quad lanes overlapped'):
                    self.check()

    def test_phase_upper_bound_survives_callbacks(self):
        # 0,1 + 255 * (1,0) never returns to the first pair's phase.
        rows = self.raws[2]['callbacks']
        for i in range(2, len(rows), 2):
            rows[i]['after']['gpu_blocks'] += 1
            rows[i + 1]['before']['gpu_blocks'] += 1
        self.repin_clocks()
        with self.assertRaisesRegex(ValueError, 'continuous resampler phase'):
            self.check()

    def test_phase_lower_bound_survives_callbacks(self):
        # 1,0,0,1 + 254 * (0,1) requires forgetting the earlier lower bound.
        rows = self.raws[1]['callbacks']
        rows[0]['after']['gpu_blocks'] += 1
        rows[1]['before']['gpu_blocks'] += 1
        self.repin_clocks()
        with self.assertRaisesRegex(ValueError, 'continuous resampler phase'):
            self.check()

    def test_outer_mach_boundary(self):
        path = self.root / self.quad['callback_entry_file']
        rows = [json.loads(line) for line in path.read_bytes().splitlines()]
        for delta in (0, -1):
            rows[1]['observed_entry_mach_ticks'] = rows[0]['outer_exit_mach_ticks'] + delta
            data = b''.join(raw_bytes(row) + b'\n' for row in rows)
            path.write_bytes(data)
            self.quad['callback_entry_sha256'] = sha(data)
            self.repin_quad()
            if delta == 0:
                self.check()
            else:
                with self.assertRaisesRegex(ValueError, 'outer Mach'):
                    self.check()

    def test_lane_mach_boundary(self):
        # Preserve each raw/quad pair and converted ns. Steady time never changes.
        for i in (1, 2, 3):
            previous = self.raws[i - 1]['callbacks'][17]['end_mach_ticks']
            for delta in (0, -1):
                self.raws[i]['callbacks'][17]['start_mach_ticks'] = previous + delta
                self.quad = make_quad(self.root, self.case, self.source_pin)
                self.repin_quad()
                if delta == 0:
                    self.check()
                else:
                    with self.assertRaisesRegex(ValueError, 'lane Mach'):
                        self.check()
            self.raws[i]['callbacks'][17]['start_mach_ticks'] = previous

    def test_live_gpu_counter_bounds(self):
        # Shift every reading together. The pacing and total stay legal.
        def produce():
            return producer.produce(*self.case, replay.TOOLS, quad=self.quad, quad_root=self.root,
                                    fixture_source=self.source, expected_source_sha=self.source_pin)

        rows = self.raws[2]['callbacks']
        for final, message in (((1 << 63) - 1, None), (256, 'initial live GPU counter'),
                               (1 << 63, 'SDK sequence space'), (1 << 64, 'SDK sequence space')):
            with self.subTest(final=final):
                shift = final - rows[-1]['after']['gpu_blocks']
                for row in rows:
                    for edge in ('before', 'after'):
                        row[edge]['gpu_blocks'] += shift
                self.assertEqual(rows[0]['before']['gpu_blocks'], final - 256)
                self.receipt['a2_lane_evidence'][2]['gpu_blocks'] = final
                self.quad = make_quad(self.root, self.case, self.source_pin)
                if message:
                    with self.assertRaisesRegex(ValueError, message):
                        produce()
                else:
                    self.item['a2_capture_sha256'] = sha(produce())
                    self.repin_quad()
                    self.check()

    def test_fixture_executes_only_checked_bytes(self):
        checked = b'sentinel = 7319\n'
        with mock.patch.object(producer, 'FIXTURE_TOOL_SHA256', sha(checked)), \
                mock.patch.object(producer.private, 'bounded', return_value=checked) as read:
            module = producer.fixture_tool()
        read.assert_called_once_with(replay.TOOLS / 'derive_live_fixture.py', producer.private.CODE_LIMIT,
                                     'fixture helper')
        self.assertEqual(module.sentinel, 7319)

    def test_quad_reads_once_with_size_bound(self):
        path = self.root / self.quad['callback_entry_file']
        entry = path.stat()
        original = os.fdopen
        limits = []

        def inspect(fd, *args, **kwargs):
            stream = original(fd, *args, **kwargs)
            if os.path.samestat(os.fstat(fd), entry):
                read = stream.read

                def recorded(limit=-1):
                    limits.append(limit)
                    return read(limit)
                stream.read = recorded
            return stream

        with mock.patch.object(os, 'fdopen', inspect), \
                mock.patch.object(Path, 'read_bytes', side_effect=AssertionError('unbounded reopen')):
            self.check()
        self.assertEqual(limits, [entry.st_size + 1])

    def test_missing_or_changed_sibling_is_refused(self):
        module = replay.load_producer(gate.read_regular_file)
        module.__file__ = str(self.root / 'produce_live_a2_capture.py')
        with self.assertRaisesRegex(ValueError, 'physical fixture helper'):
            module.fixture_tool()
        (self.root / 'derive_live_fixture.py').write_text('raise AssertionError("must not run")')
        with self.assertRaisesRegex(ValueError, 'fixture helper SHA-256 mismatch'):
            module.fixture_tool()

    def test_full_quad_ignores_ambient_fixture_module(self):
        old = sys.modules.get('derive_live_fixture')
        sys.modules['derive_live_fixture'] = None
        try:
            result = self.check()
        finally:
            if old is None:
                del sys.modules['derive_live_fixture']
            else:
                sys.modules['derive_live_fixture'] = old
        self.assertEqual(len(set(result['a2_raw_lane_sha256'])), 4)
        self.assertEqual(result['a2_producer_sha256'], replay.PRODUCER_SHA256)

    def test_distinct_files_with_duplicate_lane_bytes(self):
        self.raws[3] = self.raws[2]
        self.repin()
        with self.assertRaisesRegex(ValueError, 'reused A2 raw lane pin'):
            self.check()

    def test_spliced_phase_at_48k_64(self):
        # 0,1,1,0 has individually legal steps and prefixes but cannot result
        # from one phase. Keep quad rows and all raw pins consistent.
        rows = self.raws[3]['callbacks']
        lane = self.quad['lanes'][3]
        path = self.root / lane['callbacks_file']
        lines = [json.loads(line) for line in path.read_bytes().splitlines()]
        for trace in (rows, lines):
            trace[2]['after']['gpu_blocks'] += 1
            trace[3]['before']['gpu_blocks'] += 1
        data = b''.join(raw_bytes(line) + b'\n' for line in lines)
        path.write_bytes(data)
        lane['callbacks_sha256'] = sha(data)
        self.repin_quad()
        with self.assertRaisesRegex(ValueError, 'continuous resampler phase'):
            self.check()

    def test_oversized_quad_callback_file(self):
        path = self.root / self.quad['callback_entry_file']
        with path.open('ab') as out:
            out.truncate(3 * 1024 * 1024)
        self.quad['callback_entry_sha256'] = sha(path.read_bytes())
        self.repin_quad()
        original = os.open

        def reject_open(name, *args, **kwargs):
            self.assertNotEqual(Path(name).name, path.name, 'oversized evidence opened')
            return original(name, *args, **kwargs)

        with mock.patch.object(os, 'open', reject_open), \
                mock.patch.object(Path, 'read_bytes', side_effect=AssertionError('unbounded read')), \
                self.assertRaisesRegex(ValueError, 'quad evidence exceeds size limit'):
            self.check()


if __name__ == '__main__':
    unittest.main()
