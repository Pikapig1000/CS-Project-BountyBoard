// Bounty Board browser logic: communicates with the C++ API, renders tasks/activity, and manages authentication, profiles, and reviews.
const state={me:null,tasks:[],category:'All',search:'',sort:'newest',authEpoch:0,refreshing:false};
const $=s=>document.querySelector(s);
const $$=s=>Array.from(document.querySelectorAll(s));
const escapeHtml=value=>String(value??'').replace(/[&<>'"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;',"'":'&#39;','"':'&quot;'}[c]));
const money=value=>new Intl.NumberFormat('en-US',{style:'currency',currency:'USD',maximumFractionDigits:2}).format(Number(value||0));
const stars=value=>{const n=Math.max(0,Math.min(5,Math.round(Number(value||0))));return '★'.repeat(n)+'☆'.repeat(5-n)};
const initials=name=>String(name||'?').split(/\s+/).filter(Boolean).slice(0,2).map(x=>x[0]).join('').toUpperCase();
const categoryColor=category=>({'Yard Work':'green','Pet Care':'blue','Childcare':'pink','Errands & Moving':'yellow','Misc':'purple'}[category]||'orange');

// Sends requests to the C++ backend and returns the JSON response.
async function api(path,{method='GET',data=null,query=null}={}){
  let url=path;
  if(query){const qs=new URLSearchParams();Object.entries(query).forEach(([k,v])=>{if(v!==null&&v!==undefined&&v!=='')qs.set(k,v)});const text=qs.toString();if(text)url+=`?${text}`}
  const options={method,headers:{'Accept':'application/json'},cache:'no-store'};
  if(data){options.headers['Content-Type']='application/x-www-form-urlencoded;charset=UTF-8';options.body=new URLSearchParams(data).toString()}
  const response=await fetch(url,options);
  const text=await response.text();
  let payload={};try{payload=text?JSON.parse(text):{}}catch{payload={error:text||`HTTP ${response.status}`}}
  if(!response.ok){const error=new Error(payload.error||`Request failed (${response.status})`);error.status=response.status;throw error;}
  return payload;
}

function showToast(message,error=false){const toast=$('#toast');toast.textContent=message;toast.classList.toggle('error',error);toast.classList.remove('hidden');clearTimeout(showToast.timer);showToast.timer=setTimeout(()=>toast.classList.add('hidden'),3200)}
function openModal(id){const modal=$(`#${id}`);if(modal&&!modal.open)modal.showModal()}
function closeModal(id){const modal=$(`#${id}`);if(modal?.open)modal.close()}

// Switches between the Browse and Activity views.
function switchView(view){
  $('#browseView').classList.toggle('hidden',view!=='browse');$('#activityView').classList.toggle('hidden',view!=='activity');
  $$('.nav-link').forEach(b=>b.classList.toggle('active',b.dataset.view===view));
  if(view==='activity')loadActivity();
  window.scrollTo({top:0,behavior:'smooth'});
}

// Loads the currently signed-in account and updates the navigation.
async function loadMe(){
  const epoch=state.authEpoch;
  try{const data=await api('/api/me');if(epoch!==state.authEpoch)return;state.me=data.user||null;renderAccount()}
  catch(e){if(epoch===state.authEpoch){state.me=null;renderAccount()}}
}

// Renders the correct account controls for signed-in or signed-out users.
function renderAccount(){
  window.messaging?.setUser(state.me?.username||null);
  const area=$('#accountArea');
  if(!state.me){area.innerHTML='<button class="secondary-button" id="loginButton" type="button">Sign in</button>';renderHeroActivity();return}
  renderHeroActivity();
  area.innerHTML=`<button class="account-chip" data-profile-user="${escapeHtml(state.me.username)}" type="button" title="View your profile and reviews"><strong>${escapeHtml(state.me.displayName)}</strong><small>${escapeHtml(state.me.role)} · ${Number(state.me.rating||0).toFixed(1)} ★</small></button>${state.me.role==='host'?'<button class="post-button" id="postTaskButton" type="button">Post task +</button>':''}<button class="secondary-button" id="logoutButton" type="button">Log out</button>`;
}

