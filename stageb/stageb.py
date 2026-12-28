"""Driver of the stage B checks: one editor under Xvfb, driven by MCP and the mouse.

Environment: SNK_EDITOR (the editor binary), SNK_OUT (screenshots, logs, project copies), DISPLAY (a running Xvfb
1600x1000). SNK_REPO defaults to the repository the sources are taken from.
"""
import atexit, base64, hashlib, json, os, pathlib, queue, re, shutil, subprocess, sys, threading, time
import numpy
from PIL import Image

REPO = pathlib.Path(os.environ.get('SNK_REPO', '/home/user/OpenGL_Engine'))
EDITOR = os.environ['SNK_EDITOR']
OUT = pathlib.Path(os.environ['SNK_OUT'])
HERE = pathlib.Path(__file__).parent
ENV = dict(os.environ, DISPLAY=os.environ.get('DISPLAY', ':99'), LIBGL_ALWAYS_SOFTWARE='1')
ITEM = re.compile(r"item (\S+) '(.*)' (?:center (-?\d+) (-?\d+) size|(hidden|ambiguous))")
POLICY = {'commands': {name: 'allow' for name in (
    'play.start', 'play.stop', 'file.import_model', 'asset.copy_import_files', 'file.new', 'file.open', 'file.save', 'editor.save',
    'desc.write', 'project.migrate', 'project.migrate_rollback')}}


def project(name, source=None):
    """A fresh copy of a project: a folder, or `<git ref>:<path>` of the repository."""
    target = OUT / name
    shutil.rmtree(target, ignore_errors=True)
    source = source or 'projects/sandbox'
    if ':' in source:
        ref, path = source.split(':', 1)
        target.mkdir(parents=True)
        archive = subprocess.Popen(['git', '-C', str(REPO), 'archive', ref, path], stdout=subprocess.PIPE)
        subprocess.check_call(['tar', '-x', '-C', str(target), '--strip-components', str(len(path.split('/')))], stdin=archive.stdout)
    else:
        shutil.copytree(REPO / source, target)
    return target


def tree_hashes(root):
    """sha256 of every file of a project that the editor does not keep for itself."""
    out = {}
    for path in sorted(pathlib.Path(root).rglob('*')):
        relative = path.relative_to(root).as_posix()
        if path.is_file() and not relative.startswith(('.cache/', '.snk/', 'build/', 'code/build/')):
            out[relative] = hashlib.sha256(path.read_bytes()).hexdigest()
    return out


