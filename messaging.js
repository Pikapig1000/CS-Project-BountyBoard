// The dock owns its DOM and drafts so an Activity refresh cannot interrupt a message.
window.messaging = (() => {
  let username = null;
  let generation = 0;
  let contexts = new Map();
  let selectedId = null;
  let nextOffset = null;
  let listLoading = false;
  let actionLoading = false;
  let timer = null;
  let dockEpoch = 0;
  let requestSignature = '';
  const pages = new Map();
  const drafts = new Map();
  const dock = document.getElementById('chatDock');
  const input = document.getElementById('chatInput');
  const history = document.getElementById('chatMessages');
  const element = id => document.getElementById(id);
  const visible = () => !dock.classList.contains('hidden');
  const current = () => contexts.get(selectedId);
  const atBottom = () => history.scrollHeight - history.scrollTop - history.clientHeight < 45;
  const timeFormat = new Intl.DateTimeFormat(undefined, {
    month: 'short', day: 'numeric', hour: 'numeric', minute: '2-digit'
  });

  function pageFor(id) {
    if (!pages.has(id)) pages.set(id, {
      messages: new Map(), cursor: 0, loaded: false, loading: false,
      hasOlder: false, lastRead: 0, reading: false
    });
    return pages.get(id);
  }

  function errorMessage(error, epoch) {
    if (epoch !== generation) return;
    if (error.status === 401) {
      state.authEpoch++;
      state.me = null;
      renderAccount();
      loadActivity();
      showToast('Your session ended. Sign in again.', true);
      return;
    }
    element('chatError').textContent = error.message || 'Messages are temporarily unavailable.';
    element('chatError').classList.remove('hidden');
  }

  function clearError() {
    element('chatError').textContent = '';
    element('chatError').classList.add('hidden');
  }

  function renderNavigation() {
    const select = element('chatContexts');
    const options = document.createDocumentFragment();
    for (const item of contexts.values()) {
      const option = document.createElement('option');
      option.value = item.contextId;
      option.textContent = item.otherDisplayName + ' · ' + item.taskTitle
        + (item.unreadCount ? ' (' + item.unreadCount + ' unread)' : '');
      options.append(option);
    }
    const sameOptions = select.options.length === options.childNodes.length
      && [...select.options].every((option, index) => {
        const next = options.childNodes[index];
        return option.value === next.value && option.textContent === next.textContent;
      });
    if (!sameOptions) select.replaceChildren(options);
    if (selectedId) select.value = selectedId;
    select.disabled = contexts.size === 0;
    element('chatMoreContexts').classList.toggle('hidden', nextOffset === null);
  }

  function renderRequests() {
    const container = element('messageRequests');
    const requests = [...contexts.values()].filter(item => item.incomingRequest && !item.readOnly);
    const signature = JSON.stringify(requests.map(item => [item.contextId, item.otherDisplayName, item.taskTitle]));
    if (signature === requestSignature) return;
    requestSignature = signature;
    container.replaceChildren();
    for (const item of requests) {
      const card = document.createElement('article');
      card.className = 'activity-item';
      const text = document.createElement('p');
      text.textContent = item.otherDisplayName + ' wants to message you about “' + item.taskTitle + '”.';
      const button = document.createElement('button');
      button.type = 'button';
      button.className = 'small-button';
      button.dataset.messageContext = item.contextId;
      button.textContent = 'Review message request';
      card.append(text, button);
      container.append(card);
    }
    element('messageRequestsPanel').classList.toggle('hidden', container.childElementCount === 0);
  }

  function renderControls() {
    const item = current();
    const page = selectedId ? pageFor(selectedId) : null;
    const draft = drafts.get(selectedId);
    element('chatPerson').textContent = item?.otherDisplayName || 'Your conversations';
    element('chatTask').textContent = item?.taskTitle || '';
    element('chatContextId').textContent = item ? 'Context ' + item.contextId : '';
    for (const id of ['chatRequest', 'chatAccept', 'chatDecline']) {
      element(id).classList.add('hidden');
      element(id).disabled = actionLoading;
    }
    const text = element('chatConsentText');
    if (!item) text.textContent = 'Messaging is available after a host accepts an application.';
    else if (item.readOnly) text.textContent = 'This task is closed. Its correspondence is read-only.';
    else if (item.incomingRequest) {
      text.textContent = 'Do you want to accept messages from ' + item.otherDisplayName + ' about this task?';
      element('chatAccept').classList.remove('hidden');
      element('chatDecline').classList.remove('hidden');
    } else if (item.requestState === 'pending') {
      text.textContent = 'Waiting for ' + item.otherDisplayName + ' to accept your message request.';
    } else if (item.requestState === 'accepted') {
      text.textContent = 'Messaging accepted. Sent messages are read-only.';
    } else {
      text.textContent = item.requestState === 'declined'
        ? 'Message request declined.' + (item.retryAfter ? ' You can request again in ' + item.retryAfter + ' seconds.' : '')
        : 'Send a request to start messaging about this task.';
      element('chatRequest').classList.remove('hidden');
      element('chatRequest').disabled = actionLoading || item.retryAfter > 0;
    }
    const canSend = item && !item.readOnly && item.requestState === 'accepted' && page?.loaded;
    input.disabled = !canSend || Boolean(draft?.sending || draft?.failed);
    element('chatSend').disabled = !canSend || Boolean(draft?.sending);
    element('chatSend').textContent = draft?.failed ? 'Retry send' : draft?.sending ? 'Sending…' : 'Send';
    element('chatSendStatus').textContent = draft?.sending ? 'Sending…'
      : draft?.failed ? 'Delivery unconfirmed. Retry safely.' : '';
    element('chatOlder').classList.toggle('hidden', !page?.hasOlder);
    element('chatOlder').disabled = Boolean(page?.loading);
  }

  function renderHistory(preserve = false) {
    const oldHeight = history.scrollHeight;
    const oldTop = history.scrollTop;
    const wasAtBottom = atBottom();
    const page = selectedId ? pageFor(selectedId) : null;
    const fragment = document.createDocumentFragment();
    const rows = page ? [...page.messages.values()].sort((a, b) => a.messageId - b.messageId) : [];
    for (const message of rows) {
      const row = document.createElement('li');
      row.className = 'chat-message' + (message.senderIsMe ? ' mine' : '');
      const body = document.createElement('p');
      body.textContent = message.body;
      const time = document.createElement('time');
      time.dateTime = message.createdAt;
      time.textContent = (message.senderIsMe ? 'Sent · ' : '') + timeFormat.format(new Date(message.createdAt));
      time.title = new Date(message.createdAt).toLocaleString();
      row.append(body, time);
      fragment.append(row);
    }
    history.replaceChildren(fragment);
    element('chatEmpty').classList.toggle('hidden', rows.length !== 0);
    element('chatEmpty').textContent = current() ? 'No messages yet.' : 'Choose a task conversation.';
    if (preserve) history.scrollTop = oldTop + history.scrollHeight - oldHeight;
    else if (wasAtBottom || !page?.loaded) history.scrollTop = history.scrollHeight;
    renderControls();
  }

  function reconcileDraft(id, messages) {
    const draft = drafts.get(id);
    if (draft?.clientId && messages.some(message => message.clientMessageId === draft.clientId && message.senderIsMe)) {
      drafts.delete(id);
      if (id === selectedId) input.value = '';
    }
  }

  async function markRead() {
    if (!selectedId || !visible() || document.hidden || !document.hasFocus() || !atBottom()) return;
    const id = selectedId;
    const epoch = generation;
    const page = pageFor(id);
    if (!page.loaded || page.reading) return;
    const last = Math.max(0, ...page.messages.keys());
    if (last <= page.lastRead) return;
    page.reading = true;
    try {
      await api('/api/message-contexts/' + id + '/read', {method: 'POST', data: {message_id: last}});
      if (epoch !== generation) return;
      page.lastRead = Math.max(page.lastRead, last);
    } catch (error) {
      errorMessage(error, epoch);
    } finally {
      page.reading = false;
    }
  }

  async function loadHistory(id, older = false) {
    const page = pageFor(id);
    if (page.loading) return;
    const epoch = generation;
    page.loading = true;
    const query = older ? {before: Math.min(...page.messages.keys())}
      : page.loaded ? {after: page.cursor} : null;
    try {
      const data = await api('/api/message-contexts/' + id + '/messages', {query});
      if (epoch !== generation) return;
      contexts.set(id, data.context);
      let changed = false;
      for (const message of data.messages) {
        if (!page.messages.has(message.messageId)) changed = true;
        page.messages.set(message.messageId, message);
      }
      reconcileDraft(id, data.messages);
      // Only fetched history advances the receive cursor. A send can race an unseen reply.
      if (!older && data.messages.length) {
        page.cursor = Math.max(page.cursor, ...data.messages.map(message => message.messageId));
      }
      if (older || !page.loaded) page.hasOlder = data.hasOlder;
      const initial = !page.loaded;
      if (id === selectedId) {
        if (initial || changed) renderHistory(older);
        renderControls();
        renderNavigation();
        if (initial) history.scrollTop = history.scrollHeight;
      }
      page.loaded = true;
      if (id === selectedId) {
        renderControls();
        await markRead();
      }
      renderRequests();
      if (id === selectedId && !drafts.get(id)?.failed) clearError();
    } catch (error) {
      errorMessage(error, epoch);
    } finally {
      page.loading = false;
      if (epoch === generation && id === selectedId) renderControls();
    }
  }

  async function loadContexts(more = false) {
    if (!username || listLoading || (more && nextOffset === null)) return;
    const epoch = generation;
    listLoading = true;
    try {
      const data = await api('/api/message-contexts', {query: more ? {offset: nextOffset} : null});
      if (epoch !== generation) return;
      const ordered = new Map(data.contexts.map(item => [item.contextId, item]));
      for (const [id, item] of contexts) if (!ordered.has(id)) ordered.set(id, item);
      contexts = more ? new Map([...contexts, ...data.contexts.map(item => [item.contextId, item])]) : ordered;
      nextOffset = data.nextOffset;
      const count = data.unreadCount + data.requestCount;
      element('chatBadge').textContent = count > 99 ? '99+' : String(count);
      element('chatBadge').classList.toggle('hidden', count === 0);
      renderNavigation();
      renderRequests();
      renderControls();
    } catch (error) {
      errorMessage(error, epoch);
    } finally {
      if (epoch === generation) listLoading = false;
    }
  }

  function setOpen(open) {
    dock.classList.toggle('hidden', !open);
    element('chatLauncher').setAttribute('aria-expanded', String(open));
    clearTimeout(timer);
    dockEpoch++;
    const epoch = dockEpoch;
    if (open) timer = setTimeout(() => tick(epoch), 2500);
  }

  async function chooseContext(id) {
    if (selectedId) {
      const draft = drafts.get(selectedId);
      if (!draft?.sending && !draft?.failed) {
        if (input.value) drafts.set(selectedId, {body: input.value});
        else drafts.delete(selectedId);
      }
    }
    selectedId = id;
    input.value = drafts.get(id)?.body || '';
    clearError();
    history.scrollTop = history.scrollHeight;
    renderNavigation();
    renderHistory();
    await loadHistory(id);
  }

  async function requestAction(action, decision) {
    const item = current();
    if (!item || actionLoading) return;
    const epoch = generation;
    actionLoading = true;
    renderControls();
    try {
      const data = await api('/api/message-contexts/' + item.contextId + '/' + action, {
        method: 'POST', data: decision ? {decision} : {}
      });
      if (epoch !== generation) return;
      contexts.set(item.contextId, data.context);
      clearError();
      renderControls();
      renderRequests();
      await loadContexts();
    } catch (error) {
      errorMessage(error, epoch);
    } finally {
      if (epoch === generation) {
        actionLoading = false;
        renderControls();
      }
    }
  }

  async function openContext(id) {
    if (!username) return;
    const epoch = generation;
    try {
      const data = await api('/api/message-contexts/' + id);
      if (epoch !== generation) return;
      contexts.set(id, data.context);
      setOpen(true);
      await chooseContext(id);
      if (epoch !== generation || selectedId !== id) return;
      if (!data.context.readOnly && ['none', 'declined'].includes(data.context.requestState)) {
        await requestAction('request');
      }
    } catch (error) {
      errorMessage(error, epoch);
    }
  }

  async function tick(epoch) {
    if (epoch !== dockEpoch || !visible() || !username) return;
    if (!document.hidden) {
      await loadContexts();
      if (epoch !== dockEpoch) return;
      if (selectedId) await loadHistory(selectedId);
    }
    if (epoch === dockEpoch && visible() && username) timer = setTimeout(() => tick(epoch), 2500);
  }

  function setUser(value) {
    if (username === value) return;
    username = value;
    generation++;
    contexts.clear();
    pages.clear();
    drafts.clear();
    selectedId = null;
    nextOffset = null;
    listLoading = false;
    actionLoading = false;
    input.value = '';
    clearError();
    setOpen(false);
    element('chatLauncher').classList.toggle('hidden', !value);
    element('chatBadge').classList.add('hidden');
    renderRequests();
    renderNavigation();
    renderHistory();
    if (value) loadContexts();
  }

  async function refresh() {
    if (!username || document.hidden) return;
    await loadContexts();
    if (visible() && selectedId) await loadHistory(selectedId);
  }

  element('chatForm').addEventListener('submit', async event => {
    event.preventDefault();
    const item = current();
    if (!item || item.readOnly || item.requestState !== 'accepted') return;
    const id = selectedId;
    const epoch = generation;
    let draft = drafts.get(id);
    if (!draft?.clientId) {
      if (!input.value.trim() || [...input.value].length > 4000) {
        errorMessage(new Error('Write a message using 1–4,000 characters.'), epoch);
        return;
      }
      const bytes = crypto.getRandomValues(new Uint8Array(16));
      draft = {body: input.value, clientId: [...bytes].map(byte => byte.toString(16).padStart(2, '0')).join('')};
      drafts.set(id, draft);
    }
    if (draft.sending) return;
    draft.sending = true;
    draft.failed = false;
    renderControls();
    try {
      const data = await api('/api/message-contexts/' + id + '/messages', {
        method: 'POST', data: {body: draft.body, client_message_id: draft.clientId}
      });
      if (epoch !== generation) return;
      pageFor(id).messages.set(data.message.messageId, data.message);
      reconcileDraft(id, [data.message]);
      if (selectedId === id) {
        renderHistory();
        history.scrollTop = history.scrollHeight;
      }
      clearError();
      await loadHistory(id);
    } catch (error) {
      if (epoch !== generation) return;
      draft.sending = false;
      if (error.status && error.status < 500) {
        // An explicit rejection was not saved; allow the sender to revise it.
        drafts.set(id, {body: draft.body});
      } else {
        // A lost response may hide a successful commit. Reuse its original ID.
        draft.failed = true;
      }
      errorMessage(error, epoch);
    } finally {
      if (epoch === generation && selectedId === id) renderControls();
    }
  });

  input.addEventListener('input', () => {
    if (selectedId) drafts.set(selectedId, {body: input.value});
  });
  element('chatContexts').addEventListener('change', event => chooseContext(event.target.value));
  element('chatLauncher').addEventListener('click', async () => {
    setOpen(!visible());
    if (!visible()) return;
    await loadContexts();
    if (!selectedId && contexts.size) await chooseContext(contexts.keys().next().value);
    else if (selectedId) await loadHistory(selectedId);
  });
  element('chatClose').addEventListener('click', () => setOpen(false));
  element('chatMinimize').addEventListener('click', () => setOpen(false));
  element('chatRequest').addEventListener('click', () => requestAction('request'));
  element('chatAccept').addEventListener('click', () => requestAction('decision', 'accepted'));
  element('chatDecline').addEventListener('click', () => requestAction('decision', 'declined'));
  element('chatMoreContexts').addEventListener('click', () => loadContexts(true));
  element('chatOlder').addEventListener('click', () => loadHistory(selectedId, true));
  history.addEventListener('scroll', () => markRead());
  document.addEventListener('click', event => {
    const button = event.target.closest('[data-message-context]');
    if (button) openContext(button.dataset.messageContext);
  });
  document.addEventListener('visibilitychange', () => {
    if (!document.hidden && username) refresh();
  });
  window.addEventListener('focus', () => {
    if (username) refresh();
  });
  return {setUser, refresh};
})();
