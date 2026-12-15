// SPDX-License-Identifier: MIT
'use strict';

(() => {
  const tr = (en, he) => window.labText?.(en, he) ?? en;
  const element = (tag, classes, label) => {
    const el = document.createElement(tag);
    if (classes) el.className = classes;
    if (label !== undefined) el.textContent = label;
    return el;
  };
  const button = (label, style = 'secondary') => {
    const b = element('button', 'button ' + style, label);
    b.type = 'button';
    return b;
  };
  const time = mins => [Math.floor(mins / 60), mins % 60].map(n => String(n).padStart(2, '0')).join(':');
  const minutes = clock => Number(clock.slice(0, 2)) * 60 + Number(clock.slice(3, 5));
  const defaults = () => ({
    type: 'identity', channel: 'all', enabled: true, group_id: '', person_id: '', zone_id: '',
    min_quality: 0, min_similarity: 0, min_faces: 0, start_minute: 0, end_minute: 0,
    weekdays: 127, cooldown_seconds: 0,
  });
  const subset = settings => JSON.stringify({
    event_rules: settings.event_rules, event_redact_identity: settings.event_redact_identity,
    webhook_retries: settings.webhook_retries, webhook_timeout_ms: settings.webhook_timeout_ms,
    webhook_mirrors: settings.webhook_mirrors,
  });

  window.initLabRules = function ({$, state, api, toast, requestRefresh}) {
    const anchor = $('integration-summary');
    if (!anchor) return;
    const panel = element('details', 'panel route-panel');
    const summary = element('summary');
    const stats = element('span', 'muted small');
    summary.append(element('strong', '', tr('Delivery rules', 'כללי מסירה')), stats);
    const form = element('form');
    const body = element('fieldset', 'route-body');
    const description = element('p', 'muted', tr(
      'With no rules, all stable recognition and unknown events go to enabled channels. Once you add a rule, only matching decisions go out. Face present and manual tests stay separate.',
      'ללא כללים, כל הזיהויים היציבים והפנים הלא מוכרות נשלחים לערוצים הפעילים. הוספת כלל מגבילה את המסירה לאירועים התואמים. נוכחות פנים ובדיקות ידניות פועלות בנפרד.'));
    const list = element('div', 'route-list');
    const add = button(tr('Add rule', 'הוספת כלל'));
    const settings = element('a', 'text-link', tr('Endpoints and tests', 'יעדים ובדיקות'));
    settings.href = '#settings';
    const actions = element('div', 'route-actions');
    actions.append(add, settings);
    const advanced = element('details', 'route-extra');
    const grid = element('div', 'route-grid');
    advanced.append(element('summary', '', tr('Privacy, retries and HTTPS mirrors', 'פרטיות, ניסיונות חוזרים ויעדי HTTPS נוספים')), grid,
      element('p', 'muted small', tr(
        'Mirrors receive the same event data as the primary webhook without its token. Use HTTPS only. Keep credentials out of URLs. A delivery succeeds when all destinations acknowledge it.',
        'יעדים נוספים מקבלים את אותם אירועים ללא האסימון של היעד הראשי. יש להשתמש ב־HTTPS ללא פרטי גישה בכתובת. מסירה מצליחה כשכל היעדים מאשרים קבלה.')));
    const hint = element('p', 'route-notice');
    const cancel = button(tr('Discard', 'ביטול'));
    const save = button(tr('Save delivery rules', 'שמירת כללי מסירה'), 'primary');
    save.type = 'submit';
    const status = element('span', 'muted small');
    status.setAttribute('role', 'status');
    const footer = element('div', 'route-actions');
    footer.append(status, cancel, save);
    body.append(description, list, actions, advanced, hint, footer);
    form.append(body);
    panel.append(summary, form);
    anchor.after(panel);

    let dirty = false, saving = false, baseline = '', lookup = '';
    let rules = [], delivery = {}, mirrors = [];
    const types = {
      identity: tr('Known or unknown', 'מוכר או לא מוכר'),
      recognized: tr('Recognized', 'זיהוי מוכר'), unknown: tr('Unknown', 'לא מוכר'),
      count: tr('Face count changed', 'שינוי במספר הפנים'),
      fault: tr('Analysis fault', 'תקלה בניתוח'), recovered: tr('Analysis recovered', 'חזרה לפעילות'),
    };
    const channels = {
      all: tr('All enabled channels', 'כל הערוצים הפעילים'), axis: 'AXIS · MQTT', webhook: 'Webhook',
    };
    const weekdayNames = tr('Sun Mon Tue Wed Thu Fri Sat', 'א׳ ב׳ ג׳ ד׳ ה׳ ו׳ ש׳').split(' ');
    function refreshActions() {
      const current = state.snapshot?.settings;
      const conflict = dirty && current && subset(current) !== baseline;
      const ready = Boolean(state.connected && current && !saving);
      body.disabled = !ready;
      add.disabled = rules.length >= 16;
      cancel.disabled = !dirty;
      save.disabled = !dirty || Boolean(conflict);
      status.textContent = saving ? tr('Saving…', 'שומר…') : conflict ?
        tr('Rules changed elsewhere. Discard this draft and review the latest settings.', 'הכללים השתנו. בטלו את הטיוטה ובדקו את ההגדרות העדכניות.') :
        dirty ? tr('Unsaved changes', 'שינויים שלא נשמרו') : '';
      const warnings = [];
      if (rules.length && !rules.some(r => r.enabled))
        warnings.push(tr('All rules are disabled. No decisions will be sent.', 'כל הכללים כבויים. אירועי זיהוי לא יישלחו.'));
      if (dirty && !rules.length && current?.event_rules?.length)
        warnings.push(tr('Saving removes the last rule and allows all identity events.', 'שמירה תסיר את הכלל האחרון ותאפשר את כל אירועי הזיהוי.'));
      if (current && !current.webhook_enabled && (rules.some(r => r.enabled && r.channel === 'webhook') || mirrors.some(Boolean)))
        warnings.push(tr('Webhook delivery is disabled in Settings.', 'מסירת Webhook כבויה בהגדרות.'));
      if (current && !current.axis_events_enabled && rules.some(r => r.enabled && r.channel === 'axis'))
        warnings.push(tr('AXIS events are disabled in Settings.', 'אירועי AXIS כבויים בהגדרות.'));
      if (current?.webhook_enabled && current.webhook_token_set && /^http:\/\//i.test(current.webhook_url))
        warnings.push(tr('A remote webhook with a token requires HTTPS.', 'יעד מרוחק עם אסימון דורש HTTPS.'));
      hint.hidden = !warnings.length;
      hint.textContent = warnings.join(' ');
    }
    const change = () => { dirty = true; refreshActions(); };
    function field(container, label, el) {
      const wrap = element('label', 'field');
      wrap.append(element('span', '', label), el);
      container.append(wrap);
      return el;
    }
    function input(container, label, type, value, update, attrs = {}) {
      const el = element('input');
      Object.assign(el, {type, required: type !== 'url', value}, attrs);
      el.addEventListener('input', () => { update(el.value); change(); });
      return field(container, label, el);
    }
    function choice(container, label, options, selected, set) {
      const el = element('select');
      if (!options.some(([id]) => id === selected))
        options.push([selected, tr('Missing · choose again', 'לא נמצא · יש לבחור שוב')]);
      for (const [id, title] of options) el.append(new Option(title, id));
      el.value = selected;
      el.addEventListener('change', () => { set(el.value); change(); });
      return field(container, label, el);
    }
    function toggle(container, title, checked, update) {
      const label = element('label', 'route-toggle');
      const el = element('input');
      el.type = 'checkbox';
      el.checked = checked;
      el.addEventListener('change', () => { update(el.checked); change(); });
      label.append(el, element('span', '', title));
      container.append(label);
      return el;
    }

    function row(rule, index, expand) {
      const detail = element('details', 'route-card');
      detail.open = expand;
      const title = element('summary');
      function heading() {
        title.textContent = [index + 1, types[rule.type], channels[rule.channel],
          !rule.enabled && tr('Disabled', 'כבוי')].filter(Boolean).join(' · ');
      }
      heading();
      const first = element('div', 'route-grid');
      const conditional = element('div', 'route-grid');
      const schedule = element('div', 'route-grid');
      const num = (where, key, text, max, step = 1) =>
        input(where, text, 'number', rule[key], value => { rule[key] = Number(value); }, {min: 0, max, step});
      function renderFilters() {
        conditional.replaceChildren();
        const {people, groups, settings} = state.snapshot;
        const options = (items, fallback) => [['', fallback], ...(items || []).map(x => [x.id, x.name])];
        if (rule.type === 'recognized') {
          choice(conditional, tr('Person', 'אדם'), options(people, tr('Anyone', 'כולם')), rule.person_id, x => { rule.person_id = x; });
          choice(conditional, tr('Group', 'קבוצה'), options(groups, tr('Any group', 'כל קבוצה')), rule.group_id, x => { rule.group_id = x; });
          num(conditional, 'min_similarity', tr('Min. similarity', 'דמיון מזערי'), 1, .01);
        }
        if (['identity', 'recognized', 'unknown'].includes(rule.type)) {
          const zones = (settings.zones || []).filter(z => z.mode === 'include').map(z => ({name: z.name, id: z.name}));
          choice(conditional, tr('Zone', 'אזור'), options(zones, tr('Any zone', 'כל אזור')), rule.zone_id, x => { rule.zone_id = x; });
          num(conditional, 'min_quality', tr('Min. quality', 'איכות מזערית'), 100);
        }
        if (!['fault', 'recovered'].includes(rule.type)) num(conditional, 'min_faces', tr('Min. faces', 'מינימום פנים'), 100);
      }
      choice(first, tr('Trigger', 'אירוע'), Object.entries(types), rule.type, value => {
        Object.assign(rule, {type: value, person_id: '', group_id: '', zone_id: '', min_quality: 0, min_similarity: 0, min_faces: 0});
        renderFilters(); heading();
      });
      choice(first, tr('Destination', 'יעד'), Object.entries(channels), rule.channel, value => { rule.channel = value; heading(); });
      num(first, 'cooldown_seconds', tr('Rule cooldown (s)', 'השהיה לכלל בשניות'), 86400);
      renderFilters();
      input(schedule, tr('From · UTC', 'התחלה · UTC'), 'time', time(rule.start_minute), v => { rule.start_minute = minutes(v); });
      input(schedule, tr('Until · UTC', 'סיום · UTC'), 'time', time(rule.end_minute), v => { rule.end_minute = minutes(v); });
      const week = element('div', 'route-days');
      weekdayNames.forEach((name, i) => toggle(week, name, Boolean(rule.weekdays & (1 << i)), enabled => {
        rule.weekdays = enabled ? rule.weekdays | (1 << i) : rule.weekdays & ~(1 << i);
      }));
      const controls = element('div', 'route-actions');
      toggle(controls, tr('Enabled', 'פעיל'), rule.enabled, enabled => { rule.enabled = enabled; heading(); });
      const remove = button(tr('Remove rule', 'הסרת כלל'), 'danger-outline');
      remove.addEventListener('click', () => { rules.splice(index, 1); renderRules(); change(); add.focus(); });
      controls.append(remove);
      detail.append(title, first, conditional, schedule, week,
        element('p', 'muted small', tr('Equal times cover a full UTC day. Overnight periods start on the selected day.',
          'שעות זהות מגדירות יום UTC מלא. חלון שחוצה חצות מתחיל ביום המסומן.')), controls);
      return detail;
    }
    function renderRules(open = -1) {
      list.replaceChildren(...rules.map((rule, i) => row(rule, i, open === i)));
    }
    function load(snapshot) {
      baseline = subset(snapshot.settings);
      delivery = JSON.parse(baseline);
      rules = delivery.event_rules.map(r => ({...defaults(), ...r}));
      mirrors = [...delivery.webhook_mirrors];
      dirty = false;
      renderRules();
      grid.replaceChildren();
      input(grid, tr('Retries', 'ניסיונות נוספים'), 'number', delivery.webhook_retries, n => { delivery.webhook_retries = Number(n); }, {min: 0, max: 3});
      input(grid, tr('Timeout (ms)', 'פסק זמן באלפיות שנייה'), 'number', delivery.webhook_timeout_ms,
        n => { delivery.webhook_timeout_ms = Number(n); }, {min: 500, max: 10000});
      toggle(grid, tr('Omit identity and capture IDs, names and groups', 'הסתרת מזהי אנשים ותמונות, שמות וקבוצות'),
        delivery.event_redact_identity, value => { delivery.event_redact_identity = value; });
      for (let i = 0; i < 2; i++) {
        input(grid, tr('HTTPS mirror ', 'יעד HTTPS נוסף ') + (i + 1), 'url', mirrors[i] || '',
          url => { mirrors[i] = url.trim(); }, {placeholder: 'https://…', maxLength: 2048, autocomplete: 'off'});
      }
      refreshActions();
    }

    add.addEventListener('click', () => {
      if (rules.length >= 16) return;
      rules.push(defaults());
      const last = row(rules.at(-1), rules.length - 1, true);
      list.append(last); change(); last.querySelector('select').focus();
    });
    cancel.addEventListener('click', () => load(state.snapshot));
    form.addEventListener('submit', async event => {
      event.preventDefault();
      if (saving || !dirty || !state.connected || subset(state.snapshot.settings) !== baseline || !form.reportValidity()) return;
      if (rules.some(r => !r.weekdays)) {
        toast(tr('Select a weekday for every rule.', 'יש לסמן יום בכל כלל.'), 'error'); return;
      }
      saving = true;
      refreshActions();
      try {
        const payload = {...delivery, event_rules: rules, webhook_mirrors: mirrors.filter(Boolean)};
        const result = await api('settings', payload);
        state.snapshot.settings = result.settings;
        load(state.snapshot);
        toast(tr('Delivery rules saved.', 'כללי המסירה נשמרו.'));
        requestRefresh();
      } catch (error) { toast(error.message, 'error'); }
      finally { saving = false; refreshActions(); }
    });
    document.addEventListener('facelab:snapshot', ({detail}) => {
      if (!Array.isArray(detail.settings?.event_rules)) { panel.hidden = true; return; }
      panel.hidden = false;
      const {axis = {}, webhook = {}} = detail.integrations || {};
      const enabled = detail.settings.event_rules.filter(rule => rule.enabled !== false).length;
      stats.textContent = [
        detail.settings.event_rules.length ? enabled + tr(' active', ' פעילים') : tr('Default routing', 'ברירת מחדל'),
        tr('Filtered ', 'סוננו ') + ((axis.filtered || 0) + (webhook.filtered || 0)),
        tr('Retries ', 'ניסיונות נוספים ') + (webhook.retries || 0),
      ].join(' · ');
      if (state.view !== 'events' && baseline) return;
      const choices = JSON.stringify([(detail.people || []).map(p => [p.id, p.name]), detail.groups, detail.settings.zones]);
      if (!dirty && !saving && (baseline !== subset(detail.settings) || choices !== lookup)) {
        lookup = choices;
        load(detail);
      } else refreshActions();
    });
    window.addEventListener('beforeunload', e => {
      if (dirty) { e.preventDefault(); e.returnValue = ''; }
    });
  };
})();
