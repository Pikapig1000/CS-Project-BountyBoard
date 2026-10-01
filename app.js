const tasks = [
  { title: 'Design a visual identity for a new coffee roaster', category: 'Design', budget: 1200, time: '2 days ago', provider: 'Sasha Lin', initials: 'SL', rating: '5.0', reviews: 18, tags: ['Brand identity', 'Logo design'], color: 'pink' },
  { title: 'Build a clean, fast landing page for our beta launch', category: 'Development', budget: 850, time: '4 hours ago', provider: 'Noah Wright', initials: 'NW', rating: '4.9', reviews: 31, tags: ['Webflow', 'Responsive'], color: 'blue' },
  { title: 'Write a thoughtful guide to modern city cycling', category: 'Writing', budget: 400, time: '1 day ago', provider: 'Maya Ortiz', initials: 'MO', rating: '5.0', reviews: 12, tags: ['Article', 'Research'], color: 'yellow' },
  { title: 'Create an email launch sequence for a wellness app', category: 'Marketing', budget: 600, time: '6 hours ago', provider: 'Finn Ross', initials: 'FR', rating: '4.8', reviews: 9, tags: ['Email', 'Copywriting'], color: 'green' },
  { title: 'Organize our customer research into useful insights', category: 'Business', budget: 500, time: '3 days ago', provider: 'Anna Lee', initials: 'AL', rating: '4.9', reviews: 24, tags: ['Research', 'Strategy'], color: 'purple' },
  { title: 'Illustrate a playful set of icons for a mobile app', category: 'Design', budget: 700, time: '5 hours ago', provider: 'Iris Vale', initials: 'IV', rating: '5.0', reviews: 7, tags: ['Illustration', 'UI design'], color: 'orange' }
];
let category = 'All', query = '', sort = 'recommended';
const list = document.querySelector('#taskList');
function taskCard(task) {
  return `<article class="task-card"><div class="task-main"><div class="task-meta"><span class="category-pill ${task.color}">${task.category}</span><time>${task.time}</time></div><h3>${task.title}</h3><div class="tags">${task.tags.map(t => `<span>${t}</span>`).join('')}</div><div class="provider"><span class="profile-gradient ${task.color}">${task.initials}</span><span>Posted by <strong>${task.provider}</strong></span><span class="rating">★ ${task.rating} <small>(${task.reviews})</small></span></div></div><div class="task-side"><div><small>FIXED BOUNTY</small><strong>$${task.budget.toLocaleString()}</strong></div><button class="message-task" data-person="${task.provider}" data-initials="${task.initials}">Message <span>→</span></button></div></article>`;
}
function render() {
  let filtered = tasks.filter(t => (category === 'All' || t.category === category) && `${t.title} ${t.category} ${t.tags.join(' ')}`.toLowerCase().includes(query.toLowerCase()));
  if (sort === 'highest') filtered.sort((a,b) => b.budget - a.budget);
  if (sort === 'newest') filtered.sort((a,b) => tasks.indexOf(a) - tasks.indexOf(b));
  list.innerHTML = filtered.map(taskCard).join('');
  document.querySelector('#resultCount').textContent = filtered.length || '0';
  document.querySelector('#emptyState').hidden = filtered.length > 0;
  document.querySelector('#loadMore').hidden = filtered.length === 0;
}
document.querySelectorAll('.category-card').forEach(button => button.addEventListener('click', () => { category = button.dataset.category; document.querySelectorAll('.category-card').forEach(b => b.classList.toggle('selected', b === button)); render(); }));
document.querySelector('#taskSearch').addEventListener('input', e => { query = e.target.value; render(); });
document.querySelector('#searchButton').addEventListener('click', render);
document.querySelectorAll('[data-query]').forEach(b => b.addEventListener('click', () => { document.querySelector('#taskSearch').value = b.dataset.query; query = b.dataset.query; render(); document.querySelector('.task-section').scrollIntoView({behavior:'smooth'}); }));
document.querySelector('#sortTasks').addEventListener('change', e => { sort = e.target.value; render(); });
document.querySelector('#clearFilters').addEventListener('click', () => { category = 'All'; query = ''; document.querySelector('#taskSearch').value = ''; document.querySelectorAll('.category-card').forEach(b => b.classList.toggle('selected', b.dataset.category === 'All')); render(); });
const taskModal = document.querySelector('#taskModal'); document.querySelector('#postTask').onclick = () => taskModal.showModal();
document.querySelector('#createTask').onclick = (e) => { const title = document.querySelector('#newTaskTitle').value, budget = Number(document.querySelector('#newTaskBudget').value), cat = document.querySelector('#newTaskCategory').value; if(!title || !budget) return; tasks.unshift({title, budget, category:cat, time:'Just now', provider:'Alex Morgan', initials:'AM',rating:'5.0',reviews:4,tags:[cat, 'New bounty'], color:'purple'}); taskModal.close(); document.querySelector('#newTaskTitle').value=''; document.querySelector('#newTaskBudget').value=''; category='All'; query=''; render(); };
const msgModal = document.querySelector('#messageModal');
document.addEventListener('click', e => { const btn = e.target.closest('.message-task'); if(btn){ document.querySelector('#chatName').textContent = btn.dataset.person; document.querySelector('.chat-head .profile-gradient').textContent = btn.dataset.initials; msgModal.showModal(); } });
document.querySelector('#closeMessage').onclick = () => msgModal.close();
document.querySelector('#compose').addEventListener('submit', e => { e.preventDefault(); const input = e.currentTarget.querySelector('input'); if(input.value.trim()) { const bubble = document.createElement('div'); bubble.className='message sent'; bubble.textContent=input.value; document.querySelector('.messages').append(bubble); input.value=''; } });
document.querySelector('#reviewButton').onclick = () => document.querySelector('#reviews').scrollIntoView({behavior:'smooth'});
render();
