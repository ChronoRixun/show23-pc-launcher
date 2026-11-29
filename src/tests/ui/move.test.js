const assert = require('node:assert/strict');
const { page, test } = require('./harness');

// Home's move card (app/move-view.js) against a fake backend that follows updater/launcher_move.cpp.
const available = {
    eligible: true, offline: false, state: 'available', version: '1.0.0-beta.1', size: 200 * 1024 * 1024,
    done: 0, total: 0, error: '', busy: '', top: 'Q:\\Games\\Show', exe: 'Q:\\Games\\Show\\show-pc.exe',
    folder: 'Q:\\Games\\Show\\show-pc', source: 'Q:\\Games\\Show\\show23-pc', requested: false, pid: 0
};

function open(overrides = {}) {
    const requests = [];
    const setup = {
        'get-settings': { playerName: 'Player', language: 'en', offline: false, channel: 'beta' },
        'get-startup': {},
        'get-show23': { ready: true, folder: 'Q:\\Install' },
        'get-launcher-update': { enabled: false },
        'get-move-to-show-pc': { ...available, state: 'idle', version: '', size: 0 },
        'check-move-to-show-pc': { ...available, state: 'checking', version: '', size: 0 },
        ...overrides
    };
    const view = page({
        scripts: ['core/i18n.js', 'core/focus-nav.js', 'app/mods-view.js', 'app/launcher-update.js',
                  'app/move-view.js', 'app/main.js'],
        backend: { handle(command, payload) {
            requests.push({ command, payload });
            const reply = setup[command];
            return typeof reply === 'function' ? reply(requests, payload) : (reply ?? null);
        } }
    });
    const id = name => view.document.getElementById(name);
    return { ...view, requests, setup, id, sent: name => requests.filter(item => item.command === name).length };
}

test('move: the card stays hidden until a show-pc launcher release is found, and nothing starts on its own', async () => {
    let status = { ...available, state: 'idle', version: '', size: 0 };
    const view = open({
        'get-move-to-show-pc': () => status,
        'check-move-to-show-pc': () => (status = { ...available, state: 'checking', version: '', size: 0 })
    });
    await view.clock.advance(0);
    assert.equal(view.sent('check-move-to-show-pc'), 1);
    assert.equal(view.id('move-card').hidden, true);
    status = { ...available };
    await view.clock.advance(1000);
    assert.equal(view.id('move-card').hidden, false);
    assert.equal(view.id('move-title').textContent, 'Move to the show-pc launcher');
    assert.match(view.id('move-text').textContent, /show-pc launcher 1\.0\.0-beta\.1.*about 200 MB.*show-pc\.exe/);
    assert.match(view.id('move-stays').textContent, /install stays where it is/);
    assert.match(view.id('move-back').textContent, /close the show-pc launcher and open show23-pc\.exe/);
    assert.match(view.id('move-back').textContent, /newer engine and server/);
    assert.equal(view.id('move-start').hidden, false);
    assert.equal(view.id('move-start').disabled, false);
    assert.equal(view.id('move-start').textContent, 'Move to show-pc launcher');
    await view.clock.advance(60000);
    assert.equal(view.sent('start-move-to-show-pc'), 0);
    assert.equal(view.sent('finish-move-to-show-pc'), 0);
});

test('move: no release, a failed check or an ineligible copy shows no card; offline never asks', async () => {
    for (const status of [{ ...available, state: 'unavailable' }, { ...available, state: 'check-failed', error: 'x' },
                          { ...available, eligible: false, state: 'unavailable' }]) {
        const view = open({ 'get-move-to-show-pc': status });
        await view.clock.advance(0);
        assert.equal(view.id('move-card').hidden, true, status.state);
    }
    const offline = open({ 'get-move-to-show-pc': { ...available, state: 'idle', offline: true } });
    await offline.clock.advance(0);
    assert.equal(offline.sent('check-move-to-show-pc'), 0);
    assert.equal(offline.id('move-card').hidden, true);
});

