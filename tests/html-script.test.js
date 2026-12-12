const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

const source = fs.readFileSync(path.join(__dirname, '../libxwg/file-io-2.cpp'), 'utf8');
const script = source.match(/static const char xg_html_script\[\] = R"XGHTML\(\n([\s\S]*?)\n\)XGHTML";/)[1];

function element(value = '', answer = '') {
	const listeners = {};
	const classes = new Set();
	return {
		value, dataset: { answer }, hidden: true, textContent: '',
		classList: {
			toggle(name, enabled) {
				if (enabled) classes.add(name);
				else classes.delete(name);
			},
			contains: name => classes.has(name),
		},
		addEventListener: (type, handler) => { listeners[type] = handler; },
		fire: (type, event = {}) => listeners[type](event),
	};
}

function setup(answers, markAnswer, positions = answers.map((_, x) => [x, 0])) {
	const cells = answers.map(answer => element('', answer));
	const markWord = markAnswer === undefined ? null : element('', markAnswer);
	const result = element();
	const check = element();
	const document = {
		documentElement: { lang: 'en' },
		activeElement: null,
		querySelectorAll: () => cells,
		getElementById: id => ({ 'mark-word': markWord, 'check-result': result, check })[id],
	};
	cells.forEach((cell, i) => {
		cell.parentElement = element();
		[cell.dataset.x, cell.dataset.y] = positions[i];
		cell.focus = () => {
			document.activeElement = cell;
			cell.fire('focus');
		};
		cell.select = () => { cell.selected = true; };
	});
	vm.runInNewContext(script, { document });
	return { cells, markWord, result, check, document };
}

test('checking requires both the grid and the marked word, and follows edits', () => {
	const { cells, markWord, result, check } = setup(['ア', 'イ'], 'アイ');
	cells[0].value = 'あ';
	cells[1].value = 'ｲ';
	check.fire('click');
	assert.equal(result.hidden, false);
	assert.equal(result.textContent, 'Not solved yet. Check the highlighted cells and try again.');
	assert.equal(markWord.classList.contains('wrong'), true);
	assert.equal(cells[0].value, 'ア');
	assert.equal(cells[1].value, 'イ');

	markWord.value = 'あい';
	markWord.fire('input');
	assert.equal(result.hidden, false);
	assert.equal(markWord.classList.contains('wrong'), false);

	cells[0].value = '';
	cells[0].fire('input');
	assert.equal(result.hidden, false);
	assert.equal(cells[0].classList.contains('wrong'), true);
	assert.equal(cells[0].parentElement.classList.contains('wrong'), true);
	cells[0].value = 'ア';
	cells[0].fire('compositionend');
	assert.equal(result.hidden, false);
	assert.equal(result.textContent, 'Congratulations!');
	assert.equal(cells[0].parentElement.classList.contains('wrong'), false);
});

test('a puzzle without a marked word checks only its cells', () => {
	const { cells, result, check } = setup(['A'], undefined);
	cells[0].value = 'a';
	cells[0].fire('input');
	assert.equal(result.hidden, true);
	check.fire('click');
	assert.equal(result.hidden, false);
	cells[0].value = 'B';
	cells[0].fire('input', { isComposing: true });
	assert.equal(result.hidden, false);
	cells[0].fire('compositionend');
	assert.equal(result.hidden, false);
});

test('an empty grid is not reported as solved', () => {
	const { result, check } = setup([], undefined);
	check.fire('click');
	assert.equal(result.hidden, true);
});

test('input advances across cells, skipping blocks and wrapping', () => {
	const { cells, document } = setup(['A', 'B', 'C'], undefined, [[0, 0], [2, 0], [0, 1]]);
	cells[0].focus();
	cells[0].fire('click');
	assert.equal(cells[0].selected, true);
	cells[0].value = 'a';
	cells[0].fire('input', { inputType: 'insertText' });
	assert.equal(cells[0].value, 'A');
	assert.equal(document.activeElement, cells[1]);
	assert.equal(cells[1].selected, true);
	cells[2].focus();
	cells[2].value = 'c';
	cells[2].fire('input', { inputType: 'insertText' });
	assert.equal(document.activeElement, cells[0]);
	cells[0].value = '';
	cells[0].fire('input', { inputType: 'deleteContentBackward' });
	assert.equal(document.activeElement, cells[0]);
});