// Updates the homepage Activity panel with the user's currently assigned tasks.
function renderHeroActivity(tasks=null){
  const title=$('#heroActivityTitle'),status=$('#heroActivityStatus'),list=$('#heroChecklist'),button=$('#heroActivityButton');
  if(!title||!status||!list||!button)return;

  if(!state.me){
    status.textContent='SIGNED OUT';
    title.textContent='Sign in to view your activity.';
    list.innerHTML='<p class="hero-activity-copy">See the tasks you are currently working on and jump back into your Activity page.</p>';
    button.classList.remove('hidden');
    button.textContent='Sign in →';
    button.dataset.openAuth='';
    delete button.dataset.view;
    return;
  }

  if(tasks===null){
    status.textContent='LOADING';
    title.textContent='Checking your tasks…';
    list.innerHTML='<p class="hero-activity-copy">Your current task status will appear here.</p>';
    button.classList.remove('hidden');
    button.textContent='Open Activity →';
    delete button.dataset.openAuth;
    button.dataset.view='activity';
    return;
  }

  const activeTasks=(tasks||[]).filter(task=>task.status==='assigned');
  delete button.dataset.openAuth;

  if(activeTasks.length===0){
    status.textContent='NO CURRENT TASKS';
    title.textContent='No current tasks.';
    list.innerHTML='<p class="hero-activity-copy">When a task is accepted and in progress, it will appear here.</p>';
    button.classList.add('hidden');
    delete button.dataset.view;
    return;
  }

  button.classList.remove('hidden');

  status.textContent=`${activeTasks.length} IN PROGRESS`;
  title.textContent=activeTasks.length===1?'Task in progress.':'Tasks in progress.';
  const shown=activeTasks.slice(0,3);
  list.innerHTML=shown.map(task=>`
    <div class="hero-task-row">
      <div class="hero-task-name">${escapeHtml(task.title)}</div>
      <span class="hero-task-state">In progress</span>
    </div>`).join('')+
    (activeTasks.length>3?`<p class="hero-more-tasks">+${activeTasks.length-3} more in Activity</p>`:'');
  button.textContent='Open Activity →';
  button.dataset.view='activity';
}

// Loads available tasks from the backend using the current search and category filters.
async function loadTasks(){
  try{
    const query={search:state.search,category:state.category};
    const data=await api('/api/tasks',{query});state.tasks=data.tasks||[];renderTasks();
  }catch(e){showToast(e.message,true)}
}

// Sorts the currently loaded tasks for display.
function sortedTasks(){
  const tasks=[...state.tasks];
  if(state.sort==='highest')tasks.sort((a,b)=>Number(b.budget)-Number(a.budget));
  else tasks.sort((a,b)=>Number(b.id)-Number(a.id));
  return tasks;
}

// Builds one task row with location, rating, payment, and action controls.
function taskCard(task){
  const remote=task.workMode==='remote',color=categoryColor(task.category);
  const location=remote
    ?`<span class="pill remote-pill"><i class="remote-dot"></i> Remote</span>`
    :`<span class="pill">◎ ${escapeHtml(task.locationLabel||'In person')}</span>`;
  let action='';
  if(!state.me)action='<button class="small-button" data-open-auth type="button">Sign in to apply →</button>';
  else if(state.me.role==='client'&&state.me.username!==task.hostUsername)action=`<button class="small-button success-button" data-apply-task="${task.id}" type="button">Apply <span>→</span></button>`;
  else if(state.me.username===task.hostUsername)action=`<button class="small-button danger-button" data-cancel-task="${task.id}" type="button">Cancel task</button>`;
  return `<article class="task-card">
    <div class="task-main">
      <div class="task-meta">
        <span class="category-pill ${color}">${escapeHtml(task.category)}</span>
        ${location}
        <span>${escapeHtml(task.deadline?`Due ${task.deadline}`:'No deadline')}</span>
      </div>
      <h3>${escapeHtml(task.title)}</h3>
      <p>${escapeHtml(task.description)}</p>
      <div class="tags"><span>${escapeHtml(task.paymentMethod)}</span><span>${remote?'Remote work':'In-person task'}</span></div>
      <div class="provider">
        <span class="profile-gradient ${color}">${initials(task.hostDisplayName)}</span>
        <span>Posted by <button class="provider-button" data-profile-user="${escapeHtml(task.hostUsername)}" type="button">${escapeHtml(task.hostDisplayName)}</button></span>
        <span class="rating">★ ${Number(task.hostRating||0).toFixed(1)} <small>(${task.hostReviewCount||0})</small></span>
      </div>
    </div>
    <aside class="task-side">
      <div><small>FIXED AMOUNT</small><strong class="budget">${money(task.budget)}</strong><span class="helper-text">${escapeHtml(task.paymentMethod)}</span></div>
      <div class="task-actions">${action}</div>
    </aside>
  </article>`;
}

