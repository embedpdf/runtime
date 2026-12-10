#!/usr/bin/env python3
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

"""Re-run the jobs of a release run that never got a runner.

GitHub cancels some jobs before their first step when no runner takes them:
the job ends `cancelled`, with no steps and no runner, and its note reads "The
job was not acquired by Runner of type hosted even after multiple attempts".
That fails the attempt, though nothing in it failed. This script reads one
attempt of release-libpdfium.yml and re-runs its failed jobs when, and only
when:

- the attempt is the run's latest, it has ended, and it failed;
- at least one job was lost that way, and every other job passed or was
  skipped;
- the attempt is below --max-attempt.

In every other case it does nothing and says why: a job that failed, hit its
time limit or was cancelled after it started; a run a person cancelled (its
jobs that never started have no runner either, but the attempt is
`cancelled`); a run that passed; an attempt a newer one has replaced.

"Re-run failed jobs" re-runs the lost jobs and every job that needs them, with
the run's own inputs, as a person's re-run does. Each re-run's end starts the
calling workflow again (rerun-lost-jobs.yml), so the attempts it adds end at
--max-attempt.

It reads the run, the attempt's jobs, and the annotations of the jobs that
may be lost (GitHub's REST API, with GH_TOKEN or GITHUB_TOKEN). It prints job
names quoted, never other text from the run, and runs nothing from it.

Usage:
  rerun-lost-jobs.py --run-id ID --attempt N --max-attempt M [--rerun]
                     [--repo OWNER/NAME] [--save FILE]
  rerun-lost-jobs.py --record FILE --attempt N --max-attempt M

  --rerun    ask GitHub to re-run the failed jobs when the answer is yes.
             Without it the script only answers.
  --repo     default: $GITHUB_REPOSITORY.
  --save     write what it read, as a record for --record.
  --record   answer from a saved record ({run, jobs, annotations}, the API's
             own fields) instead of reading the API.

Exit status: 0 when it answered (yes or no), 1 when it could not read the run
or GitHub refused the re-run.
"""

import argparse
import json
import os
import sys
import time
import urllib.error
import urllib.request

WORKFLOW_PATH = '.github/workflows/release-libpdfium.yml'
NO_RUNNER = 'The job was not acquired by Runner'
PASSED = ('success', 'skipped', 'neutral')


def quoted(text):
  """Text from the run (a job name), safe to print: one line, in quotes."""
  return json.dumps(str(text))


def lost(job, annotations):
  """A job GitHub cancelled because no runner took it."""
  return (job.get('status') == 'completed' and
          job.get('conclusion') == 'cancelled' and not job.get('steps') and
          not job.get('runner_name') and any(
              note.get('message', '').startswith(NO_RUNNER)
              for note in annotations.get(str(job['id']), [])))


def may_be_lost(job):
  """The jobs whose annotations decide: cancelled before any step ran."""
  return job.get('conclusion') == 'cancelled' and not job.get('steps')


def decide(record, attempt, max_attempt):
  """Returns (rerun, lines): whether to re-run the failed jobs, and why."""
  run = record['run']
  jobs = record['jobs']
  annotations = record.get('annotations', {})
  lines = []
  if run.get('path') != WORKFLOW_PATH:
    return False, [f'not {WORKFLOW_PATH}: nothing to do']
  if run.get('run_attempt') != attempt:
    return False, [
        f'attempt {attempt} is no longer the latest: the run is at attempt '
        f'{run.get("run_attempt")}, {run.get("status")}. Nothing to do.'
    ]
  if run.get('status') != 'completed':
    return False, [
        f'attempt {attempt} has not ended: it is {run.get("status")}. '
        'Nothing to do.'
    ]
  conclusion = run.get('conclusion')
  lines.append(f'run {run.get("id")} attempt {attempt}: {conclusion}')
  if conclusion == 'success':
    return False, lines + ['It passed. Nothing to do.']
  if conclusion != 'failure':
    return False, lines + [
        f'Only a failed attempt is re-run, not a {conclusion} one. '
        'Nothing to do.'
    ]

  no_runner = []
  failed = []
  for job in jobs:
    if job.get('status') == 'completed' and job.get('conclusion') in PASSED:
      continue
    name = quoted(job.get('name'))
    if lost(job, annotations):
      no_runner.append(job)
      lines.append(f'  no runner: {name}')
    else:
      failed.append(job)
      end = job.get('conclusion') or job.get('status')
      steps = len(job.get('steps') or [])
      lines.append(f'  failed:    {name} ({end}, {steps} steps)')

  if failed:
    return False, lines + [
        f'{count(failed)} did not pass for another reason: '
        'not re-run automatically.'
    ]
  if not no_runner:
    return False, lines + [
        'No job failed and none lost its runner: not re-run automatically.'
    ]
  if attempt >= max_attempt:
    return False, lines + [
        f'{count(no_runner)} never got a runner, and automatic re-runs end '
        f'with attempt {max_attempt}. Re-run the failed jobs by hand.'
    ]
  return True, lines + [
      f'{count(no_runner)} never got a runner, and nothing else failed: '
      f're-running the failed jobs as attempt {attempt + 1} (automatic '
      f're-runs end with attempt {max_attempt}).'
  ]


