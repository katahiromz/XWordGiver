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
		value, dataset: { answer }, hidden: true,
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

function setup(answers, markAnswer) {
	const cells = answers.map(answer => element('', answer));
	cells.forEach(cell => { cell.parentElement = element(); });
	const markWord = markAnswer === undefined ? null : element('', markAnswer);
	const result = element();
	const check = element();
	const document = {
		querySelectorAll: () => cells,
		getElementById: id => ({ 'mark-word': markWord, 'check-result': result, check })[id],
	};
	vm.runInNewContext(script, { document });
	return { cells, markWord, result, check };
}

test('checking requires both the grid and the marked word, and follows edits', () => {
	const { cells, markWord, result, check } = setup(['ア', 'イ'], 'アイ');
	cells[0].value = 'あ';
	cells[1].value = 'ｲ';
	check.fire('click');
	assert.equal(result.hidden, true);
	assert.equal(markWord.classList.contains('wrong'), true);
	assert.equal(cells[0].value, 'ア');
	assert.equal(cells[1].value, 'イ');

	markWord.value = 'あい';
	markWord.fire('input');
	assert.equal(result.hidden, false);
	assert.equal(markWord.classList.contains('wrong'), false);

	cells[0].value = '';
	cells[0].fire('input');
	assert.equal(result.hidden, true);
	assert.equal(cells[0].classList.contains('wrong'), true);
	assert.equal(cells[0].parentElement.classList.contains('wrong'), true);
	cells[0].value = 'ア';
	cells[0].fire('compositionend');
	assert.equal(result.hidden, false);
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
	assert.equal(result.hidden, true);
});

test('an empty grid is not reported as solved', () => {
	const { result, check } = setup([], undefined);
	check.fire('click');
	assert.equal(result.hidden, true);
});
