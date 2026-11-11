// Bounty Board browser logic: manages page state, calls the API, renders tasks/activity,
// and provides clickable user profiles with review history.

const state = { me:null, tasks:[], category:"All", search:"", sort:"newest" };
let authRevision = 0;
let loggingOut = false;
const $ = sel => document.querySelector(sel);
const $$ = sel => [...document.querySelectorAll(sel)];

// Converts an object into URL-encoded form data for backend requests.
function encodeForm(obj){return new URLSearchParams(Object.entries(obj).filter(([,v])=>v!==undefined&&v!==null)).toString()}

// Sends an API request to the backend and returns parsed JSON.
async function api(path,options={}){
  const opts={method:options.method||"GET",headers:{...(options.headers||{})}};
  if(options.form){opts.headers["Content-Type"]="application/x-www-form-urlencoded";opts.body=encodeForm(options.form)}
  if(opts.method === "POST"){
    const cookie = document.cookie.split("; ").find(value => value.startsWith("csrftoken="));
    if(cookie) opts.headers["X-CSRFToken"] = cookie.slice("csrftoken=".length);
  }
  const response=await fetch(path,opts);let data={};try{data=await response.json()}catch(_){}
  if(!response.ok)throw new Error(data.error||`Request failed (${response.status})`);return data
}

