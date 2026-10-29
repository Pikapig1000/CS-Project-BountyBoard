const state = { me:null, tasks:[], category:"All", search:"", sort:"newest", activity:null };
const $ = sel => document.querySelector(sel);
const $$ = sel => [...document.querySelectorAll(sel)];

function encodeForm(obj){return new URLSearchParams(Object.entries(obj).filter(([,v])=>v!==undefined&&v!==null)).toString()}
async function api(path,options={}){
  const opts={method:options.method||"GET",headers:{...(options.headers||{})}};
  if(options.form){opts.headers["Content-Type"]="application/x-www-form-urlencoded";opts.body=encodeForm(options.form)}
  const response=await fetch(path,opts);let data={};try{data=await response.json()}catch(_){}
  if(!response.ok)throw new Error(data.error||`Request failed (${response.status})`);return data
}
function escapeHtml(s){return String(s??"").replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#039;"}[c]))}
function stars(v){const n=Math.round(Number(v||0));return `${"★".repeat(n)}${"☆".repeat(Math.max(0,5-n))}`}
function money(v){const n=Number(v||0);return `$${n.toFixed(n%1?2:0)}`}
function initials(name){return String(name||"BB").split(/\s+/).filter(Boolean).slice(0,2).map(x=>x[0]).join("").toUpperCase()||"BB"}
function showToast(message,isError=false){const el=$("#toast");el.textContent=message;el.classList.toggle("error",isError);el.classList.remove("hidden");clearTimeout(showToast.timer);showToast.timer=setTimeout(()=>el.classList.add("hidden"),2800)}
function openModal(id){const el=$(`#${id}`);if(!el)return;if(typeof el.showModal==="function"){if(!el.open)el.showModal()}else el.classList.remove("hidden")}
function closeModal(id){const el=$(`#${id}`);if(!el)return;if(typeof el.close==="function"&&el.open)el.close();else el.classList.add("hidden")}
function setBusy(form,busy){const btn=form?.querySelector('[type="submit"]');if(btn){btn.disabled=busy;btn.dataset.oldText??=btn.textContent;if(busy)btn.textContent="Working…";else{btn.textContent=btn.dataset.oldText;delete btn.dataset.oldText}}}

function switchView(name){
  $$(".view").forEach(v=>v.classList.remove("active"));
  $$(".nav-btn[data-view]").forEach(b=>b.classList.remove("active"));
  $(`#${name}View`)?.classList.add("active");
  $(`.nav-btn[data-view="${name}"]`)?.classList.add("active");
  if(name==="activity")loadActivity();
  window.scrollTo({top:0,behavior:"smooth"})
}

async function loadMe(){
  try{const data=await api("/api/me");state.me=data.user||null}catch{state.me=null}
  renderAccount();await loadActivityPeek()
}
function renderAccount(){
  const area=$("#accountArea"),post=$("#openPostTask");
  if(!state.me){
    area.innerHTML=`<button id="openAuth" class="avatar-login">Sign in</button>`;
    $("#openAuth")?.addEventListener("click",()=>openModal("authModal"));post?.classList.add("hidden");return
  }
  area.innerHTML=`<div class="account-chip" title="${escapeHtml(state.me.bio||"")}"><strong>${escapeHtml(state.me.displayName)}</strong><small>${escapeHtml(state.me.role)}</small></div><button id="logoutBtn" class="logout-button">Log out</button>`;
  $("#logoutBtn")?.addEventListener("click",async()=>{try{await api("/api/logout",{method:"POST"});state.me=null;renderAccount();await refreshAll(false);showToast("Signed out.")}catch(e){showToast(e.message,true)}});
  post?.classList.toggle("hidden",state.me.role!=="host")
}
async function loadTasks(){const data=await api("/api/tasks");state.tasks=data.tasks||[];renderTasks()}
function filteredTasks(){let list=[...state.tasks];if(state.category!=="All")list=list.filter(t=>t.category===state.category);if(state.search){const q=state.search.toLowerCase();list=list.filter(t=>`${t.title} ${t.description} ${t.category} ${t.hostDisplayName}`.toLowerCase().includes(q))}if(state.sort==="budget-high")list.sort((a,b)=>b.budget-a.budget);else if(state.sort==="budget-low")list.sort((a,b)=>a.budget-b.budget);else list.sort((a,b)=>b.id-a.id);return list}
function renderTasks(){
  const tasks=filteredTasks(),grid=$("#taskGrid");$("#taskCount").textContent=`${tasks.length} task${tasks.length===1?"":"s"}`;
  if(!tasks.length){grid.innerHTML=`<div class="activity-empty"><h3>No matching tasks</h3><p>Try another search or category.</p></div>`;return}
  grid.innerHTML=tasks.map(t=>{
    const isOwn=state.me&&state.me.username===t.hostUsername;
    const canApply=state.me&&state.me.role==="client"&&!isOwn&&t.status==="open";
    return `<article class="task-card"><div class="task-main"><div class="task-meta"><span class="category-pill">${escapeHtml(t.category)}</span><span>${escapeHtml(t.paymentMethod)}</span><span>Due ${escapeHtml(t.deadline||"Flexible")}</span><span class="status ${escapeHtml(t.status)}">${escapeHtml(t.status)}</span></div><h3>${escapeHtml(t.title)}</h3><p class="task-description">${escapeHtml(t.description)}</p><div class="provider"><span class="profile-gradient">${initials(t.hostDisplayName)}</span><strong>${escapeHtml(t.hostDisplayName)}</strong><span class="rating">${stars(t.hostRating)} <small>${Number(t.hostRating||0).toFixed(1)}</small></span></div></div><div class="task-side"><div><small>BOUNTY</small><strong>${money(t.budget)}</strong></div><div class="task-actions">${!state.me?`<button class="small-button dark-button" data-open-auth>Sign in</button>`:""}${canApply?`<button class="small-button success-button" data-apply="${t.id}">Request task</button>`:""}${isOwn?`<button class="small-button" data-view="activity">View applicants</button>`:""}</div></div></article>`
  }).join("");bindDynamicActions()
}

function bindDynamicActions(){
  $$('[data-open-auth]').forEach(b=>{if(b.dataset.boundAuth)return;b.dataset.boundAuth="1";b.addEventListener("click",()=>openModal("authModal"))});
  $$('[data-apply]').forEach(b=>{if(b.dataset.boundApply)return;b.dataset.boundApply="1";b.addEventListener("click",async()=>{b.disabled=true;try{await api(`/api/tasks/${b.dataset.apply}/apply`,{method:"POST"});showToast("Application sent.");await refreshAll(false)}catch(e){showToast(e.message,true)}finally{b.disabled=false}})});
  $$('[data-view]').forEach(b=>{if(b.dataset.boundView)return;b.dataset.boundView="1";b.addEventListener("click",e=>{e.preventDefault();switchView(b.dataset.view)})})
}

async function loadActivityPeek(){
  const headline=$("#activityPeekHeadline"),detail=$("#activityPeekDetail"),badge=$("#activityBadge");if(!headline)return;
  if(!state.me){headline.textContent="Sign in to see activity";detail.textContent="Applications, accepted quests, and task updates appear here.";badge.classList.add("hidden");return}
  try{const data=await api("/api/activity");state.activity=data;const total=Number(data.counts.pendingApplications||0);badge.textContent=total;badge.classList.toggle("hidden",total===0);headline.textContent=data.peek?.title||"You're all caught up";detail.textContent=data.peek?.text||"Open Activity to see your applications and tasks."}catch(e){headline.textContent="Activity unavailable";detail.textContent=e.message}
}
async function loadActivity(){
  const loggedOut=$("#activityLoggedOut"),content=$("#activityContent");if(!state.me){loggedOut.classList.remove("hidden");content.classList.add("hidden");return}
  loggedOut.classList.add("hidden");content.classList.remove("hidden");
  try{const data=await api("/api/activity");state.activity=data;renderActivity(data);await loadActivityPeek()}catch(e){showToast(e.message,true)}
}
function renderActivity(data){
  const c=data.counts||{};$("#activitySummary").innerHTML=`<div class="summary-card"><strong>${c.pendingApplications||0}</strong><span>Pending applications</span></div><div class="summary-card"><strong>${c.acceptedQuests||0}</strong><span>Accepted quests</span></div><div class="summary-card"><strong>${c.completedTasks||0}</strong><span>Completed tasks</span></div>`;
  const apps=data.applications||[];$("#activityApplications").innerHTML=apps.length?apps.map(a=>`<div class="activity-item"><strong>${escapeHtml(a.title)}</strong><p>${escapeHtml(a.text)}</p><span class="status ${escapeHtml(a.status)}">${escapeHtml(a.status)}</span>${a.canDecide?`<div class="activity-item-actions"><button class="small-button success-button" data-app-decision="${a.applicationId}" data-decision="accepted">Accept</button><button class="small-button danger-button" data-app-decision="${a.applicationId}" data-decision="rejected">Reject</button></div>`:""}</div>`).join(""):`<p>No application activity yet.</p>`;
  const tasks=data.tasks||[];$("#activityTasks").innerHTML=tasks.length?tasks.map(t=>`<div class="activity-item"><strong>${escapeHtml(t.title)}</strong><p>${escapeHtml(t.relationship)} · ${money(t.budget)} · <span class="status ${escapeHtml(t.status)}">${escapeHtml(t.status)}</span></p>${t.assignedTo?`<p>Assigned to: <strong>${escapeHtml(t.assignedTo)}</strong></p>`:""}<div class="activity-item-actions">${t.canComplete?`<button class="small-button success-button" data-complete-task="${t.id}">Mark my side complete</button>`:""}${t.canReview?`<button class="small-button" data-review-task="${t.id}" data-reviewed-user="${escapeHtml(t.reviewTargetUsername)}">Leave review</button>`:""}</div></div>`).join(""):`<p>No active tasks yet.</p>`;
  $$('[data-app-decision]').forEach(b=>b.addEventListener("click",async()=>{b.disabled=true;try{await api(`/api/applications/${b.dataset.appDecision}/decision`,{method:"POST",form:{decision:b.dataset.decision}});showToast(`Application ${b.dataset.decision}.`);await refreshAll(false)}catch(e){showToast(e.message,true)}finally{b.disabled=false}}));
  $$('[data-complete-task]').forEach(b=>b.addEventListener("click",async()=>{b.disabled=true;try{const out=await api(`/api/tasks/${b.dataset.completeTask}/complete`,{method:"POST"});showToast(out.message||"Completion updated.");await refreshAll(false)}catch(e){showToast(e.message,true)}finally{b.disabled=false}}));
  $$('[data-review-task]').forEach(b=>b.addEventListener("click",()=>{const f=$("#reviewForm");f.elements.taskId.value=b.dataset.reviewTask;f.elements.reviewedUsername.value=b.dataset.reviewedUser;openModal("reviewModal")}));bindDynamicActions()
}

async function refreshAll(includeMe=true){if(includeMe)await loadMe();await loadTasks();if(state.me)await loadActivityPeek();if($("#activityView")?.classList.contains("active"))await loadActivity()}

function setupForm(formId,handler){
  const form=$(`#${formId}`);if(!form)return;
  form.addEventListener("submit",async e=>{e.preventDefault();const submittedForm=e.currentTarget;const data=new FormData(submittedForm);setBusy(submittedForm,true);try{await handler(data,submittedForm)}catch(err){showToast(err.message,true)}finally{setBusy(submittedForm,false)}})
}

document.addEventListener("DOMContentLoaded",async()=>{
  bindDynamicActions();
  $("#activityPeek")?.addEventListener("click",()=>switchView("activity"));
  $("#activityPeek")?.addEventListener("keydown",e=>{if(e.key==="Enter"||e.key===" "){e.preventDefault();switchView("activity")}});
  $("#openPostTask")?.addEventListener("click",()=>openModal("postTaskModal"));
  $("#refreshActivity")?.addEventListener("click",()=>refreshAll(true));
  $$("[data-close-modal]").forEach(b=>b.addEventListener("click",()=>closeModal(b.dataset.closeModal)));
  $$('dialog').forEach(d=>d.addEventListener("click",e=>{const r=d.getBoundingClientRect();if(e.clientX<r.left||e.clientX>r.right||e.clientY<r.top||e.clientY>r.bottom)closeModal(d.id)}));
  $$(".auth-tab").forEach(tab=>tab.addEventListener("click",()=>{$$(".auth-tab").forEach(t=>t.classList.remove("active"));tab.classList.add("active");const login=tab.dataset.authMode==="login";$("#loginForm").classList.toggle("hidden",!login);$("#registerForm").classList.toggle("hidden",login)}));

  setupForm("loginForm",async(f,form)=>{await api("/api/login",{method:"POST",form:{username:f.get("username"),password:f.get("password")}});form.reset();closeModal("authModal");await refreshAll(true);showToast("Signed in.")});
  setupForm("registerForm",async(f,form)=>{await api("/api/register",{method:"POST",form:{username:f.get("username"),displayName:f.get("displayName"),password:f.get("password"),role:f.get("role"),bio:f.get("bio")}});form.reset();closeModal("authModal");await refreshAll(true);showToast("Account created.")});
  setupForm("postTaskForm",async(f,form)=>{await api("/api/tasks",{method:"POST",form:{title:f.get("title"),description:f.get("description"),category:f.get("category"),budget:f.get("budget"),paymentMethod:f.get("paymentMethod"),deadline:f.get("deadline")}});form.reset();closeModal("postTaskModal");await refreshAll(true);showToast("Task posted — it is live now.")});
  setupForm("reviewForm",async(f,form)=>{await api("/api/reviews",{method:"POST",form:{taskId:f.get("taskId"),reviewedUsername:f.get("reviewedUsername"),rating:f.get("rating"),comment:f.get("comment")}});form.reset();closeModal("reviewModal");await refreshAll(true);showToast("Review submitted.")});
  $("#searchInput")?.addEventListener("input",e=>{state.search=e.target.value.trim();renderTasks()});
  $("#searchButton")?.addEventListener("click",()=>renderTasks());
  $$("[data-query]").forEach(b=>b.addEventListener("click",()=>{state.search=b.dataset.query;$("#searchInput").value=state.search;renderTasks();document.querySelector(".task-section")?.scrollIntoView({behavior:"smooth"})}));
  $("#sortSelect")?.addEventListener("change",e=>{state.sort=e.target.value;renderTasks()});
  $$("#categoryFilters .category-card").forEach(b=>b.addEventListener("click",()=>{$$("#categoryFilters .category-card").forEach(x=>x.classList.remove("selected"));b.classList.add("selected");state.category=b.dataset.category;renderTasks()}));

  await refreshAll(true);
  window.addEventListener("focus",()=>refreshAll(true).catch(()=>{}));
  setInterval(()=>{if(!document.hidden)refreshAll(true).catch(()=>{})},15000);
});