test('tab navigation has one stop in the grid and focus selects the cell value', () => {
	const { cells } = setup(['A', 'B', 'C'], undefined);
	assert.deepEqual(cells.map(cell => cell.tabIndex), [0, -1, -1]);
	cells[1].value = 'B';
	cells[1].focus();
	assert.deepEqual(cells.map(cell => cell.tabIndex), [-1, 0, -1]);
	assert.equal(cells[1].selected, true);
});

test('Japanese answer-check feedback follows the document language', () => {
	const { cells, result, check, document } = setup(['ア'], undefined);
	document.documentElement.lang = 'ja';
	check.fire('click');
	assert.equal(result.hidden, false);
	assert.equal(result.textContent, 'まだ正解していません。色の付いたマスを確認してください。');
	cells[0].value = 'ア';
	cells[0].fire('input');
	assert.equal(result.textContent, '正解です！');
});

test('arrow keys select the feed direction without interfering with IME', () => {
	const { cells, document } = setup(['A', 'B', 'C', 'D'], undefined,
		[[0, 0], [1, 0], [0, 1], [1, 1]]);
	cells[0].focus();
	let prevented = false;
	cells[0].fire('keydown', { key: 'ArrowDown', preventDefault() { prevented = true; } });
	assert.equal(prevented, true);
	assert.equal(document.activeElement, cells[2]);
	cells[2].value = 'a';
	cells[2].fire('input', { inputType: 'insertText' });
	assert.equal(document.activeElement, cells[1]);
	cells[1].fire('keydown', { key: 'ArrowRight', isComposing: true });
	cells[1].value = 'b';
	cells[1].fire('input', { inputType: 'insertText' });
	assert.equal(document.activeElement, cells[3]);
});

test('IME commits and pasted text fill successive cells only once', () => {
	const { cells, document, check, result } = setup(['ア', 'イ', 'ウ'], undefined);
	cells[0].focus();
	cells[0].fire('compositionstart');
	cells[0].value = 'あい';
	cells[0].fire('input', { isComposing: true, inputType: 'insertCompositionText' });
	assert.equal(document.activeElement, cells[0]);
	cells[0].fire('compositionend', { data: 'あい' });
	assert.deepEqual(cells.map(c => c.value), ['ア', 'イ', '']);
	assert.equal(document.activeElement, cells[2]);
	cells[0].fire('input', { inputType: 'insertCompositionText' });
	assert.deepEqual(cells.map(c => c.value), ['ア', 'イ', '']);
	cells[2].value = 'う';
	cells[2].fire('input', { inputType: 'insertFromPaste' });
	check.fire('click');
	assert.equal(result.hidden, false);
});

test('a trailing IME input containing the full committed text does not feed twice', () => {
	const { cells, document } = setup(['ア', 'イ', 'ウ'], undefined);
	cells[0].focus();
	cells[0].fire('compositionstart');
	cells[0].value = 'あい';
	cells[0].fire('compositionend', { data: 'あい' });
	assert.deepEqual(cells.map(c => c.value), ['ア', 'イ', '']);
	cells[0].value = 'あい';
	cells[0].fire('input', { inputType: 'insertFromComposition' });
	assert.deepEqual(cells.map(c => c.value), ['ア', 'イ', '']);
	assert.equal(document.activeElement, cells[2]);
});

test('cancelled composition and marked-word input do not move focus', () => {
	const { cells, markWord, document } = setup(['A', 'B'], 'AB');
	cells[0].focus();
	cells[0].fire('compositionstart');
	cells[0].fire('compositionend', { data: '' });
	assert.equal(document.activeElement, cells[0]);
	markWord.value = 'ab';
	markWord.fire('input', { inputType: 'insertText' });
	assert.equal(markWord.value, 'AB');
	assert.equal(document.activeElement, cells[0]);
});

test('overflow is retained rather than discarded', () => {
	const { cells } = setup(['A', 'B'], undefined);
	cells[0].focus();
	cells[0].value = 'abcd';
	cells[0].fire('input', { inputType: 'insertFromPaste' });
	assert.deepEqual(cells.map(c => c.value), ['A', 'BCD']);
});
