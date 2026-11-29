// The Home card that offers the move to the show-pc launcher (updater/launcher_move.hpp). It appears
// once a show-pc launcher release is available on this launcher's update channel, or when one is
// already beside this launcher. Nothing happens until the player presses its button: then the backend
// downloads, checks and places the show-pc launcher beside this one, this page opens it, and this
// launcher closes so the show-pc launcher can bring over its settings.
(function () {
    'use strict';

    function t(key, variables) {
        return window.LauncherI18n ? window.LauncherI18n.t(key, variables) : key;
    }

    function run(command, payload) {
        return window.executeCommand(command, payload);
    }

    function el(id) {
        return document.getElementById(id);
    }

    const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
    const working = new Set(['checking', 'downloading', 'extracting']);
    const shown = new Set(['available', 'downloading', 'extracting', 'ready', 'started', 'failed', 'present', 'partial', 'unverified', 'moved']);
    const busyReasons = new Set(['playing', 'cards', 'setup', 'verify', 'runtime', 'update']);

    function megabytes(bytes) {
        return `${Math.max(1, Math.round((bytes || 0) / (1024 * 1024)))} MB`;
    }

    // Each write only when the value changes: the card is drawn again on every status poll.
    function put(element, property, value) {
        if (element && element[property] !== value) element[property] = value;
    }

    function attribute(element, name, value) {
        if (!element) return;
        if (value === null) {
            if (element.hasAttribute(name)) element.removeAttribute(name);
        } else if (element.getAttribute(name) !== value) element.setAttribute(name, value);
    }

    function setText(id, text) {
        const element = el(id);
        put(element, 'textContent', text || '');
        put(element, 'hidden', !text);
    }

    const MoveView = {
        status: null,
        blocked: '',
        finishing: false,
        polling: null,

        async init() {
            const start = el('move-start');
            if (!start) return;
            start.addEventListener('click', () => { this.act().catch(console.error); });
            el('move-open').addEventListener('click', () => { this.finish().catch(console.error); });
            const s = await this.refresh();
            await this.checkIfIdle(s);
            this.watch();
        },

        async checkIfIdle(s) {
            if (!s || !s.eligible || s.offline || s.state !== 'idle') return;
            try {
                this.status = await run('check-move-to-show-pc');
            } catch (error) {
                console.error('move: check failed', error);
                return;
            }
            this.render();
            await this.follow();
        },

        async refresh() {
            try {
                this.status = await run('get-move-to-show-pc');
            } catch (error) {
                console.error('move: status failed', error);
            }
            this.render();
            return this.status;
        },

        // Keep the controls in sync with work started elsewhere in the launcher.
        watch() {
            if (!this.status || !shown.has(this.status.state) || this.status.state === 'started') return;
            setTimeout(async () => {
                if (!this.polling && !this.finishing) {
                    const offeredFreshCopy = this.status.state === 'unverified';
                    if (busyReasons.has(this.blocked)) this.blocked = '';
                    const s = await this.refresh();
                    if (offeredFreshCopy) await this.checkIfIdle(s);
                }
                this.watch();
            }, 1000);
        },

        // Polls while the backend looks for, downloads or unpacks the show-pc launcher. A finished
        // download opens it at once: that is still the player's one click.
        follow() {
            if (this.polling) return this.polling;
            this.polling = (async () => {
                try {
                    for (;;) {
                        const s = await this.refresh();
                        if (!s || !working.has(s.state)) {
                            if (s && s.state === 'ready') await this.finish();
                            return s;
                        }
                        await sleep(s.state === 'checking' ? 1000 : 500);
                    }
                } finally {
                    this.polling = null;
                }
            })();
            return this.polling;
        },

        async act() {
            const s = this.status;
            if (!s) return;
            if (s.state === 'present' || s.state === 'moved' || s.state === 'ready') return this.finish();
            if (s.state !== 'available' && s.state !== 'failed') return;
            this.blocked = '';
            const reply = await run('start-move-to-show-pc');
            if (!reply || !reply.started) {
                this.blocked = (reply && reply.blocked) || 'unavailable';
                this.render();
                return;
            }
            await this.follow();
        },

        async finish() {
            if (this.finishing) return;
            this.finishing = true;
            this.blocked = '';
            this.render();
            try {
                const reply = await run('finish-move-to-show-pc');
                if (!reply || !reply.started) {
                    this.blocked = (reply && reply.blocked) || 'start';
                    if (this.blocked === 'unverified') this.blocked = '';
                    this.finishing = false;
                    await this.refresh();
                    return;
                }
                // This window closes now; keep the card saying why.
                this.status = Object.assign({}, this.status, { state: 'started' });
                this.render();
            } catch (error) {
                this.finishing = false;
                this.blocked = 'start';
                this.render();
                throw error;
            }
        },

        render() {
            const card = el('move-card');
            if (!card) return;
            const s = this.status;
            const state = s && s.eligible ? (this.finishing && s.state !== 'started' ? 'starting' : s.state) : '';
            put(card, 'hidden', !(shown.has(state) || state === 'starting'));
            if (card.hidden) return;
            const moved = state === 'moved';
            const title = el('move-title');
            const titleKey = moved ? 'move.movedTitle' : 'move.title';
            attribute(title, 'data-i18n', titleKey);
            put(title, 'textContent', t(titleKey));

            let text = '';
            if (state === 'present') text = t('move.present', { exe: s.exe });
            else if (state === 'partial') text = t('move.partial', { top: s.top });
            else if (state === 'unverified') text = t('move.unverified', { top: s.top });
            else if (moved) text = t('move.moved', { exe: s.exe });
            else text = t('move.body', { version: s.version, size: megabytes(s.size) });
            setText('move-text', text);
            const moveAside = state === 'partial' || state === 'unverified';
            setText('move-stays', moveAside ? '' : t('move.stays'));
            setText('move-back', moveAside ? '' : t('move.back'));

            const transferring = state === 'downloading' || state === 'extracting';
            put(el('move-progress-row'), 'hidden', !transferring);
            const progress = el('move-progress');
            if (state === 'downloading' && s.total) {
                attribute(progress, 'max', String(s.total));
                attribute(progress, 'value', String(s.done || 0));
            } else attribute(progress, 'value', null);
            put(el('move-progress-text'), 'textContent', state === 'downloading' ?
                t('move.downloading', { done: megabytes(s.done), total: megabytes(s.total) }) :
                state === 'extracting' ? t('move.extracting') : '');

            const busy = s.busy || '';
            let line = '';
            if (state === 'starting' || state === 'started') line = t('move.starting');
            else if (state === 'failed') line = t('move.failed', { detail: s.error || '' });
            if (this.blocked) line = t('move.blocked.' + this.blocked);
            else if (busy && (state === 'available' || state === 'failed' || state === 'ready' || state === 'present' || moved))
                line = t('move.blocked.' + busy);
            setText('move-status', line);

            const start = el('move-start');
            const startKey = state === 'failed' ? 'move.retry' : 'move.start';
            attribute(start, 'data-i18n', startKey);
            put(start, 'textContent', t(startKey));
            put(start, 'hidden', !(state === 'available' || state === 'failed' || transferring));
            put(start, 'disabled', transferring || !!busy);
            const open = el('move-open');
            put(open, 'hidden', !(state === 'ready' || state === 'present' || moved));
            put(open, 'disabled', !!busy || this.finishing);
        }
    };

    window.MoveView = MoveView;
})();