test('move: one click downloads, then opens the show-pc launcher and says this window closes', async () => {
    let status = { ...available };
    const view = open({
        'get-move-to-show-pc': () => status,
        'start-move-to-show-pc': () => {
            status = { ...available, state: 'downloading', total: status.size, done: 50 * 1024 * 1024 };
            return { started: true, blocked: '' };
        },
        'finish-move-to-show-pc': () => {
            status = { ...available, state: 'started', pid: 77 };
            return { started: true, blocked: '' };
        }
    });
    await view.clock.advance(0);
    view.id('move-start').click();
    await view.clock.advance(0);
    assert.equal(view.sent('start-move-to-show-pc'), 1);
    assert.equal(view.id('move-progress-row').hidden, false);
    assert.equal(view.id('move-progress-text').textContent, 'Downloading the show-pc launcher… 50 MB of 200 MB');
    assert.equal(view.id('move-start').disabled, true);
    status = { ...available, state: 'extracting' };
    await view.clock.advance(500);
    assert.equal(view.id('move-progress-text').textContent, 'Checking and unpacking the show-pc launcher…');
    assert.equal(view.sent('finish-move-to-show-pc'), 0);
    status = { ...available, state: 'ready' };
    await view.clock.advance(500);
    assert.equal(view.sent('finish-move-to-show-pc'), 1);
    assert.equal(view.id('move-status').textContent, 'Opening the show-pc launcher. This window closes.');
    assert.equal(view.id('move-start').hidden, true);
    assert.equal(view.id('move-progress-row').hidden, true);
});

test('move: Play, card import, setup, Verify Files and runtime work refuse it, with the reason', async () => {
    for (const [busy, text] of [['playing', 'Stop Play before moving.'],
                                ['cards', 'Wait for the card import to finish before moving.'],
                                ['setup', 'Wait for Set up to finish before moving.'],
                                ['verify', 'Wait for Verify Files to finish before moving.'],
                                ['runtime', 'Wait for the engine and server check or change to finish before moving.']]) {
        const view = open({ 'get-move-to-show-pc': { ...available, busy } });
        await view.clock.advance(0);
        assert.equal(view.id('move-start').disabled, true, busy);
        assert.equal(view.id('move-status').textContent, text);
    }
    // The backend refuses too when Play started after the card was drawn.
    const view = open({ 'start-move-to-show-pc': { started: false, blocked: 'playing' },
                        'get-move-to-show-pc': { ...available } });
    await view.clock.advance(0);
    view.id('move-start').click();
    await view.clock.advance(0);
    assert.equal(view.id('move-status').textContent, 'Stop Play before moving.');
    assert.equal(view.id('move-progress-row').hidden, true);
});

test('move: the card re-enables itself after a runtime check finishes', async () => {
    let status = { ...available, busy: 'runtime' };
    const view = open({ 'get-move-to-show-pc': () => status });
    await view.clock.advance(0);
    assert.equal(view.id('move-start').disabled, true);
    status = { ...available };
    await view.clock.advance(1500);
    assert.equal(view.id('move-start').disabled, false);
    assert.equal(view.id('move-status').hidden, true);
    assert.equal(view.sent('start-move-to-show-pc'), 0);
});

test('move: when work starts during the download, Open is available after the work finishes', async () => {
    let status = { ...available };
    const view = open({
        'get-move-to-show-pc': () => status,
        'start-move-to-show-pc': () => {
            status = { ...available, state: 'downloading' };
            return { started: true };
        },
        'finish-move-to-show-pc': () => status.busy
            ? { started: false, blocked: status.busy }
            : { started: true }
    });
    await view.clock.advance(0);
    view.id('move-start').click();
    await view.clock.advance(0);
    status = { ...available, state: 'ready', busy: 'playing' };
    await view.clock.advance(500);
    assert.equal(view.id('move-open').hidden, false);
    assert.equal(view.id('move-open').disabled, true);
    status = { ...status, busy: '' };
    await view.clock.advance(1500);
    assert.equal(view.id('move-open').disabled, false);
    assert.equal(view.sent('finish-move-to-show-pc'), 1);
    view.id('move-open').click();
    await view.clock.advance(0);
    assert.equal(view.sent('finish-move-to-show-pc'), 2);
    assert.equal(view.id('move-open').hidden, true);
});