// Renders the current task list and empty-state message.
function renderTasks(){const tasks=sortedTasks();$('#resultCount').textContent=tasks.length;$('#taskList').innerHTML=tasks.map(taskCard).join('');$('#emptyState').classList.toggle('hidden',tasks.length!==0)}

// Loads applications, assignments, completion status, and review actions.
async function loadActivity(){
  if(!state.me){$('#signedOutActivity').classList.remove('hidden');$('#signedInActivity').classList.add('hidden');$('#activityCount').classList.add('hidden');renderHeroActivity();return}
  try{
    const epoch=state.authEpoch;
    const data=await api('/api/activity');if(epoch!==state.authEpoch)return;$('#signedOutActivity').classList.add('hidden');$('#signedInActivity').classList.remove('hidden');
    const summary=data.summary||{},tasks=data.tasks||[];renderHeroActivity(tasks);$('#pendingCount').textContent=summary.pending||0;$('#activeCount').textContent=summary.active||0;$('#reviewCount').textContent=summary.reviews||0;
    const total=(summary.pending||0)+(summary.active||0)+(summary.reviews||0);$('#activityCount').textContent=total;$('#activityCount').classList.toggle('hidden',total===0);
    const apps=data.applications||[];$('#activityApplications').innerHTML=apps.length?apps.map(a=>`<article class="activity-item"><strong>${escapeHtml(a.title)}</strong><p>${escapeHtml(a.text)}</p><span class="status ${escapeHtml(a.status)}">${escapeHtml(a.status)}</span><div class="activity-item-actions"><button class="small-button" data-profile-user="${escapeHtml(a.otherUsername)}" type="button">View profile & reviews</button>${a.canDecide?`<button class="small-button success-button" data-app-decision="${a.applicationId}" data-decision="accepted" type="button">Accept</button><button class="small-button danger-button" data-app-decision="${a.applicationId}" data-decision="rejected" type="button">Reject</button>`:''}${a.canWithdraw?`<button class="small-button danger-button" data-withdraw-application="${a.applicationId}" type="button">Withdraw application</button>`:''}</div></article>`).join(''):'<p class="helper-text">No application activity yet.</p>';
    $('#activityTasks').innerHTML=tasks.length?tasks.map(t=>`<article class="activity-item"><strong>${escapeHtml(t.title)}</strong><p>${escapeHtml(t.relationship)} · ${money(t.budget)} · <span class="status ${escapeHtml(t.status)}">${escapeHtml(t.status)}</span></p>${t.assignedTo?`<p>Working with <button class="person-link" data-profile-user="${escapeHtml(t.otherUsername)}" type="button">${escapeHtml(t.assignedTo)}</button></p>`:''}<div class="activity-item-actions">${t.otherUsername?`<button class="small-button" data-profile-user="${escapeHtml(t.otherUsername)}" type="button">View profile & reviews</button>`:''}${messageButton(t)}${t.canComplete?`<button class="small-button success-button" data-complete-task="${t.id}" type="button">Mark my side complete</button>`:''}${t.canReview?`<button class="small-button" data-review-task="${t.id}" data-reviewed-user="${escapeHtml(t.reviewTargetUsername)}" type="button">Leave review</button>`:''}</div></article>`).join(''):'<p class="helper-text">No assigned tasks yet.</p>';
  }catch(e){if(e.status===401){state.authEpoch++;state.me=null;renderAccount();loadActivity()}else showToast(e.message,true)}
}

// Opens a user profile and displays their ratings and review history.
async function openProfile(username){
  const body=$('#profileModalBody');body.innerHTML='<p>Loading profile…</p>';openModal('profileModal');
  try{
    const data=await api(`/api/users/${encodeURIComponent(username)}`),u=data.user,reviews=data.reviews||[],isSelf=state.me?.username===u.username;
    body.innerHTML=`<div class="profile-header"><span class="profile-avatar">${initials(u.displayName)}</span><div><p class="eyebrow">${isSelf?'YOUR PROFILE':'USER PROFILE'}</p><h2>${escapeHtml(u.displayName)}</h2><div class="profile-username">@${escapeHtml(u.username)} · ${escapeHtml(u.role)}</div></div></div><p class="profile-bio">${escapeHtml(u.bio||'No bio added yet.')}</p><div class="profile-stats"><div><strong>${Number(u.rating||0).toFixed(1)}</strong><span>${stars(u.rating)} average</span></div><div><strong>${u.reviewCount||0}</strong><span>reviews received</span></div><div><strong>${u.completedTasks||0}</strong><span>completed tasks</span></div></div>${isSelf?'<button class="secondary-button" data-change-password type="button">Change password</button>':''}<section class="review-history"><p class="eyebrow">REVIEWS RECEIVED</p>${reviews.length?reviews.map(r=>`<article class="review-card"><div class="review-top"><div><strong>${escapeHtml(r.reviewerDisplayName)}</strong><button class="person-link" data-profile-user="${escapeHtml(r.reviewerUsername)}" type="button"> @${escapeHtml(r.reviewerUsername)}</button></div><span class="rating">${stars(r.rating)} ${r.rating}.0</span></div><p>${escapeHtml(r.comment||'No written comment.')}</p><div class="review-meta">${escapeHtml(r.taskTitle)} · ${escapeHtml(r.createdAt)}</div></article>`).join(''):'<p class="helper-text">No reviews yet.</p>'}</section>`;
  }catch(e){body.innerHTML=`<h2>Could not load profile</h2><p>${escapeHtml(e.message)}</p>`}
}


