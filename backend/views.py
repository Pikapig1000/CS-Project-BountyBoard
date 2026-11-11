import re
from functools import wraps
from ipaddress import ip_address

from django import forms
from django.conf import settings
from django.contrib.auth import authenticate, login as sign_in, logout as sign_out
from django.contrib.auth.password_validation import validate_password
from django.core.exceptions import ValidationError
from django.db import IntegrityError, transaction
from django.db.models import Avg, Count, Exists, F, OuterRef, Q
from django.http import FileResponse, JsonResponse
from django.utils import timezone
from django.views.decorators.csrf import ensure_csrf_cookie
from django.views.decorators.http import require_GET, require_POST

from .models import Application, AuthAttempt, DEMO_USERS, Review, Task, User

CATEGORIES = {"Yard Work", "Pet Care", "Childcare", "Errands & Moving", "Misc"}


def error(message, status=400):
    return JsonResponse({"error": message}, status=status)


def ok(status=200, **fields):
    return JsonResponse({"ok": True, **fields}, status=status)


def csrf_failure(request, reason=""):
    return error("Security check failed. Reload the page and try again.", 403)


def signed_in(view):
    @wraps(view)
    def wrapped(request, *args, **kwargs):
        if not request.user.is_authenticated:
            return error("Please sign in first.", 401)
        if not settings.LOCAL and request.user.username in DEMO_USERS:
            sign_out(request)
            return error("Demo sign-in is available locally only.", 403)
        return view(request, *args, **kwargs)
    return wrapped