test('move: an existing show-pc launcher is offered to open instead; a partial one only explains', async () => {
    let status = { ...available, state: 'present' };
    const view = open({
        'get-move-to-show-pc': () => status,
        'finish-move-to-show-pc': () => ({ started: true, blocked: '' })
    });
    await view.clock.advance(0);
    assert.equal(view.sent('check-move-to-show-pc'), 0);
    assert.match(view.id('move-text').textContent, /already beside this one: Q:\\Games\\Show\\show-pc\.exe/);
    assert.equal(view.id('move-start').hidden, true);
    assert.equal(view.id('move-open').hidden, false);
    view.id('move-open').click();
    await view.clock.advance(0);
    assert.equal(view.sent('finish-move-to-show-pc'), 1);
    assert.equal(view.sent('start-move-to-show-pc'), 0);

    const partial = open({ 'get-move-to-show-pc': { ...available, state: 'partial' } });
    await partial.clock.advance(0);
    assert.match(partial.id('move-text').textContent, /already in Q:\\Games\\Show, but not both/);
    assert.equal(partial.id('move-start').hidden, true);
    assert.equal(partial.id('move-open').hidden, true);
});

test('move: after the import this launcher says so and keeps a way to reopen show-pc', async () => {
    const view = open({ 'get-move-to-show-pc': { ...available, state: 'moved' },
                        'finish-move-to-show-pc': { started: false, blocked: 'start' } });
    await view.clock.advance(0);
    assert.equal(view.id('move-title').textContent, 'Moved to the show-pc launcher');
    assert.match(view.id('move-text').textContent, /no longer recreates its shortcuts/);
    assert.match(view.id('move-back').textContent, /open show23-pc\.exe/);
    view.id('move-open').click();
    await view.clock.advance(0);
    assert.equal(view.id('move-status').textContent, 'Could not open show-pc.exe.');
});

test('move: a failed download says nothing beside was changed and offers Try again', async () => {
    const view = open({ 'get-move-to-show-pc': { ...available, state: 'failed', error: 'The show-pc launcher ZIP does not match its SHA-256.' } });
    await view.clock.advance(0);
    assert.equal(view.id('move-status').textContent,
        'The move did not finish. Nothing beside this launcher was changed. The show-pc launcher ZIP does not match its SHA-256.');
    assert.equal(view.id('move-start').textContent, 'Try again');
});

test('move: an unverified copy must be moved aside before downloading a fresh one', async () => {
    let status = { ...available, state: 'present' };
    const view = open({
        'get-move-to-show-pc': () => status,
        'finish-move-to-show-pc': () => {
            status = { ...available, state: 'unverified' };
            return { started: false, blocked: 'unverified' };
        },
        'check-move-to-show-pc': () => (status = { ...available })
    });
    await view.clock.advance(0);
    view.id('move-open').click();
    await view.clock.advance(0);
    assert.match(view.id('move-text').textContent, /could not verify.*download a fresh copy/i);
    assert.equal(view.id('move-open').hidden, true);
    assert.equal(view.id('move-start').hidden, true);
    status = { ...available, state: 'idle' };
    await view.clock.advance(1000);
    assert.equal(view.sent('check-move-to-show-pc'), 1);
    assert.equal(view.id('move-start').hidden, false);
});

test('move: every language has the card text', async () => {
    const view = open();
    await view.clock.advance(0);
    const i18n = view.window.LauncherI18n;
    const keys = ['title', 'movedTitle', 'body', 'stays', 'back', 'start', 'open', 'retry', 'downloading', 'extracting',
                  'starting', 'present', 'partial', 'unverified', 'moved', 'failed', 'blocked.playing', 'blocked.cards', 'blocked.setup',
                  'blocked.verify', 'blocked.runtime', 'blocked.update', 'blocked.offline', 'blocked.exists',
                  'blocked.moving', 'blocked.missing', 'blocked.start', 'blocked.write', 'blocked.unavailable',
                  'blocked.started'];
    for (const language of ['en', 'fr', 'es', 'ru']) {
        i18n.setLanguage(language);
        for (const key of keys) {
            const text = i18n.t('move.' + key, { version: '1', size: '2 MB', exe: 'x', top: 'y', done: '1', total: '2', detail: '' });
            assert.notEqual(text, 'move.' + key, `${language} move.${key}`);
            if (language !== 'en' && !['open', 'start'].includes(key)) {
                i18n.setLanguage('en');
                const english = i18n.t('move.' + key, { version: '1', size: '2 MB', exe: 'x', top: 'y', done: '1', total: '2', detail: '' });
                i18n.setLanguage(language);
                assert.notEqual(text, english, `${language} move.${key} is untranslated`);
            }
        }
    }
});
