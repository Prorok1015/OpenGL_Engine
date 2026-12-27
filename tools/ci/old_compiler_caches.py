"""Deletes the compiler caches of main that a newer one has replaced (#2066). Runs only inside the job `old-caches` of
.github/workflows/build.yml, which holds a copy of this file and has no checkout: check_old_compiler_caches.py --write
puts the copy there, and Plan fails when the two differ. The job may write to Actions, so nothing but the two lists and
the one deletion below may be asked of the API; the same check guards that.
"""
import json
import os
import re
import time
import urllib.parse
import urllib.request

# The cache of a configuration and the job that stores it.
CONFIGS = {
    'v2-cc-ci-linux-gcc-debug': 'Linux GCC Shared',
    'v2-cc-ci-linux-coverage': 'Coverage (Linux GCC Debug)',
    'v2-cc-ci-linux-no-assimp': 'Linux GCC no Assimp',
    'v2-cc-ci-linux-asan': 'Linux ASan+UBSan',
    'v2-cc-ci-linux-clang-debug': 'Linux Clang Debug',
    'v2-cc-ci-windows-msvc-debug': 'Windows MSVC Debug',
}
LAST_JOB = 'CI summary'
MAIN = 'refs/heads/main'
POLL_SECONDS = 30
LIMIT_SECONDS = 170 * 60
FAILURES_IN_A_ROW = 10


def config_of(entry):
    """The configuration of a cache entry of main, None for every other entry."""
    match = re.fullmatch(r'(.+)-[0-9a-f]{40}', entry['key'])
    return match[1] if match and match[1] in CONFIGS and entry['ref'] == MAIN else None


def created(entry):
    seconds, _, fraction = entry['created_at'].rstrip('Z').partition('.')
    return seconds, fraction.ljust(9, '0')


def replaced(entries, config, sha):
    """The entries that the one stored by the commit `sha` replaces; None while that one is not in the list."""
    mine = [entry for entry in entries if config_of(entry) == config]
    new = [entry for entry in mine if entry['key'] == f'{config}-{sha}']
    if not new:
        return None
    first = min(map(created, new))
    return [entry for entry in mine if entry not in new and created(entry) < first]


def over(jobs, config):
    """Whether the run can no longer store the cache of `config`."""
    done = {job['name'] for job in jobs if job['status'] == 'completed'}
    return CONFIGS[config] in done or LAST_JOB in done


def warn(text):
    print(f'::warning title=Old compiler caches::{text}', flush=True)


def poll(api, waiting, jobs, entries, sha, dry_run):
    """Handles the configurations whose new entry is there, or will not come, and takes them out of `waiting`."""
    for config in list(waiting):
        old = replaced(entries, config, sha)
        if old is None:
            if over(jobs, config):
                print(f'{config}: this run stored none, the previous one stays', flush=True)
                waiting.remove(config)
            continue
        for entry in old:
            what = f"{entry['key']} ({(entry.get('size_in_bytes') or 0) / 2**20:.0f} MB, {entry['created_at']})"
            if dry_run:
                print(f'would delete {what}', flush=True)
                continue
            try:
                api.delete(entry)
                print(f'deleted {what}', flush=True)
            except Exception as error:
                warn(f'could not delete {what}: {error!r}')
        if not old:
            print(f'{config}: nothing older', flush=True)
        waiting.remove(config)


def watch(api, sha, dry_run, clock=time.monotonic, sleep=time.sleep):
    started = clock()
    waiting = list(CONFIGS)
    failures = 0
    while waiting:
        if clock() - started > LIMIT_SECONDS:
            warn('stopped by the time limit, still waiting for ' + ', '.join(waiting))
            return
        try:
            # The jobs first: a cache is stored before its job ends, so an ended job without one in the list has none.
            jobs = api.jobs()
            poll(api, waiting, jobs, api.caches(), sha, dry_run)
            failures = 0
        except Exception as error:
            failures += 1
            if failures == FAILURES_IN_A_ROW:
                warn(f'the API does not answer as expected, nothing more is deleted: {error!r}')
                return
        if waiting:
            sleep(POLL_SECONDS)


class NoRedirects(urllib.request.HTTPRedirectHandler):
    """urllib would send the token on to wherever a redirect points."""

    def redirect_request(self, *_):
        return None


class Api:
    def __init__(self, env):
        self.root = f"{env['GITHUB_API_URL']}/repos/{env['GITHUB_REPOSITORY']}"
        self.run = int(env['GITHUB_RUN_ID'])
        self.token = env['GH_TOKEN']
        self.http = urllib.request.build_opener(NoRedirects)

    def _ask(self, path, method='GET'):
        request = urllib.request.Request(self.root + path, method=method, headers={
            'Authorization': f'Bearer {self.token}', 'Accept': 'application/vnd.github+json', 'X-GitHub-Api-Version': '2022-11-28'})
        with self.http.open(request, timeout=30) as answer:
            return answer.read()

    def jobs(self):
        return json.loads(self._ask(f'/actions/runs/{self.run}/jobs?per_page=100'))['jobs']

    def caches(self):
        query = urllib.parse.urlencode({'key': 'v2-cc-ci-', 'ref': MAIN, 'sort': 'created_at', 'direction': 'desc', 'per_page': 100})
        return json.loads(self._ask(f'/actions/caches?{query}'))['actions_caches']

    def delete(self, entry):
        self._ask(f"/actions/caches/{int(entry['id'])}", 'DELETE')


def main(env):
    if env['GITHUB_REF'] != MAIN or env['GITHUB_EVENT_NAME'] != 'push':
        warn('not a push to main, nothing is deleted')
        return
    # A run of an old commit started again stores a cache newer than those of the commits after it.
    if env['GITHUB_RUN_ATTEMPT'] != '1':
        print('not the first attempt of this run, nothing is deleted')
        return
    watch(Api(env), env['GITHUB_SHA'], env['DRY_RUN'] != 'false')


if __name__ == '__main__':
    main(os.environ)
