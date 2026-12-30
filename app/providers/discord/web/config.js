'use strict';

const API = '/api/provider/discord/config';
const params = new URLSearchParams(window.location.search);
const serviceId = params.get('service_id') || '';
const el = id => document.getElementById(id);
const t = key => window.OCNotifierI18n.t('provider_discord_' + key);

function applyLanguage() {
  document.documentElement.lang = window.OCNotifierI18n.language;
  document.querySelectorAll('[data-i18n]').forEach(node => {
    node.textContent = t(node.dataset.i18n);
  });
  document.querySelectorAll('[data-i18n-placeholder]').forEach(node => {
    node.placeholder = t(node.dataset.i18nPlaceholder);
  });
  el('toggleToken').title = t('show_token');
  el('toggleToken').setAttribute('aria-label', t('show_token'));
}

function showNotice(message, error = false) {
  el('notice').textContent = message;
  el('notice').style.color = error ? '#ff8585' : '#83d69a';
}

async function request(url, options = {}) {
  const response = await fetch(url, {
    credentials: 'same-origin',
    ...options
  });
  const data = await response.json();
  if (!response.ok || data.ok === false) {
    throw new Error(data.error || response.statusText);
  }
  return data;
}

async function loadConfiguration() {
  try {
    const query = serviceId ? '?service_id=' + encodeURIComponent(serviceId) : '';
    const data = await request(API + query);
    if (data.service) {
      el('serviceName').value = data.service.name || '';
      el('webhookId').value = data.service.settings.webhook_id || '';
      el('webhookToken').value = data.service.settings.webhook_token || '';
      el('enabled').checked = data.service.enabled !== false;
      el('testButton').disabled = data.service.enabled === false;
    }
    document.title = t(serviceId ? 'title_edit' : 'title_add') + ' - OpenCreator Notifier';
  } catch (error) {
    showNotice(t('error') + error.message, true);
    el('saveButton').disabled = true;
  }
}

// https://discord.com/api/webhooks/ID/TOKEN, whole, in any of the three fields
function splitLink(text) {
  const found = text.trim().match(/\/webhooks\/([0-9]{17,22})\/([A-Za-z0-9._-]{20,200})(?:[\/?#].*)?$/);
  return found && {id: found[1], token: found[2]};
}

function takeLink(event) {
  const input = event.target;
  const text = input.value.trim();
  if (input.id !== 'webhookLink' && !text.includes('/webhooks/')) return true;
  if (!text) return true;
  const link = splitLink(text);
  if (!link) {
    showNotice(t('webhook_link_bad'), true);
    return false;
  }
  el('webhookId').value = link.id;
  el('webhookToken').value = link.token;
  el('webhookLink').value = '';
  showNotice(t('webhook_link_ok'));
  return true;
}

async function saveConfiguration() {
  if (!takeLink({target: el('webhookLink')})) return;
  const name = el('serviceName').value.trim();
  const webhookId = el('webhookId').value.trim();
  const webhookToken = el('webhookToken').value.trim();

  if (!name || !webhookId || !webhookToken) {
    showNotice(t('required'), true);
    return;
  }

  el('saveButton').disabled = true;
  showNotice(t('saving'));

  try {
    const payload = {
      name,
      settings: {webhook_id: webhookId, webhook_token: webhookToken},
      enabled: el('enabled').checked
    };
    if (serviceId) payload.service_id = serviceId;

    const result = await request(API, {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(payload)
    });

    showNotice(t('saved'));
    alert(t('saved'));
    el('testButton').disabled = !payload.enabled;

    if (!serviceId && result.service_id) {
      const next = new URLSearchParams();
      next.set('service_id', result.service_id);
      next.set('lang', window.OCNotifierI18n.language);
      window.history.replaceState({}, '', window.location.pathname + '?' + next);
      window.location.reload();
    }
  } catch (error) {
    showNotice(t('error') + error.message, true);
  } finally {
    el('saveButton').disabled = false;
  }
}

async function testNotification() {
  if (!serviceId) {
    showNotice(t('save_first'), true);
    return;
  }
  el('testButton').disabled = true;
  showNotice(t('queueing'));
  try {
    await request('/api/test', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({service_id: serviceId})
    });
    showNotice(t('queued'));
  } catch (error) {
    showNotice(t('error') + error.message, true);
  } finally {
    el('testButton').disabled = false;
  }
}

function goBack() {
  window.location.href = '/';
}

for (const id of ['webhookLink', 'webhookId', 'webhookToken']) {
  el(id).addEventListener('input', takeLink);
}
el('saveButton').addEventListener('click', saveConfiguration);
el('testButton').addEventListener('click', testNotification);
el('backButton').addEventListener('click', goBack);
el('cancelButton').addEventListener('click', goBack);
el('toggleToken').addEventListener('click', () => {
  const input = el('webhookToken');
  const visible = input.type === 'password';
  input.type = visible ? 'text' : 'password';
  el('toggleToken').textContent = visible ? '🙈' : '👁';
  el('toggleToken').title = t(visible ? 'hide_token' : 'show_token');
  el('toggleToken').setAttribute('aria-label', el('toggleToken').title);
});

(async function initialize() {
  try {
    await window.OCNotifierI18nReady;
    applyLanguage();
    await loadConfiguration();
  } catch (error) {
    showNotice('Language initialization failed: ' + error.message, true);
    el('saveButton').disabled = true;
    el('testButton').disabled = true;
  }
})();
