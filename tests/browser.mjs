// The program of the browser, in Node: node tests/browser.mjs. First: build.ps1 browser-wasm.
import assert from 'node:assert/strict';
import create from '../artifacts/native/browser-wasm/program.js';

let output = '', requests = [], answer = null;
let input = new Uint8Array();
const decoder = new TextDecoder();
const host = {
	write: (isError, bytes) => { output += decoder.decode(bytes); },
	isTerminal: () => 0,
	progress() { },
	input(into) {
		const length = Math.min(into.length, input.length);
		into.set(input.subarray(0, length));
		input = input.subarray(length);
		return length;
	},
	open(method, address, body) {
		requests.push(`${method} ${address} ${body.length}`);
		return answer;
	},
	read: () => -1,
	reason: () => 'the test says no',
};
const module = await create({ host }), { FS } = module;

function git(code, ...args) {
	output = '';
	assert.equal(module.callMain(args), code, `git ${args.join(' ')}\n${output}`);
	return output;
}

FS.mkdirTree('/home/work/folder');
FS.chdir('/home/work');
git(0, 'config', '--global', 'user.name', 'Ada');
git(0, 'config', '--global', 'user.email', 'ada@example.com');
assert.equal(git(0, 'init'), 'Initialized empty Git repository in /home/work/.git/\n');
FS.writeFile('/home/work/folder/a.txt', 'one\n');
git(0, 'add', '.');
assert.match(git(0, 'commit', '-m', 'First: 你好'), /\[main \(root-commit\) \w{7}\] First: 你好\n 1 file changed, 1 insertion\(\+\)\n/);
FS.writeFile('/home/work/folder/a.txt', 'one\ntwo\n');
FS.chdir('/home/work/folder');
assert.equal(git(0, 'status', '-s'), ' M a.txt\n');
assert.match(git(0, 'diff'), /\+two\n$/);
input = new TextEncoder().encode('--- a/folder/a.txt\n+++ b/folder/a.txt\n@@ -1 +1,2 @@\n one\n+2\n');
git(0, 'apply', '--cached');
assert.equal(git(0, 'status', '-s'), 'MM a.txt\n');
answer = 404;
assert.match(git(128, 'clone', 'git@github.com:owner/name.git'), /fatal: the test says no\n$/);
assert.deepEqual(requests, ['GET https://github.com/owner/name.git/info/refs?service=git-upload-pack 0']);
for (let i = 0; i < 100; i++)
	git(0, 'status', '-s');
console.log('passed');
