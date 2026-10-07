const state = {
  user: null,
  tasks: [],
  category: 'All',
  query: '',
  sort: 'recommended'
};

const colors = {
  'Yard Work': 'green',
  'Pet Care': 'yellow',
  Childcare: 'pink',
  Cleaning: 'blue',
  'Errands & Moving': 'orange'
};

const taskList = document.querySelector('#taskList');
const activityContent = document.querySelector('#activityContent');
const toast = document.querySelector('#toast');

async function api(path, { method = 'GET', data } = {}) {
  const options = { method, headers: {} };
  if (data) {
    options.headers['Content-Type'] = 'application/x-www-form-urlencoded;charset=UTF-8';
    options.body = new URLSearchParams(data).toString();
  }
  const response = await fetch(path, options);
  let payload = {};
  try { payload = await response.json(); } catch (_) {}
  if (!response.ok) throw new Error(payload.error || `Request failed (${response.status})`);
  return payload;
}

function showToast(message, type = 'success') {
  toast.textContent = message;
  toast.className = `toast show ${type}`;
  clearTimeout(showToast.timer);
  showToast.timer = setTimeout(() => { toast.className = 'toast'; }, 3000);
}

function initials(name) {
  return name.split(/\s+/).filter(Boolean).slice(0, 2).map(part => part[0].toUpperCase()).join('') || '?';
}

function formatDate(value) {
  if (!value) return 'No deadline';
  const d = new Date(`${value}T12:00:00`);
  return Number.isNaN(d.getTime()) ? value : d.toLocaleDateString(undefined, { month: 'short', day: 'numeric', year: 'numeric' });
}

function formatStatus(status) {
  return status ? status[0].toUpperCase() + status.slice(1) : '';
}

function updateNav() {
  const loggedIn = Boolean(state.user);
  document.querySelector('#loginButton').hidden = loggedIn;
  document.querySelector('#registerButton').hidden = loggedIn;
  document.querySelector('#logoutButton').hidden = !loggedIn;
  document.querySelector('#userChip').hidden = !loggedIn;
  document.querySelector('#editProfileButton').hidden = !loggedIn;
  document.querySelector('#postTask').hidden = !(state.user?.role === 'host');

  if (loggedIn) {
    const chip = document.querySelector('#userChip');
    chip.textContent = `${state.user.displayName} · ${state.user.role}`;
    chip.title = `@${state.user.username}`;
  }
}

function updateCategoryCounts() {
  document.querySelectorAll('[data-count]').forEach(el => {
    const cat = el.dataset.count;
    const count = cat === 'All' ? state.tasks.length : state.tasks.filter(task => task.category === cat).length;
    el.textContent = `${count} open`;
  });
}

function taskCard(task) {
  const color = colors[task.category] || 'purple';
  let action = '';
  if (!state.user) {
    action = '<button class="message-task task-action" data-action="login">Sign in to apply <span>→</span></button>';
  } else if (state.user.role === 'client') {
    if (task.applicationStatus) {
      action = `<button class="message-task" disabled>${formatStatus(task.applicationStatus)}</button>`;
    } else {
      action = `<button class="message-task task-action" data-action="apply" data-task-id="${task.id}">Apply <span>→</span></button>`;
    }
  } else if (task.isOwner) {
    action = '<span class="owner-label">Your task</span>';
  } else {
    action = '<span class="owner-label">Host view</span>';
  }

  const rating = task.hostReviewCount ? `★ ${Number(task.hostRating).toFixed(1)} <small>(${task.hostReviewCount})</small>` : 'No reviews yet';
  return `
    <article class="task-card">
      <div class="task-main">
        <div class="task-meta"><span class="category-pill ${color}">${task.category}</span><time>Due ${formatDate(task.deadline)}</time></div>
        <h3>${escapeHtml(task.title)}</h3>
        <p class="task-description">${escapeHtml(task.description)}</p>
        <div class="tags"><span>${escapeHtml(task.paymentMethod)}</span><span>Fixed amount</span></div>
        <div class="provider">
          <span class="profile-gradient ${color}">${initials(task.hostName)}</span>
          <span>Posted by <strong>${escapeHtml(task.hostName)}</strong></span>
          <button class="rating review-link" data-user-id="${task.hostId}" data-user-name="${escapeAttribute(task.hostName)}">${rating}</button>
        </div>
      </div>
      <div class="task-side">
        <div><small>FIXED BOUNTY</small><strong>$${Number(task.budget).toLocaleString()}</strong><small>${escapeHtml(task.paymentMethod)}</small></div>
        ${action}
      </div>
    </article>`;
}