class Editor:
    def __init__(self, project_dir, name, extra=(), allow_mismatch=True):
        self.dir = OUT / name
        self.dir.mkdir(parents=True, exist_ok=True)
        policy = self.dir / 'policy.json'
        policy.write_text(json.dumps(POLICY))
        self.items, self.answers, self.next_id = {}, queue.Queue(), 0
        self.log = self.dir / 'editor.log'
        args = [EDITOR, '--mcp-stdio', '--project', str(project_dir), '--trust-project', *(['--allow-engine-version-mismatch'] if allow_mismatch else []),
                '--agent-policy', str(policy), '--set', 'editor/ui_probe', 'true', *extra]
        self.process = subprocess.Popen(args, env=ENV, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(self.log, 'wb'))
        atexit.register(self.close)  # a failed step must not leave its editor eating the processor
        threading.Thread(target=self._read, daemon=True).start()
        self._request('initialize', {'protocolVersion': '2025-06-18', 'capabilities': {}, 'clientInfo': {'name': 'stageb', 'version': '1'}})
        self._send({'jsonrpc': '2.0', 'method': 'notifications/initialized'})
        time.sleep(8)
        window = self._x('search', '--onlyvisible', '--name', '.').split()[-1]
        self._x('windowmove', window, '0', '0')
        self._x('windowsize', window, '1600', '1000')
        time.sleep(3)

    def _read(self):
        for line in self.process.stdout:
            self.answers.put(json.loads(line))

    def _send(self, message):
        self.process.stdin.write((json.dumps(message) + '\n').encode())
        self.process.stdin.flush()

    def _request(self, method, params, timeout=120):
        self.next_id += 1
        self._send({'jsonrpc': '2.0', 'id': self.next_id, 'method': method, 'params': params})
        end = time.time() + timeout
        while True:
            answer = self.answers.get(timeout=max(0.1, end - time.time()))
            if answer.get('id') == self.next_id:
                return answer.get('result', answer.get('error'))

    def call(self, tool, **arguments):
        result = self._request('tools/call', {'name': tool.replace('.', '_'), 'arguments': arguments})
        value = result.get('structuredContent', result)
        print(tool, json.dumps(arguments)[:200], '->', json.dumps(value)[:600], flush=True)
        return value

    def confirmed(self, tool, **arguments):
        """A call the person has to allow: presses "Разрешить один раз" of every question it asks."""
        answer = []
        thread = threading.Thread(target=lambda: answer.append(self.call(tool, **arguments)))
        thread.start()
        while thread.is_alive():
            time.sleep(3)
            self.move(5, 995)  # a hovered button looks different
            found = self._find(HERE / 'allow.png')
            if found and thread.is_alive():
                self.shot(f'question_{tool}')
                self.click(*found)
        return answer[0]

    def _find(self, template):
        """The centre of `template` in the right half of the screen, or None."""
        screen = numpy.asarray(Image.open(self.shot('screen')).convert('L'), dtype=numpy.int16)[:, 700:]
        wanted = numpy.asarray(Image.open(template).convert('L'), dtype=numpy.int16)
        height, width = wanted.shape
        row, column = numpy.unravel_index(numpy.argmax(wanted > wanted.mean() + 60), wanted.shape)
        bright = screen[row:screen.shape[0] - height + row, column:screen.shape[1] - width + column] > wanted.mean() + 60
        for y, x in zip(*numpy.nonzero(bright)):
            if numpy.abs(screen[y:y + height, x:x + width] - wanted).mean() < 6:
                return int(x + 700 + width // 2), int(y + height // 2)
        return None

    def capture(self, viewport, name):
        result = self._request('tools/call', {'name': 'viewport_capture', 'arguments': {'viewport': viewport}})
        image = next((part for part in result['content'] if part['type'] == 'image'), None)
        if image is None:
            raise RuntimeError(f'no capture of {viewport}: {json.dumps(result)[:600]}')
        path = self.dir / f'{name}.png'
        path.write_bytes(base64.b64decode(image['data']))
        print('capture', path, flush=True)
        return path

    def names(self):
        """The names of the nodes of the active world."""
        return [node['name'] for node in self.call('scene_query')['items']]

    def tools(self):
        return [tool['name'] for tool in self._request('tools/list', {})['tools']]

    def _x(self, *arguments):
        return subprocess.run(['xdotool', *arguments], env=ENV, capture_output=True, text=True).stdout

    def move(self, x, y):
        self._x('mousemove', str(x), str(y))
        time.sleep(0.4)

    def click(self, x, y, button=1, wait=1.5):
        self.move(x, y)
        self._x('mousedown', str(button))
        time.sleep(0.6)  # a slow software renderer must see the button down
        self._x('mouseup', str(button))
        time.sleep(wait)

    def drag(self, start, end, wait=1.5):
        self.move(*start)
        self._x('mousedown', '1')
        time.sleep(0.6)
        self.move(*end)
        time.sleep(0.6)
        self._x('mouseup', '1')
        time.sleep(wait)

    def search_asset(self, text):
        """Types into the Asset Browser's search, which lists the matching files whatever their folder."""
        self.click_item('asset_browser_search', 'search')
        self.key('ctrl+a', 0.5)
        self.type(text, 3)

    def double_click_item(self, area, name, wait=2.0):
        self.double_click(*self.item(area, name), wait=wait)

    def double_click(self, x, y, wait=2.0):
        self.move(x, y)
        self._x('click', '--repeat', '2', '--delay', '80', '1')
        time.sleep(wait)

    def key(self, keys, wait=1.0):
        if keys.startswith('ctrl+'):  # pressed in one go, the modifier is lost on a slow frame
            self._x('keydown', 'ctrl')
            time.sleep(0.5)
            self._x('key', keys[5:])
            time.sleep(0.5)
            self._x('keyup', 'ctrl')
        else:
            self._x('key', keys)
        time.sleep(wait)

    def type(self, text, wait=1.0):
        self._x('type', '--delay', '40', text)
        time.sleep(wait)

    def item(self, area, name, timeout=15):
        """The centre of a probed item (asset_browser, asset_browser_menu, hierarchy, hierarchy_menu, menu, viewport_toolbar)."""
        end = time.time() + timeout
        while time.time() < end:
            for found in ITEM.finditer(self.log.read_text(errors='replace')):
                self.items[found[1], found[2]] = None if found[5] else (int(found[3]), int(found[4]))
            if self.items.get((area, name)):
                return self.items[area, name]
            time.sleep(0.5)
        self.shot('missing_item')
        raise RuntimeError(f'no visible item {area} {name!r}; see {self.dir}/missing_item.png and {self.log}')

    def click_item(self, area, name, button=1, wait=1.5):
        self.click(*self.item(area, name), button=button, wait=wait)

    def shot(self, name):
        path = self.dir / f'{name}.png'
        subprocess.check_call(['import', '-window', 'root', str(path)], env=ENV)
        print('shot', path, flush=True)
        return path

    def wait_log(self, pattern, timeout=60):
        end = time.time() + timeout
        while time.time() < end:
            found = re.search(pattern, self.log.read_text(errors='replace'))
            if found:
                return found[0]
            time.sleep(1)
        raise RuntimeError(f'no log line {pattern!r}')

    def close(self):
        if self.process.poll() is not None:
            return
        self.process.stdin.close()
        try:
            self.process.wait(20)
        except subprocess.TimeoutExpired:
            self.process.kill()


def check(condition, what):
    print(('OK   ' if condition else 'FAIL ') + what, flush=True)
    if not condition:
        check.failed = True


check.failed = False