// Refreshes task and activity data without overlapping background updates.
async function refreshVisibleData(){
  if(state.refreshing || document.hidden)return;
  state.refreshing=true;
  try{
    await loadTasks();
    if(state.me){await loadActivity();await window.messaging?.refresh();}
  }finally{state.refreshing=false}
}

// Handles account sign-in and refreshes the page state.
$('#loginForm').addEventListener('submit',async e=>{e.preventDefault();const form=e.currentTarget,button=form.querySelector('button[type="submit"]');button.disabled=true;state.authEpoch++;try{const data=await api('/api/login',{method:'POST',data:Object.fromEntries(new FormData(form))});state.me=data.user;renderAccount();closeModal('authModal');form.reset();showToast(`Welcome back, ${state.me.displayName}.`);await refreshVisibleData()}catch(err){showToast(err.message,true)}finally{button.disabled=false}});
// Handles new account registration and requires agreement to the Terms & Conditions.
$('#registerForm').addEventListener('submit',async e=>{e.preventDefault();const form=e.currentTarget,button=form.querySelector('button[type="submit"]');if(!form.elements.terms_accepted.checked){showToast('You must agree to the Terms & Conditions to create an account.',true);return}button.disabled=true;state.authEpoch++;try{const data=await api('/api/register',{method:'POST',data:Object.fromEntries(new FormData(form))});state.me=data.user;renderAccount();closeModal('authModal');form.reset();showToast('Account created.');await refreshVisibleData()}catch(err){showToast(err.message,true)}finally{button.disabled=false}});

// Handles Host task creation and reloads the task board afterward.
$('#taskForm').addEventListener('submit',async e=>{e.preventDefault();const form=e.currentTarget,button=form.querySelector('button[type="submit"]');button.disabled=true;try{const data=Object.fromEntries(new FormData(form));await api('/api/tasks',{method:'POST',data});closeModal('taskModal');form.reset();form.querySelector('[name="work_mode"][value="in_person"]').checked=true;$('#inPersonFields').classList.remove('hidden');showToast('Task published.');await refreshVisibleData()}catch(err){showToast(err.message,true)}finally{button.disabled=false}});

// Submits a review after an eligible task is completed.
$('#reviewForm').addEventListener('submit',async e=>{e.preventDefault();const form=e.currentTarget,button=form.querySelector('button[type="submit"]');button.disabled=true;try{const data=Object.fromEntries(new FormData(form));const taskId=data.task_id;delete data.task_id;delete data.reviewed_user;await api(`/api/tasks/${taskId}/reviews`,{method:'POST',data});closeModal('reviewModal');form.reset();showToast('Review submitted.');await loadActivity()}catch(err){showToast(err.message,true)}finally{button.disabled=false}});

// Updates the signed-in user’s password through the backend.
$('#passwordForm').addEventListener('submit',async e=>{e.preventDefault();const form=e.currentTarget,data=Object.fromEntries(new FormData(form));if(data.new_password!==data.confirm_password){showToast('New passwords do not match.',true);return}delete data.confirm_password;const button=form.querySelector('button[type="submit"]');button.disabled=true;try{await api('/api/change-password',{method:'POST',data});closeModal('passwordModal');form.reset();showToast('Password updated.')}catch(err){showToast(err.message,true)}finally{button.disabled=false}});

