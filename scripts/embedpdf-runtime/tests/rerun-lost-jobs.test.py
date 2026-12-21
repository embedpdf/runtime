#!/usr/bin/env python3
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

"""Checks rerun-lost-jobs.py against recorded attempts of release-libpdfium.yml.

The records in rerun-lost-jobs/ are real attempts read from the GitHub API,
trimmed to the fields the script reads (each says which run and attempt), and
a few made from them, named synthetic-*, for cases no run has shown: a job that
hit its time limit, a lost job next to a failed one, a lost job without its
note, a newer attempt, another workflow. It reads no network.

Usage: scripts/embedpdf-runtime/tests/rerun-lost-jobs.test.py
"""

import importlib.util
import json
import os
import subprocess
import sys

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(TESTS_DIR, '..', 'rerun-lost-jobs.py')
RECORDS = os.path.join(TESTS_DIR, 'rerun-lost-jobs')

spec = importlib.util.spec_from_file_location('rerun_lost_jobs', SCRIPT)
rerun_lost_jobs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rerun_lost_jobs)

MAX_ATTEMPT = 4

# Record, attempt, re-run or not, the jobs that never got a runner, and words
# the answer must hold.
CASES = [
    ('48090084637-1', 1, False, [], 'not a cancelled one'),
    ('48090084637-2', 2, True, ['Build darwin-arm64'], 'as attempt 3'),
    ('48090084637-3', 3, True, ['Package XCFramework'], 'as attempt 4'),
    ('48090084637-4', 4, False, ['Package XCFramework'], 'end with attempt 4'),
    ('48090084637-7', 7, False, [], 'It passed'),
    ('48402788892-1', 1, True, ['Build darwin-arm64'], 'as attempt 2'),
    ('48177910370-1', 1, False, [], 'It passed'),
    ('48038782675-1', 1, True, ['Build darwin-x64'], 'as attempt 2'),
    ('48038782675-2', 2, False, [], 'another reason'),
    ('48049427904-1', 1, True, ['Build darwin-arm64', 'Build ios-sim-arm64'],
     'as attempt 2'),
    ('48399796089-1', 1, False, [], 'not a cancelled one'),
    ('41320658066-1', 1, False, [], 'another reason'),
    ('synthetic-time-limit', 1, False, [], 'another reason'),
    ('synthetic-lost-and-failed', 1, False, ['Build darwin-arm64'],
     'another reason'),
    ('synthetic-cancelled-without-note', 1, False, [], 'another reason'),
    ('synthetic-newer-attempt', 2, False, [], 'no longer the latest'),
    ('synthetic-other-workflow', 1, False, [], 'nothing to do'),
]

failures = 0


def fail(message):
  global failures
  print(f'FAIL: {message}', file=sys.stderr)
  failures += 1


def load(name):
  with open(os.path.join(RECORDS, name + '.json')) as f:
    return json.load(f)


def no_runner(lines):
  prefix = '  no runner: '
  return [
      json.loads(line[len(prefix):])
      for line in lines
      if line.startswith(prefix)
  ]


def command_line(*args):
  record = os.path.join(RECORDS, '48402788892-1.json')
  return subprocess.run(
      [sys.executable, SCRIPT, '--record', record, '--attempt', '1'] +
      list(args),
      capture_output=True,
      text=True,
      env={'PATH': os.environ.get('PATH', '')})


# Every record, with the bound the workflow passes.
for name, attempt, want, want_lost, words in CASES:
  rerun, lines = rerun_lost_jobs.decide(load(name), attempt, MAX_ATTEMPT)
  if rerun != want:
    fail(f'{name}: re-run {rerun}, expected {want}: {lines}')
  if no_runner(lines) != want_lost:
    fail(f'{name}: no runner {no_runner(lines)}, expected {want_lost}')
  if words not in lines[-1]:
    fail(f'{name}: answer {lines[-1]!r} does not say {words!r}')
  print(f'{name}: {"re-run" if rerun else "leave it"}: {lines[-1]}')

# The attempt is the latest but has not ended (a person re-ran a job of it).
record = load('48402788892-1')
record['run'] = dict(record['run'], status='in_progress')
rerun, lines = rerun_lost_jobs.decide(record, 1, MAX_ATTEMPT)
if rerun or 'has not ended' not in lines[-1]:
  fail(f'an attempt that has not ended: {rerun}, {lines}')

# Every record is in the table.
names = sorted(
    f[:-len('.json')] for f in os.listdir(RECORDS) if f.endswith('.json'))
if names != sorted(case[0] for case in CASES):
  fail(f'records without a case, or cases without a record: {names}')

# The bound: the same lost job, below it and at it.
record = load('48090084637-2')
for max_attempt, want in ((3, True), (2, False), (1, False)):
  rerun, lines = rerun_lost_jobs.decide(record, 2, max_attempt)
  if rerun != want:
    fail(f'attempt 2, --max-attempt {max_attempt}: re-run {rerun}, '
         f'expected {want}')


class StandIn:
  """The API, from a record: 8 jobs a page."""

  def __init__(self, record):
    self.record = record
    self.paths = []

  def get(self, path):
    self.paths.append(path)
    run_id = self.record['run']['id']
    if path == f'actions/runs/{run_id}':
      return self.record['run']
    if path.startswith(f'actions/runs/{run_id}/attempts/1/jobs?'):
      page = int(path.rsplit('page=', 1)[1])
      jobs = self.record['jobs']
      return {'total_count': len(jobs), 'jobs': jobs[(page - 1) * 8:page * 8]}
    if path.startswith('check-runs/'):
      return self.record['annotations'][path.split('/')[1]]
    raise AssertionError(path)


# Reading a run: every page of jobs, and annotations only for the jobs
# cancelled before any step.
stand_in = StandIn(load('48402788892-1'))
read = rerun_lost_jobs.read_record(stand_in, 48402788892, 1)
want_names = [j['name'] for j in stand_in.record['jobs']]
if [j['name'] for j in read['jobs']] != want_names:
  fail(f'read_record: read {len(read["jobs"])} of {len(want_names)} jobs')
notes = [p for p in stand_in.paths if p.startswith('check-runs/')]
if notes != ['check-runs/148671048951/annotations?per_page=100']:
  fail(f'read_record: annotations read {notes}')
if rerun_lost_jobs.decide(read, 1, MAX_ATTEMPT)[0] is not True:
  fail('read_record: what it read does not answer re-run')

# A newer attempt: the jobs are not read at all.
stand_in = StandIn(load('48402788892-1'))
stand_in.record['run'] = dict(stand_in.record['run'],
                              run_attempt=2,
                              status='queued')
read = rerun_lost_jobs.read_record(stand_in, 48402788892, 1)
if stand_in.paths != ['actions/runs/48402788892'] or read['jobs']:
  fail(f'read_record on a newer attempt read {stand_in.paths}')

# The command line, from a record: the answer, exit status 0, no network
# (no token in its environment). --rerun with a record is refused.
done = command_line('--max-attempt', str(MAX_ATTEMPT))
if done.returncode != 0 or done.stdout.splitlines()[-1] != 'answer: re-run':
  fail(f'command line: exit {done.returncode}, {done.stdout!r}, '
       f'{done.stderr!r}')
done = command_line('--max-attempt', str(MAX_ATTEMPT), '--rerun')
if done.returncode != 2:
  fail(f'command line: --rerun with --record: exit {done.returncode}')

if failures:
  print(f'{failures} failure(s)', file=sys.stderr)
  sys.exit(1)
print(f'all {len(CASES)} records answer as expected')