// Escapes user-controlled text before inserting it into HTML.
function escapeHtml(s){return String(s??"").replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#039;"}[c]))}

// Formats a numeric rating as star characters.
function stars(v){const n=Math.round(Number(v||0));return `${"★".repeat(n)}${"☆".repeat(Math.max(0,5-n))}`}

// Formats task payment values as currency.
function money(v){const n=Number(v||0);return `$${n.toFixed(n%1?2:0)}`}

// Builds profile initials from a display name.
function initials(name){return String(name||"BB").split(/\s+/).filter(Boolean).slice(0,2).map(x=>x[0]).join("").toUpperCase()||"BB"}

// Displays a short status or error message to the user.
function showToast(message,isError=false){const el=$("#toast");el.textContent=message;el.classList.toggle("error",isError);el.classList.remove("hidden");clearTimeout(showToast.timer);showToast.timer=setTimeout(()=>el.classList.add("hidden"),2800)}

// Opens a dialog by element ID.
function openModal(id){
  const el = document.getElementById(id);
  if(!el) return;
  el.classList.remove("hidden");
  if(typeof el.showModal === "function" && !el.open) el.showModal();
}

// Closing an already-closed native dialog must not hide its next opening.
function closeModal(id){
  const el = document.getElementById(id);
  if(!el) return;
  if(typeof el.close === "function"){
    if(el.open) el.close();
  }else el.classList.add("hidden");
}
function setBusy(form,busy){const btn=form?.querySelector('[type="submit"]');if(btn){btn.disabled=busy;btn.dataset.oldText??=btn.textContent;if(busy)btn.textContent="Working…";else{btn.textContent=btn.dataset.oldText;delete btn.dataset.oldText}}}

// Switches between the Browse and Activity sections.
function switchView(name){
  $$(".view").forEach(v=>v.classList.remove("active"));
  $$(".nav-btn[data-view]").forEach(b=>b.classList.remove("active"));
  $(`#${name}View`)?.classList.add("active");
  $(`.nav-btn[data-view="${name}"]`)?.classList.add("active");
  if(name==="activity")loadActivity();
  window.scrollTo({top:0,behavior:"smooth"})
}

// Loads the currently signed-in account from the backend.
async function loadMe(){
  const revision = authRevision;
  try{
    const data = await api("/api/me");
    if(revision !== authRevision || loggingOut) return;
    state.me = data.user || null;
  }catch{
    if(revision !== authRevision || loggingOut) return;
    state.me = null;
  }
  renderAccount()
}

// Updates the navigation area for the current login state.
function renderAccount(){
  const area=$("#accountArea"),post=$("#openPostTask");
  if(!state.me){
    area.innerHTML=`<button id="openAuth" class="avatar-login">Sign in</button>`;
    $("#openAuth")?.addEventListener("click",()=>openModal("authModal"));post?.classList.add("hidden");return
  }
  area.innerHTML=`<button class="account-chip profile-button" data-profile-user="${escapeHtml(state.me.username)}" title="View your profile and reviews"><strong>${escapeHtml(state.me.displayName)}</strong><small>${escapeHtml(state.me.role)} · reviews</small></button><button id="logoutBtn" class="logout-button">Log out</button>`;
  $("#logoutBtn")?.addEventListener("click", logout);
  post?.classList.toggle("hidden",state.me.role!=="host");bindProfileButtons(area)
}

async function logout(){
  if(loggingOut) return;
  loggingOut = true;
  authRevision++;
  const button = $("#logoutBtn");
  if(button) button.disabled = true;
  try{
    await api("/api/logout", {method:"POST"});
    authRevision++;
    state.me = null;
    $$("dialog").forEach(dialog => closeModal(dialog.id));
    $("#postTaskForm").reset();
    $("#reviewForm").reset();
    renderAccount();
    renderTasks();
    await loadActivity();
    $("#activitySummary").replaceChildren();
    $("#activityApplications").replaceChildren();
    $("#activityTasks").replaceChildren();
    showToast("Signed out.");
  }catch(error){
    showToast(error.message, true);
  }finally{
    loggingOut = false;
    if(button) button.disabled = false;
  }
}

// Loads available tasks from the backend.
async function loadTasks(){const data=await api("/api/tasks");state.tasks=data.tasks||[];renderTasks()}

// Applies the selected search, category, and sort options to tasks.
function filteredTasks(){let list=[...state.tasks];if(state.category!=="All")list=list.filter(t=>t.category===state.category);if(state.search){const q=state.search.toLowerCase();list=list.filter(t=>`${t.title} ${t.description} ${t.category} ${t.hostDisplayName}`.toLowerCase().includes(q))}if(state.sort==="budget-high")list.sort((a,b)=>b.budget-a.budget);else if(state.sort==="budget-low")list.sort((a,b)=>a.budget-b.budget);else list.sort((a,b)=>b.id-a.id);return list}

// Renders the current task list into the Browse page.
function renderTasks(){
  const tasks=filteredTasks(),grid=$("#taskGrid");$("#taskCount").textContent=`${tasks.length} task${tasks.length===1?"":"s"}`;
  if(!tasks.length){grid.innerHTML=`<div class="activity-empty"><h3>No matching tasks</h3><p>Try another search or category.</p></div>`;return}
  grid.innerHTML=tasks.map(t=>{
    const isOwn=state.me&&state.me.username===t.hostUsername;
    const canApply=state.me&&state.me.role==="client"&&!isOwn&&t.status==="open";
    return `<article class="task-card"><div class="task-main"><div class="task-meta"><span class="category-pill">${escapeHtml(t.category)}</span><span>${escapeHtml(t.paymentMethod)}</span><span>Due ${escapeHtml(t.deadline||"Flexible")}</span><span class="status ${escapeHtml(t.status)}">${escapeHtml(t.status)}</span></div><h3>${escapeHtml(t.title)}</h3><p class="task-description"></p><button class="provider provider-button" data-profile-user="${escapeHtml(t.hostUsername)}" title="View ${escapeHtml(t.hostDisplayName)}'s profile and reviews"><span class="profile-gradient">${escapeHtml(initials(t.hostDisplayName))}</span><strong>${escapeHtml(t.hostDisplayName)}</strong><span class="rating">${stars(t.hostRating)} <small>${Number(t.hostRating||0).toFixed(1)}</small></span></button></div><div class="task-side"><div><small>BOUNTY</small><strong>${money(t.budget)}</strong></div><div class="task-actions">${!state.me?`<button class="small-button dark-button" data-open-auth>Sign in</button>`:""}${canApply?`<button class="small-button success-button" data-apply="${t.id}">Request task</button>`:""}${isOwn?`<button class="small-button" data-view="activity">View applicants</button>`:""}</div></div></article>`
  }).join("");
  grid.querySelectorAll(".task-description").forEach((description, index) => {
    description.textContent = tasks[index].description;
  });
  bindDynamicActions()
}


// Loads and displays a user's profile and received reviews.
async function openProfile(username){
  if(!username)return;
  const body=$("#profileModalBody");
  body.innerHTML=`<p class="eyebrow">PROFILE</p><h2>Loading…</h2><p class="profile-loading">Loading reviews.</p>`;
  openModal("profileModal");
  try{
    const data=await api(`/api/users/${encodeURIComponent(username)}`);
    const u=data.user;
    const reviews=data.reviews||[];
    const isSelf=state.me&&state.me.username===u.username;
    body.innerHTML=`
      <div class="profile-header">
        <span class="profile-gradient profile-large">${escapeHtml(initials(u.displayName))}</span>
        <div>
          <p class="eyebrow">${isSelf?"YOUR PROFILE":"USER PROFILE"}</p>
          <h2>${escapeHtml(u.displayName)}</h2>
          <div class="profile-username">@${escapeHtml(u.username)} · ${escapeHtml(u.role)}</div>
        </div>
      </div>
      <p class="profile-bio"></p>
      <div class="profile-stats">
        <div><strong>${Number(u.rating||0).toFixed(1)}</strong><span>${stars(u.rating)} average</span></div>
        <div><strong>${u.reviewCount||0}</strong><span>reviews received</span></div>
        <div><strong>${u.completedTasks||0}</strong><span>completed tasks</span></div>
      </div>
      <div class="review-history">
        <div class="review-history-heading">
          <div>
            <p class="eyebrow">REVIEWS RECEIVED</p>
            <h3>${isSelf?"Your reviews":`${escapeHtml(u.displayName)}'s reviews`}</h3>
          </div>
          <span>${reviews.length} total</span>
        </div>
        ${reviews.length?reviews.map(r=>`
          <article class="review-card">
            <div class="review-top">
              <div>
                <strong>${escapeHtml(r.reviewerDisplayName)}</strong>
                <button class="reviewer-link" type="button" data-profile-user="${escapeHtml(r.reviewerUsername)}">@${escapeHtml(r.reviewerUsername)}</button>
              </div>
              <span class="rating">${stars(r.rating)} <small>${Number(r.rating).toFixed(1)}</small></span>
            </div>
            <p class="review-comment"></p>
            <div class="review-meta">Task: ${escapeHtml(r.taskTitle)} · ${escapeHtml(r.createdAt)}</div>
          </article>
        `).join(""):`<div class="no-reviews"><strong>No reviews yet.</strong><p>Reviews will appear here after completed tasks.</p></div>`}
      </div>`;
    body.querySelector(".profile-bio").textContent = u.bio || "No bio added yet.";
    body.querySelectorAll(".review-comment").forEach((comment, index) => {
      comment.textContent = reviews[index].comment || "No written comment.";
    });
    bindProfileButtons(body);
  }catch(e){
    body.innerHTML=`<p class="eyebrow">PROFILE</p><h2>Could not load profile</h2><p>${escapeHtml(e.message)}</p>`;
  }
}

// Connects profile/review buttons to the profile dialog.
function bindProfileButtons(scope=document){
  scope.querySelectorAll?.('[data-profile-user]').forEach(b=>{
    if(b.dataset.boundProfile)return;
    b.dataset.boundProfile="1";
    b.addEventListener("click",e=>{
      e.preventDefault();
      e.stopPropagation();
      openProfile(b.dataset.profileUser);
    });
  });
}

// Connects buttons created by dynamic HTML to their actions.
function bindDynamicActions(){
  bindProfileButtons(document);
  $$('[data-open-auth]').forEach(b=>{if(b.dataset.boundAuth)return;b.dataset.boundAuth="1";b.addEventListener("click",()=>openModal("authModal"))});
  $$('[data-apply]').forEach(b=>{if(b.dataset.boundApply)return;b.dataset.boundApply="1";b.addEventListener("click",async()=>{b.disabled=true;try{await api(`/api/tasks/${b.dataset.apply}/apply`,{method:"POST"});showToast("Application sent.");await refreshAll(false)}catch(e){showToast(e.message,true)}finally{b.disabled=false}})});
  $$('[data-view]').forEach(b=>{if(b.dataset.boundView)return;b.dataset.boundView="1";b.addEventListener("click",e=>{e.preventDefault();switchView(b.dataset.view)})})
}

// Loads the compact Activity preview shown on the main page.
async function loadActivityPeek(activity){
  const headline=$("#activityPeekHeadline"),detail=$("#activityPeekDetail"),badge=$("#activityBadge");if(!headline)return;
  if(!state.me){headline.textContent="Sign in to see activity";detail.textContent="Applications, accepted quests, and task updates appear here.";badge.classList.add("hidden");return}
  const revision = authRevision;
  try{const data=activity??await api("/api/activity");if(revision !== authRevision) return;const total=Number(data.counts.pendingApplications||0);badge.textContent=total;badge.classList.toggle("hidden",total===0);headline.textContent=data.peek?.title||"You're all caught up";detail.textContent=data.peek?.text||"Open Activity to see your applications and tasks."}catch(e){headline.textContent="Activity unavailable";detail.textContent=e.message}
}

// Loads the signed-in user's full Activity dashboard.
async function loadActivity(){
  const loggedOut=$("#activityLoggedOut"),content=$("#activityContent");if(!state.me){loggedOut.classList.remove("hidden");content.classList.add("hidden");await loadActivityPeek();return}
  loggedOut.classList.add("hidden");content.classList.remove("hidden");
  const revision = authRevision;
  try{const data=await api("/api/activity");if(revision !== authRevision) return;renderActivity(data);await loadActivityPeek(data)}catch(e){showToast(e.message,true)}
}

// Renders applications, accepted tasks, completion controls, and review actions.
function renderActivity(data){
  const c=data.counts||{};$("#activitySummary").innerHTML=`<div class="summary-card"><strong>${c.pendingApplications||0}</strong><span>Pending applications</span></div><div class="summary-card"><strong>${c.acceptedQuests||0}</strong><span>Accepted quests</span></div><div class="summary-card"><strong>${c.completedTasks||0}</strong><span>Completed tasks</span></div>`;
  const apps=data.applications||[];$("#activityApplications").innerHTML=apps.length?apps.map(a=>`<div class="activity-item"><strong>${escapeHtml(a.title)}</strong><p>${escapeHtml(a.text)}</p><span class="status ${escapeHtml(a.status)}">${escapeHtml(a.status)}</span><div class="activity-item-actions"><button class="small-button" data-profile-user="${escapeHtml(a.otherUsername)}">View profile & reviews</button>${a.canDecide?`<button class="small-button success-button" data-app-decision="${a.applicationId}" data-decision="accepted">Accept</button><button class="small-button danger-button" data-app-decision="${a.applicationId}" data-decision="rejected">Reject</button>`:""}</div></div>`).join(""):`<p>No application activity yet.</p>`;
  const tasks=data.tasks||[];$("#activityTasks").innerHTML=tasks.length?tasks.map(t=>`<div class="activity-item"><strong>${escapeHtml(t.title)}</strong><p>${escapeHtml(t.relationship)} · ${money(t.budget)} · <span class="status ${escapeHtml(t.status)}">${escapeHtml(t.status)}</span></p>${t.assignedTo?`<p>Assigned to: <button class="person-link" data-profile-user="${escapeHtml(t.otherUsername)}">${escapeHtml(t.assignedTo)}</button></p>`:""}<div class="activity-item-actions">${t.otherUsername?`<button class="small-button" data-profile-user="${escapeHtml(t.otherUsername)}">View profile & reviews</button>`:""}${t.canComplete?`<button class="small-button success-button" data-complete-task="${t.id}">Mark my side complete</button>`:""}${t.canReview?`<button class="small-button" data-review-task="${t.id}" data-reviewed-user="${escapeHtml(t.reviewTargetUsername)}">Leave review</button>`:""}</div></div>`).join(""):`<p>No active tasks yet.</p>`;
  $$('[data-app-decision]').forEach(b=>b.addEventListener("click",async()=>{b.disabled=true;try{await api(`/api/applications/${b.dataset.appDecision}/decision`,{method:"POST",form:{decision:b.dataset.decision}});showToast(`Application ${b.dataset.decision}.`);await refreshAll(false)}catch(e){showToast(e.message,true)}finally{b.disabled=false}}));
  $$('[data-complete-task]').forEach(b=>b.addEventListener("click",async()=>{b.disabled=true;try{const out=await api(`/api/tasks/${b.dataset.completeTask}/complete`,{method:"POST"});showToast(out.message||"Completion updated.");await refreshAll(false)}catch(e){showToast(e.message,true)}finally{b.disabled=false}}));
  $$('[data-review-task]').forEach(b=>b.addEventListener("click",()=>{const f=$("#reviewForm");f.elements.taskId.value=b.dataset.reviewTask;f.elements.reviewedUsername.value=b.dataset.reviewedUser;openModal("reviewModal")}));bindDynamicActions()
}

async function refreshAll(includeMe=true){
  if(loggingOut) return;
  if(includeMe) await loadMe();
  await loadTasks();
  if($("#activityView")?.classList.contains("active")) await loadActivity();
  else await loadActivityPeek();
}

// Registers a safe asynchronous submit handler for a form.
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
  $$('dialog').forEach(d=>d.addEventListener("click",e=>{if(!d.open)return;const r=d.getBoundingClientRect();if(e.clientX<r.left||e.clientX>r.right||e.clientY<r.top||e.clientY>r.bottom)closeModal(d.id)}));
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
