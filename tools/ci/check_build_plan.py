#!/usr/bin/env python3
"""Runs the script of the job Plan (.github/workflows/build.yml) on a table of changes and checks which jobs it asks for.

    check_build_plan.py [--repo .]

The script itself is taken from the workflow and run by Node with a made-up GitHub, so the table tests what CI runs.
Needs PyYAML (check_requirements.txt) and Node.
"""
import argparse
import json
import subprocess
import sys
from pathlib import Path

import yaml

DEBUG, CLANG, PCH = 'Windows MSVC Debug', 'Linux Clang Debug', 'Windows MSVC Shared+PCH'
FAST_JOBS = [DEBUG, CLANG, 'Linux ASan+UBSan', 'Linux GCC no Assimp', 'Coverage (Linux GCC Debug)', 'Editor visual smoke (Linux)']
SOURCE, HEADER = 'core/engine/scene/scn_context.cpp', 'core/engine/scene/include/snk/scene/scn_context.h'

# What changed; the event and the PR; the jobs of the matrix, `fast` (the other fast jobs) and `abi` (Linux GCC Shared).
FAST, FAST_PCH = [DEBUG, CLANG], [DEBUG, CLANG, PCH]
CASES = [
    ('a source', [SOURCE], {}, FAST, True, False),
    ('a header alone', [HEADER], {}, FAST, True, True),
    ('an .hpp and an .inl', ['tests/a.hpp', 'core/b.inl'], {}, FAST, True, True),
    ('a header and CMake', [HEADER, 'core/engine/CMakeLists.txt'], {}, FAST_PCH, True, True),
    ('CMakeLists.txt at the top', ['CMakeLists.txt'], {}, FAST_PCH, True, True),
    ('a CMake module', ['cmake/SnkPch.cmake'], {}, FAST_PCH, True, True),
    ('the PCH itself', ['cmake/pch/snk_pch.h'], {}, FAST_PCH, True, True),
    ('a CMake template elsewhere', ['core/sdk/snake_sdkConfig.cmake.in'], {}, FAST_PCH, True, True),
    ('the presets', ['CMakePresets.json'], {}, FAST_PCH, True, True),
    ('a workflow', ['.github/workflows/nightly.yml'], {}, FAST_PCH, True, True),
    ('the project template', ['Editor/data/templates/projects/empty/project.snkproj'], {}, FAST, True, True),
    ('the check of two editors', ['tools/ci/check_two_editors.py'], {}, FAST, True, True),
    ('a CMake file renamed to a text', [{'filename': 'notes.txt', 'previous_filename': 'cmake/Old.cmake'}], {}, FAST_PCH, True, True),
    ('documents', ['docs/a/b.toon', 'README.md'], {}, [], False, False),
    ('a document and a source', ['docs/a.md', SOURCE], {}, FAST, True, False),
    ('3000 files, no header among those listed', [f'tests/data/{i}.txt' for i in range(3000)], {}, FAST_PCH, True, True),
    ('3000 documents: the rest is unknown', [f'docs/{i}.md' for i in range(3000)], {}, FAST_PCH, True, True),
    ('a draft with a header and CMake', [HEADER, 'CMakeLists.txt'], {'draft': True}, FAST, True, False),
    ('a draft by the event, ready by now', ['CMakeLists.txt'], {'draft_in_event': True}, FAST_PCH, True, True),
    ('a draft whose state cannot be read', ['CMakeLists.txt'], {'draft': None}, FAST_PCH, True, True),
    ('marked ready, the fast jobs passed: CMake', ['CMakeLists.txt'], {'ready': True, 'green': True}, [PCH], False, True),
    ('marked ready, the fast jobs passed: a header', [HEADER], {'ready': True, 'green': True}, [], False, True),
    ('marked ready, no green run', [HEADER], {'ready': True}, FAST, True, True),
    ('marked ready, green on another base', [HEADER], {'ready': True, 'green': True, 'old_base': True}, FAST, True, True),
    ('a push', None, {'event': 'push'}, FAST_PCH, True, True),
    ('by hand', None, {'event': 'workflow_dispatch'}, FAST_PCH, True, True),
]

HARNESS = r'''
const { script, cases, fast_jobs } = JSON.parse(require('fs').readFileSync(0, 'utf8'));
const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;
const run = new AsyncFunction('github', 'context', 'core', script);
const BASE = 'b'.repeat(40), OLD_BASE = 'c'.repeat(40), HEAD = 'd'.repeat(40);
async function plan({ files, options }) {
  const outputs = {};
  const core = { setOutput: (name, value) => { outputs[name] = value; }, info() {}, warning() {} };
  const pull_request = { number: 7, draft: options.draft_in_event ?? options.draft ?? false, head: { sha: HEAD } };
  const context = { eventName: options.event ?? 'pull_request', repo: {}, sha: 'e'.repeat(40), runId: 2,
    payload: { action: options.ready ? 'ready_for_review' : 'synchronize', pull_request } };
  const rest = {
    repos: { getCommit: async () => ({ data: { parents: [{ sha: BASE }] } }) },
    pulls: { listFiles: 'files', get: async () => {
      if (options.draft === null) throw new Error('unreadable');
      return { data: { draft: options.draft ?? false } };
    } },
    actions: { getWorkflowRun: async () => ({ data: { workflow_id: 1 } }), listWorkflowRuns: 'runs', listJobsForWorkflowRun: 'jobs' },
  };
  const pages = {
    files: files?.map(file => typeof file === 'string' ? { filename: file } : file),
    runs: options.green ? [{ id: 1, html_url: '', pull_requests: [{ number: 7 }] }] : [],
    jobs: [{ name: `Base ${options.old_base ? OLD_BASE : BASE}`, conclusion: 'success' }, ...fast_jobs.map(name => ({ name, conclusion: 'success' }))],
  };
  await run({ rest, paginate: async what => pages[what] }, context, core);
  return outputs;
}
(async () => console.log(JSON.stringify(await Promise.all(cases.map(plan)))))();
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--repo', default='.')
    repo = Path(parser.parse_args().repo)
    workflow = yaml.safe_load((repo / '.github/workflows/build.yml').read_text(encoding='utf-8'))
    script = next(step for step in workflow['jobs']['plan']['steps'] if step.get('id') == 'plan')['with']['script']
    asked = {'script': script, 'fast_jobs': FAST_JOBS, 'cases': [{'files': files, 'options': options} for _, files, options, *_ in CASES]}
    ran = subprocess.run(['node', '-e', HARNESS], input=json.dumps(asked), capture_output=True, text=True, check=False)
    if ran.returncode != 0:
        print(f'::error::the script of Plan failed: {ran.stderr}')
        return 1
    wrong = 0
    for (what, _, _, jobs, fast, abi), outputs in zip(CASES, json.loads(ran.stdout), strict=True):
        got = ([job['name'] for job in json.loads(outputs['build_matrix'])], outputs['fast'] == 'true', outputs['abi'] == 'true')
        if got != (jobs, fast, abi):
            wrong += 1
            print(f'::error::Plan, {what}: matrix, fast, abi are {got}, expected {(jobs, fast, abi)}')
    if not wrong:
        print(f'check_build_plan: {len(CASES)} changes ask for the jobs of the table')
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