def count(jobs):
  return '1 job' if len(jobs) == 1 else f'{len(jobs)} jobs'


class Api:

  def __init__(self, repo, token):
    self.base = os.environ.get('GITHUB_API_URL',
                               'https://api.github.com').rstrip('/')
    self.repo = repo
    self.token = token

  def call(self, method, path):
    request = urllib.request.Request(
        f'{self.base}/repos/{self.repo}/{path}', method=method)
    request.add_header('Accept', 'application/vnd.github+json')
    request.add_header('X-GitHub-Api-Version', '2022-11-28')
    request.add_header('User-Agent', 'rerun-lost-jobs')
    if self.token:
      request.add_header('Authorization', f'Bearer {self.token}')
    with urllib.request.urlopen(request, timeout=30) as response:
      body = response.read()
      return response.status, json.loads(body) if body else None

  def get(self, path):
    # A read that fails is retried: it is the network's trouble, not the run's.
    for wait in (5, 15, 45):
      try:
        return self.call('GET', path)[1]
      except (urllib.error.URLError, TimeoutError) as error:
        http = isinstance(error, urllib.error.HTTPError)
        if http and error.code < 500 and error.code != 429:
          raise
        print(f'read failed, trying again: {path}: {error}', file=sys.stderr)
        time.sleep(wait)
    return self.call('GET', path)[1]


def read_record(api, run_id, attempt):
  run = api.get(f'actions/runs/{run_id}')
  record = {'run': run, 'jobs': [], 'annotations': {}}
  if run.get('run_attempt') != attempt or run.get('status') != 'completed':
    return record
  page = 1
  while True:
    answer = api.get(f'actions/runs/{run_id}/attempts/{attempt}/jobs'
                     f'?per_page=100&page={page}')
    record['jobs'] += answer['jobs']
    if not answer['jobs'] or len(record['jobs']) >= answer['total_count']:
      break
    page += 1
  for job in record['jobs']:
    if may_be_lost(job):
      record['annotations'][str(job['id'])] = api.get(
          f'check-runs/{job["id"]}/annotations?per_page=100')
  return record


def main():
  parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
  parser.add_argument('--run-id', type=int)
  parser.add_argument('--attempt', type=int, required=True)
  parser.add_argument('--max-attempt', type=int, required=True)
  parser.add_argument('--rerun', action='store_true')
  parser.add_argument('--repo', default=os.environ.get('GITHUB_REPOSITORY'))
  parser.add_argument('--save')
  parser.add_argument('--record')
  args = parser.parse_args()
  if (args.record is None) == (args.run_id is None):
    parser.error('give --run-id or --record')
  if args.record and args.rerun:
    parser.error('--rerun needs --run-id: a record is only answered')

  api = None
  if args.record:
    with open(args.record) as f:
      record = json.load(f)
  else:
    if not args.repo:
      parser.error('give --repo, or set GITHUB_REPOSITORY')
    api = Api(args.repo,
              os.environ.get('GH_TOKEN') or os.environ.get('GITHUB_TOKEN'))
    try:
      record = read_record(api, args.run_id, args.attempt)
    except (urllib.error.URLError, TimeoutError, ValueError) as error:
      print(f'could not read run {args.run_id}: {error}', file=sys.stderr)
      return 1
    if args.save:
      with open(args.save, 'w') as f:
        json.dump(record, f, indent=1)

  rerun, lines = decide(record, args.attempt, args.max_attempt)
  for line in lines:
    print(line)
  if not rerun or not args.rerun:
    print('answer: re-run' if rerun else 'answer: leave it')
    return 0

  try:
    status, _ = api.call('POST',
                         f'actions/runs/{args.run_id}/rerun-failed-jobs')
  except urllib.error.HTTPError as error:
    try:
      message = json.loads(error.read()).get('message')
    except ValueError:
      message = None
    print(
        f'GitHub refused the re-run: HTTP {error.code} {quoted(message)}',
        file=sys.stderr)
    return 1
  except (urllib.error.URLError, TimeoutError) as error:
    print(f'the re-run request failed: {error}', file=sys.stderr)
    return 1
  print(f'answer: re-run (HTTP {status}): the failed jobs run again as '
        f'attempt {args.attempt + 1}')
  return 0


if __name__ == '__main__':
  sys.exit(main())