def auth_rate_limit(view):
    @wraps(view)
    def wrapped(request):
        # The reverse proxy must replace this header and be the only route to Gunicorn.
        address = request.META.get("HTTP_X_BB_CLIENT_IP") if not settings.LOCAL or settings.SHARED_DEMO else None
        try:
            address = str(ip_address(address or request.META["REMOTE_ADDR"]))
        except (KeyError, ValueError):
            return error("Could not identify the client.", 400)
        now = timezone.now()
        window = now.replace(minute=now.minute // 5 * 5, second=0, microsecond=0)
        attempt, _ = AuthAttempt.objects.get_or_create(address=address, window=window)
        if not AuthAttempt.objects.filter(pk=attempt.pk, count__lt=12).update(count=F("count") + 1):
            response = error("Too many attempts. Try again in a few minutes.", 429)
            response.headers["Retry-After"] = str(300 - int((now - window).total_seconds()))
            return response
        return view(request)
    return wrapped


class LoginForm(forms.Form):
    username = forms.CharField(max_length=150)
    password = forms.CharField(max_length=256, strip=False)


class RegisterForm(LoginForm):
    username = forms.RegexField(regex=r"\A[a-zA-Z0-9_-]{3,30}\Z")
    displayName = forms.CharField(max_length=120)
    role = forms.ChoiceField(choices=[("host", "Host"), ("client", "Client")])
    bio = forms.CharField(max_length=2000, required=False)


class TaskForm(forms.Form):
    title = forms.CharField(max_length=200)
    description = forms.CharField(max_length=8000)
    category = forms.CharField(max_length=80, required=False)
    budget = forms.DecimalField(min_value=0, max_digits=12, decimal_places=2, required=False)
    paymentMethod = forms.CharField(max_length=80, required=False)
    deadline = forms.DateField(input_formats=["%Y-%m-%d"], required=False)


class ReviewForm(forms.Form):
    taskId = forms.IntegerField(min_value=1, max_value=2**63 - 1)
    reviewedUsername = forms.CharField(max_length=150)
    rating = forms.IntegerField(min_value=1, max_value=5)
    comment = forms.CharField(max_length=4000, required=False)


def form_error(form):
    return error(" ".join(f"{field}: {', '.join(messages)}" for field, messages in form.errors.items()))


@require_GET
@ensure_csrf_cookie
def asset(request, filename):
    return FileResponse((settings.ROOT / filename).open("rb"))


@require_GET
def health(request):
    return JsonResponse({"message": "BountyBoard backend is working!"})


def profile_data(user):
    stats = user.received_reviews.aggregate(rating=Avg("rating"), reviewCount=Count("id"))
    return {
        "username": user.username, "displayName": user.display_name, "role": user.role,
        "bio": user.bio, "enabled": user.is_active, "rating": stats["rating"] or 0,
        "reviewCount": stats["reviewCount"],
    }


@require_GET
@ensure_csrf_cookie
def me(request):
    user = request.user
    if user.is_authenticated and user.username in DEMO_USERS and not settings.LOCAL:
        sign_out(request)
        user = request.user
    return JsonResponse({"user": profile_data(user) if user.is_authenticated else None})


@require_GET
def profile(request, username):
    user = User.objects.filter(username=username.lower(), is_active=True).first()
    if user is None:
        return error("User not found.", 404)
    data = profile_data(user)
    data["completedTasks"] = Task.objects.filter(
        Q(host=user) | Q(assigned_client=user), status="completed"
    ).count()
    reviews = [
        {"rating": review.rating, "comment": review.comment, "createdAt": review.created_at,
         "reviewerUsername": review.reviewer.username, "reviewerDisplayName": review.reviewer.display_name,
         "taskTitle": review.task.title}
        for review in user.received_reviews.select_related("reviewer", "task").order_by("-created_at", "-id")
    ]
    return JsonResponse({"user": data, "reviews": reviews})


@require_POST
@auth_rate_limit
def login(request):
    form = LoginForm(request.POST)
    if not form.is_valid():
        return form_error(form)
    username = form.cleaned_data["username"].lower()
    if username in DEMO_USERS and not settings.LOCAL:
        return error("Invalid username or password.", 401)
    user = authenticate(request, username=username, password=form.cleaned_data["password"])
    if user is None:
        return error("Invalid username or password.", 401)
    sign_in(request, user)
    return ok()


@require_POST
def logout(request):
    sign_out(request)
    return ok()


@require_POST
@auth_rate_limit
def register(request):
    form = RegisterForm(request.POST)
    if not form.is_valid():
        return form_error(form)
    data = form.cleaned_data
    username = data["username"].lower()
    if username in DEMO_USERS or User.objects.filter(username=username).exists():
        return error("That username is already taken.", 409)
    user = User(username=username, display_name=data["displayName"], role=data["role"], bio=data["bio"])
    try:
        validate_password(data["password"], user)
    except ValidationError as exc:
        return error(" ".join(exc.messages))
    user.set_password(data["password"])
    try:
        user.save(force_insert=True)
    except IntegrityError:
        if User.objects.filter(username=username).exists():
            return error("That username is already taken.", 409)
        raise
    sign_in(request, user)
    return ok(201)


@require_GET
def browse(request):
    tasks = Task.objects.filter(status="open", host__is_active=True).select_related("host").annotate(
        host_rating=Avg("host__received_reviews__rating")
    ).order_by("-id")
    return JsonResponse({"tasks": [
        {"id": task.id, "title": task.title, "description": task.description, "category": task.category,
         "budget": task.budget, "paymentMethod": task.payment_method, "deadline": task.deadline,
         "status": task.status, "hostUsername": task.host.username,
         "hostDisplayName": task.host.display_name, "hostRating": task.host_rating or 0}
        for task in tasks
    ]})


@require_POST
@signed_in
def post_task(request):
    if request.user.role != "host":
        return error("Only a Host account can post tasks.", 403)
    form = TaskForm(request.POST)
    if not form.is_valid():
        return form_error(form)
    data = form.cleaned_data
    Task.objects.create(
        host=request.user, title=data["title"], description=data["description"],
        category=data["category"] if data["category"] in CATEGORIES else "Misc",
        budget=data["budget"] or 0, payment_method=data["paymentMethod"] or "Cash", deadline=data["deadline"],
    )
    return ok(201)


def tasks(request):
    if request.method == "POST":
        return post_task(request)
    return browse(request)


@require_POST
@signed_in
@transaction.atomic
def apply(request, task_id):
    if request.user.role != "client":
        return error("Only Client accounts can request tasks.", 403)
    task = Task.objects.select_for_update().filter(pk=task_id).first()
    if task is None or task.status != "open" or not task.host.is_active:
        return error("This task is no longer open.", 409)
    Application.objects.update_or_create(task=task, client=request.user, defaults={"status": "pending"})
    return ok(201)


@require_POST
@signed_in
@transaction.atomic
def decide(request, application_id):
    decision = request.POST.get("decision")
    if decision not in {"accepted", "rejected"}:
        return error("Decision must be accepted or rejected.")
    task_id = Application.objects.filter(pk=application_id).values_list("task_id", flat=True).first()
    if task_id is None:
        return error("Application not found.", 404)
    # Every action that changes a task or its applications takes the task lock first.
    task = Task.objects.select_for_update().get(pk=task_id)
    if task.host_id != request.user.pk:
        return error("Only the task Host can make this decision.", 403)
    application = task.applications.get(pk=application_id)
    if task.status != "open" or application.status != "pending":
        return error("This application can no longer be decided.", 409)
    if decision == "accepted" and not application.client.is_active:
        return error("This applicant is no longer active.", 409)
    application.status = decision
    application.save(update_fields=["status", "updated_at"])
    if decision == "accepted":
        task.applications.filter(status="pending").update(status="rejected", updated_at=timezone.now())
        task.assigned_client_id = application.client_id
        task.status = "assigned"
        task.save(update_fields=["assigned_client", "status", "updated_at"])
    return ok()


@require_POST
@signed_in
@transaction.atomic
def complete(request, task_id):
    task = Task.objects.select_for_update().filter(pk=task_id).first()
    if task is None:
        return error("Task not found.", 404)
    if request.user.pk not in {task.host_id, task.assigned_client_id}:
        return error("You are not part of this task.", 403)
    if task.status == "completed":
        return ok(message="Task completed by both sides.")
    if task.status != "assigned":
        return error("Only assigned tasks can be completed.", 409)
    if request.user.pk == task.host_id:
        task.host_completed = True
    else:
        task.client_completed = True
    if task.host_completed and task.client_completed:
        task.status = "completed"
    task.save(update_fields=["host_completed", "client_completed", "status", "updated_at"])
    return ok(message="Task completed by both sides." if task.status == "completed"
              else "Your completion was recorded; waiting for the other person.")


@require_POST
@signed_in
def review_task(request):
    form = ReviewForm(request.POST)
    if not form.is_valid():
        return form_error(form)
    data = form.cleaned_data
    task = Task.objects.select_related("host", "assigned_client").filter(pk=data["taskId"]).first()
    target = None
    if task and task.status == "completed":
        if request.user.pk == task.host_id:
            target = task.assigned_client
        elif request.user.pk == task.assigned_client_id:
            target = task.host
    if target is None or target.username != data["reviewedUsername"].lower():
        return error("Reviews are only allowed between participants after completion.", 403)
    Review.objects.update_or_create(
        task=task, reviewer=request.user, reviewed_user=target,
        defaults={"rating": data["rating"], "comment": data["comment"]},
    )
    return ok(201)


@require_GET
@signed_in
def activity(request):
    user = request.user
    host = user.role == "host"
    my_tasks = user.posted_tasks if host else user.assigned_tasks
    applications = Application.objects.filter(task__host=user) if host else Application.objects.filter(client=user)
    counts = my_tasks.aggregate(
        acceptedQuests=Count("id", filter=Q(status="assigned")),
        completedTasks=Count("id", filter=Q(status="completed")),
    )
    counts["pendingApplications"] = applications.filter(status="pending").count()
    app_rows, task_rows = [], []
    peek = None
    for item in applications.select_related("client", "task__host").order_by("-id")[:30]:
        other = item.client if host else item.task.host
        if host:
            message = f"{other.display_name} requested your task."
        elif item.status == "accepted":
            message = f"You were accepted by {other.display_name}."
        else:
            message = f"Your request is {item.status}."
        if peek is None and item.status in {"pending", "accepted"}:
            peek = {"title": "New quest activity" if host else "Quest update",
                    "text": f"{item.task.title} — {message}"}
        app_rows.append({
            "applicationId": item.id, "status": item.status, "title": item.task.title,
            "text": message, "otherUsername": other.username,
            "canDecide": host and item.status == "pending" and item.task.status == "open",
        })
    recent_tasks = my_tasks.select_related("host", "assigned_client").annotate(
        reviewed=Exists(Review.objects.filter(task_id=OuterRef("pk"), reviewer=user))
    ).order_by("-id")[:30]
    for task in recent_tasks:
        other = task.assigned_client if host else task.host
        my_complete = task.host_completed if host else task.client_completed
        can_review = task.status == "completed" and other is not None
        task_rows.append({
            "id": task.id, "title": task.title, "budget": task.budget, "status": task.status,
            "relationship": "Posted by you" if host else "Accepted quest",
            "assignedTo": other.display_name if host and other else "",
            "canComplete": task.status == "assigned" and not my_complete,
            "canReview": can_review and not task.reviewed,
            "reviewTargetUsername": other.username if can_review else "",
            "otherUsername": other.username if other else "",
            "otherDisplayName": other.display_name if other else "",
        })
    if peek is None:
        accepted = counts["acceptedQuests"]
        peek = (
            {"title": "Accepted quests", "text": f"{accepted} currently assigned."} if accepted else
            {"title": "You're all caught up", "text": "Open Activity to see your applications and tasks."}
        )
    return JsonResponse({"counts": counts, "peek": peek, "applications": app_rows, "tasks": task_rows})