function escapeHtml(value) {
  return String(value ?? '').replace(/[&<>'"]/g, ch => ({'&':'&amp;','<':'&lt;','>':'&gt;',"'":'&#39;','"':'&quot;'}[ch]));
}
function escapeAttribute(value) { return escapeHtml(value); }

function renderTasks() {
  let filtered = state.tasks.filter(task => {
    const categoryMatch = state.category === 'All' || task.category === state.category;
    const haystack = `${task.title} ${task.description} ${task.category} ${task.hostName} ${task.paymentMethod}`.toLowerCase();
    return categoryMatch && haystack.includes(state.query.toLowerCase());
  });

  if (state.sort === 'highest') filtered.sort((a, b) => b.budget - a.budget);
  if (state.sort === 'deadline') filtered.sort((a, b) => (a.deadline || '9999-12-31').localeCompare(b.deadline || '9999-12-31'));

  taskList.innerHTML = filtered.map(taskCard).join('');
  document.querySelector('#resultCount').textContent = filtered.length;
  document.querySelector('#emptyState').hidden = filtered.length > 0;
  updateCategoryCounts();
}

async function loadTasks() {
  const { tasks } = await api('/api/tasks');
  state.tasks = tasks;
  renderTasks();
}

function activityEmpty(title, message) {
  return `<div class="signin-prompt"><h3>${escapeHtml(title)}</h3><p>${escapeHtml(message)}</p></div>`;
}

function hostActivityCard(task) {
  const canReview = task.status === 'completed' && !task.reviewed;
  return `
    <article class="activity-card">
      <div>
        <span class="status-pill status-${task.status}">${formatStatus(task.status)}</span>
        <h3>${escapeHtml(task.title)}</h3>
        <p>$${task.budget.toLocaleString()} · ${escapeHtml(task.paymentMethod)} · Due ${formatDate(task.deadline)}</p>
        ${task.assignedClient ? `<p>Assigned to <strong>${escapeHtml(task.assignedClient)}</strong></p>` : `<p>${task.applicationCount} applicant${task.applicationCount === 1 ? '' : 's'}</p>`}
      </div>
      <div class="activity-actions">
        ${task.status === 'open' ? `<button class="secondary-button" data-action="view-applicants" data-task-id="${task.id}">Applicants (${task.applicationCount})</button><button class="danger-button" data-action="cancel" data-task-id="${task.id}">Cancel</button>` : ''}
        ${task.status === 'assigned' && !task.hostCompleted ? `<button class="post-button" data-action="complete" data-task-id="${task.id}">Mark complete</button>` : ''}
        ${task.status === 'assigned' && task.hostCompleted ? '<span class="waiting-note">Waiting for Client confirmation</span>' : ''}
        ${canReview ? `<button class="post-button" data-action="review" data-task-id="${task.id}">Leave review</button>` : ''}
        ${task.status === 'completed' && task.reviewed ? '<span class="waiting-note">Review submitted ✓</span>' : ''}
      </div>
    </article>`;
}

function clientActivityCard(item) {
  const canReview = item.taskStatus === 'completed' && item.applicationStatus === 'accepted' && !item.reviewed;
  return `
    <article class="activity-card">
      <div>
        <span class="status-pill status-${item.applicationStatus}">${formatStatus(item.applicationStatus)}</span>
        <h3>${escapeHtml(item.title)}</h3>
        <p>Host: <strong>${escapeHtml(item.hostName)}</strong> · $${item.budget.toLocaleString()} · ${escapeHtml(item.paymentMethod)}</p>
        <p>Task status: ${formatStatus(item.taskStatus)} · Due ${formatDate(item.deadline)}</p>
      </div>
      <div class="activity-actions">
        ${item.applicationStatus === 'accepted' && item.taskStatus === 'assigned' && !item.clientCompleted ? `<button class="post-button" data-action="complete" data-task-id="${item.taskId}">Mark complete</button>` : ''}
        ${item.applicationStatus === 'accepted' && item.taskStatus === 'assigned' && item.clientCompleted ? '<span class="waiting-note">Waiting for Host confirmation</span>' : ''}
        ${canReview ? `<button class="post-button" data-action="review" data-task-id="${item.taskId}">Leave review</button>` : ''}
        ${item.taskStatus === 'completed' && item.reviewed ? '<span class="waiting-note">Review submitted ✓</span>' : ''}
      </div>
    </article>`;
}

async function renderActivity() {
  if (!state.user) {
    activityContent.innerHTML = `
      <div class="signin-prompt">
        <h3>Sign in to manage your work.</h3>
        <p>Hosts can manage posted tasks and applicants. Clients can track application status and accepted work.</p>
        <button class="post-button" id="activityLogin">Sign in</button>
      </div>`;
    document.querySelector('#activityLogin')?.addEventListener('click', () => openAuth('login'));
    return;
  }

  activityContent.innerHTML = '<p class="loading-copy">Loading your activity…</p>';
  try {
    if (state.user.role === 'host') {
      const { tasks } = await api('/api/my/tasks');
      activityContent.innerHTML = tasks.length ? tasks.map(hostActivityCard).join('') : activityEmpty('No tasks posted yet.', 'Use “Post a task” to create your first listing.');
    } else {
      const { applications } = await api('/api/my/applications');
      activityContent.innerHTML = applications.length ? applications.map(clientActivityCard).join('') : activityEmpty('No applications yet.', 'Browse open tasks and apply to one that fits you.');
    }
  } catch (error) {
    activityContent.innerHTML = activityEmpty('Could not load activity.', error.message);
  }
}

async function refreshAll() {
  await loadTasks();
  await renderActivity();
}

function openAuth(mode = 'login') {
  setAuthMode(mode);
  document.querySelector('#authModal').showModal();
}

function setAuthMode(mode) {
  document.querySelectorAll('.auth-tab').forEach(tab => tab.classList.toggle('selected', tab.dataset.authMode === mode));
  document.querySelector('#loginForm').hidden = mode !== 'login';
  document.querySelector('#registerForm').hidden = mode !== 'register';
}

async function loadSession() {
  try {
    const health = await api('/api/health');
    document.querySelector('#apiIndicator').classList.add('online');
    document.querySelector('#apiIndicator').title = health.service;
    const { user } = await api('/api/me');
    state.user = user;
  } catch (error) {
    document.querySelector('#apiIndicator').classList.add('offline');
    showToast('Could not connect to the C++ backend.', 'error');
  }
  updateNav();
}

async function showApplicants(taskId) {
  const modal = document.querySelector('#applicantsModal');
  const list = document.querySelector('#applicantsList');
  list.innerHTML = '<p class="loading-copy">Loading applicants…</p>';
  modal.showModal();
  try {
    const { applications } = await api(`/api/tasks/${taskId}/applications`);
    if (!applications.length) {
      list.innerHTML = '<p class="empty-copy">No one has applied to this task yet.</p>';
      return;
    }
    list.innerHTML = applications.map(app => `
      <article class="applicant-row">
        <div><strong>${escapeHtml(app.clientName)}</strong><small>@${escapeHtml(app.username)} · ${app.reviewCount ? `★ ${Number(app.rating).toFixed(1)} (${app.reviewCount})` : 'No reviews yet'}</small></div>
        <div class="applicant-actions">
          <span class="status-pill status-${app.status}">${formatStatus(app.status)}</span>
          ${app.status === 'pending' ? `<button class="secondary-button" data-app-decision="rejected" data-app-id="${app.id}">Reject</button><button class="post-button" data-app-decision="accepted" data-app-id="${app.id}">Accept</button>` : ''}
        </div>
      </article>`).join('');
  } catch (error) {
    list.innerHTML = `<p class="empty-copy">${escapeHtml(error.message)}</p>`;
  }
}

async function showUserReviews(userId, userName) {
  const modal = document.querySelector('#reviewsModal');
  const list = document.querySelector('#reviewsList');
  document.querySelector('#reviewsTitle').textContent = `${userName} — reviews`;
  list.innerHTML = '<p class="loading-copy">Loading reviews…</p>';
  modal.showModal();
  try {
    const { reviews } = await api(`/api/users/${userId}/reviews`);
    list.innerHTML = reviews.length ? reviews.map(review => `
      <article class="stored-review"><div class="stars">${'★'.repeat(review.rating)}${'☆'.repeat(5 - review.rating)}</div><p>${escapeHtml(review.comment)}</p><small>${escapeHtml(review.reviewerName)} · ${escapeHtml(review.taskTitle)}</small></article>`).join('') : '<p class="empty-copy">No reviews yet.</p>';
  } catch (error) {
    list.innerHTML = `<p class="empty-copy">${escapeHtml(error.message)}</p>`;
  }
}

document.querySelector('#loginButton').addEventListener('click', () => openAuth('login'));
document.querySelector('#registerButton').addEventListener('click', () => openAuth('register'));
document.querySelector('#postTask').addEventListener('click', () => document.querySelector('#taskModal').showModal());
document.querySelector('#editProfileButton').addEventListener('click', () => {
  document.querySelector('#profileForm [name="displayName"]').value = state.user?.displayName || '';
  document.querySelector('#profileModal').showModal();
});

document.querySelectorAll('[data-close]').forEach(button => button.addEventListener('click', () => document.querySelector(`#${button.dataset.close}`).close()));
document.querySelectorAll('.auth-tab').forEach(tab => tab.addEventListener('click', () => setAuthMode(tab.dataset.authMode)));

document.querySelector('#loginForm').addEventListener('submit', async event => {
  event.preventDefault();
  const form = new FormData(event.currentTarget);
  try {
    const { user } = await api('/api/login', { method: 'POST', data: Object.fromEntries(form) });
    state.user = user;
    document.querySelector('#authModal').close();
    updateNav();
    showToast(`Welcome back, ${user.displayName}.`);
    await refreshAll();
  } catch (error) { showToast(error.message, 'error'); }
});

document.querySelector('#registerForm').addEventListener('submit', async event => {
  event.preventDefault();
  const form = new FormData(event.currentTarget);
  try {
    const { user } = await api('/api/register', { method: 'POST', data: Object.fromEntries(form) });
    state.user = user;
    document.querySelector('#authModal').close();
    updateNav();
    showToast('Account created successfully.');
    await refreshAll();
  } catch (error) { showToast(error.message, 'error'); }
});

document.querySelector('#logoutButton').addEventListener('click', async () => {
  try { await api('/api/logout', { method: 'POST' }); } catch (_) {}
  state.user = null;
  updateNav();
  showToast('Signed out.');
  await refreshAll();
});

document.querySelector('#taskForm').addEventListener('submit', async event => {
  event.preventDefault();
  const formElement = event.currentTarget;
  const form = new FormData(formElement);
  try {
    await api('/api/tasks', { method: 'POST', data: Object.fromEntries(form) });
    formElement.reset();
    document.querySelector('#taskModal').close();
    showToast('Task published.');
    await refreshAll();
  } catch (error) { showToast(error.message, 'error'); }
});

document.querySelector('#profileForm').addEventListener('submit', async event => {
  event.preventDefault();
  const form = new FormData(event.currentTarget);
  try {
    const { user } = await api('/api/profile', { method: 'POST', data: Object.fromEntries(form) });
    state.user = user;
    document.querySelector('#profileModal').close();
    updateNav();
    showToast('Profile updated.');
  } catch (error) { showToast(error.message, 'error'); }
});

document.querySelector('#reviewForm').addEventListener('submit', async event => {
  event.preventDefault();
  const formElement = event.currentTarget;
  const form = new FormData(formElement);
  const taskId = form.get('taskId');
  try {
    await api(`/api/tasks/${taskId}/review`, { method: 'POST', data: { rating: form.get('rating'), comment: form.get('comment') } });
    formElement.reset();
    document.querySelector('#reviewModal').close();
    showToast('Review submitted.');
    await refreshAll();
  } catch (error) { showToast(error.message, 'error'); }
});

document.querySelectorAll('.category-card').forEach(button => button.addEventListener('click', () => {
  state.category = button.dataset.category;
  document.querySelectorAll('.category-card').forEach(item => item.classList.toggle('selected', item === button));
  renderTasks();
}));

document.querySelector('#taskSearch').addEventListener('input', event => { state.query = event.target.value; renderTasks(); });
document.querySelector('#searchButton').addEventListener('click', renderTasks);
document.querySelectorAll('[data-query]').forEach(button => button.addEventListener('click', () => {
  document.querySelector('#taskSearch').value = button.dataset.query;
  state.query = button.dataset.query;
  renderTasks();
  document.querySelector('.task-section').scrollIntoView({ behavior: 'smooth' });
}));
document.querySelector('#sortTasks').addEventListener('change', event => { state.sort = event.target.value; renderTasks(); });
document.querySelector('#clearFilters').addEventListener('click', () => {
  state.category = 'All'; state.query = ''; document.querySelector('#taskSearch').value = '';
  document.querySelectorAll('.category-card').forEach(button => button.classList.toggle('selected', button.dataset.category === 'All'));
  renderTasks();
});

document.addEventListener('click', async event => {
  const actionButton = event.target.closest('[data-action]');
  if (actionButton) {
    const action = actionButton.dataset.action;
    const taskId = actionButton.dataset.taskId;
    if (action === 'login') return openAuth('login');
    if (action === 'apply') {
      try { await api(`/api/tasks/${taskId}/apply`, { method: 'POST' }); showToast('Application submitted.'); await refreshAll(); }
      catch (error) { showToast(error.message, 'error'); }
    }
    if (action === 'view-applicants') showApplicants(taskId);
    if (action === 'cancel') {
      if (!confirm('Cancel this open task?')) return;
      try { await api(`/api/tasks/${taskId}/cancel`, { method: 'POST' }); showToast('Task cancelled.'); await refreshAll(); }
      catch (error) { showToast(error.message, 'error'); }
    }
    if (action === 'complete') {
      try {
        const result = await api(`/api/tasks/${taskId}/complete`, { method: 'POST' });
        showToast(result.completed ? 'Task completed by both users.' : 'Your completion was recorded.');
        await refreshAll();
      } catch (error) { showToast(error.message, 'error'); }
    }
    if (action === 'review') {
      document.querySelector('#reviewForm [name="taskId"]').value = taskId;
      document.querySelector('#reviewModal').showModal();
    }
  }

  const reviewLink = event.target.closest('.review-link');
  if (reviewLink) showUserReviews(reviewLink.dataset.userId, reviewLink.dataset.userName);

  const decisionButton = event.target.closest('[data-app-decision]');
  if (decisionButton) {
    try {
      await api(`/api/applications/${decisionButton.dataset.appId}/decision`, { method: 'POST', data: { decision: decisionButton.dataset.appDecision } });
      showToast(`Application ${decisionButton.dataset.appDecision}.`);
      document.querySelector('#applicantsModal').close();
      await refreshAll();
    } catch (error) { showToast(error.message, 'error'); }
  }
});

(async function init() {
  await loadSession();
  try { await refreshAll(); }
  catch (error) {
    taskList.innerHTML = `<p class="empty-copy">${escapeHtml(error.message)}</p>`;
  }
})();