$('#taskSearch').addEventListener('input',e=>{state.search=e.target.value;clearTimeout($('#taskSearch').timer);$('#taskSearch').timer=setTimeout(loadTasks,250)});
$('#searchButton').addEventListener('click',loadTasks);
$('#sortTasks').addEventListener('change',e=>{state.sort=e.target.value;renderTasks()});
$('#refreshActivity').addEventListener('click',loadActivity);
$('#categoryGrid').addEventListener('click',e=>{const button=e.target.closest('[data-category]');if(!button)return;state.category=button.dataset.category;$$('[data-category]').forEach(b=>b.classList.toggle('selected',b===button));loadTasks()});
$$('[name="work_mode"]').forEach(radio=>radio.addEventListener('change',()=>{$('#inPersonFields').classList.toggle('hidden',$('[name="work_mode"]:checked').value==='remote')}));

$$('[data-auth-tab]').forEach(button=>button.addEventListener('click',()=>{$$('[data-auth-tab]').forEach(b=>b.classList.toggle('active',b===button));$('#loginForm').classList.toggle('hidden',button.dataset.authTab!=='login');$('#registerForm').classList.toggle('hidden',button.dataset.authTab!=='register')}));

// One delegated click handler keeps dynamic task/activity/profile buttons stable after every refresh.
document.addEventListener('click',async e=>{
  const close=e.target.closest('[data-close]');if(close){closeModal(close.dataset.close);return}
  if(e.target.closest('[data-open-terms]')){openModal('termsModal');return}
  const view=e.target.closest('[data-view]');if(view){switchView(view.dataset.view);return}
  if(e.target.closest('#loginButton')||e.target.closest('[data-open-auth]')){openModal('authModal');return}
  if(e.target.closest('#postTaskButton')){if(state.me?.role==='host')openModal('taskModal');return}
  if(e.target.closest('#logoutButton')){state.authEpoch++;try{await api('/api/logout',{method:'POST'});}catch{}state.me=null;renderAccount();showToast('Signed out.');await refreshVisibleData();loadActivity();return}
  const profile=e.target.closest('[data-profile-user]');if(profile){await openProfile(profile.dataset.profileUser);return}
  if(e.target.closest('[data-change-password]')){closeModal('profileModal');openModal('passwordModal');return}
  const apply=e.target.closest('[data-apply-task]');if(apply){apply.disabled=true;try{await api(`/api/tasks/${apply.dataset.applyTask}/apply`,{method:'POST'});showToast('Application sent.');await loadActivity()}catch(err){showToast(err.message,true)}finally{apply.disabled=false}return}
  const decision=e.target.closest('[data-app-decision]');if(decision){decision.disabled=true;try{await api(`/api/applications/${decision.dataset.appDecision}/decision`,{method:'POST',data:{decision:decision.dataset.decision}});showToast(`Application ${decision.dataset.decision}.`);await refreshVisibleData()}catch(err){showToast(err.message,true)}finally{decision.disabled=false}return}
  const cancelTask=e.target.closest('[data-cancel-task]');if(cancelTask){if(!confirm('Cancel this task? Pending applications will be closed.'))return;cancelTask.disabled=true;try{await api(`/api/tasks/${cancelTask.dataset.cancelTask}/cancel`,{method:'POST'});showToast('Task cancelled.');await refreshVisibleData()}catch(err){showToast(err.message,true)}finally{cancelTask.disabled=false}return}
  const withdraw=e.target.closest('[data-withdraw-application]');if(withdraw){if(!confirm('Withdraw this application?'))return;withdraw.disabled=true;try{await api(`/api/applications/${withdraw.dataset.withdrawApplication}/withdraw`,{method:'POST'});showToast('Application withdrawn.');await refreshVisibleData()}catch(err){showToast(err.message,true)}finally{withdraw.disabled=false}return}
  const complete=e.target.closest('[data-complete-task]');if(complete){complete.disabled=true;try{await api(`/api/tasks/${complete.dataset.completeTask}/complete`,{method:'POST'});showToast('Your completion is recorded.');await loadActivity()}catch(err){showToast(err.message,true)}finally{complete.disabled=false}return}
  const review=e.target.closest('[data-review-task]');if(review){const form=$('#reviewForm');form.elements.task_id.value=review.dataset.reviewTask;form.elements.reviewed_user.value=review.dataset.reviewedUser;$('#reviewHeading').textContent=`Review @${review.dataset.reviewedUser}`;openModal('reviewModal');return}
});

// Loads the initial account, tasks, and activity when the website starts.
(async function bootstrap(){await loadMe();await loadTasks();await loadActivity();await window.messaging?.refresh();setInterval(()=>refreshVisibleData(),15000);window.addEventListener('focus',()=>refreshVisibleData())})();

// Message actions use the assignment context returned by Activity.
function messageButton(task){
  if(!task.contextId) return '';
  return '<button class="small-button" data-message-context="'+escapeHtml(task.contextId)+'" type="button">Message</button>';
}
